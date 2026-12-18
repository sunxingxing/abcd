// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#if defined(_WIN32)
#include "../../../src/corpus/windows_file.h"
#else
#include <unistd.h>
#endif

#include "record_manifest.h"
#include "record_source_cache.h"
#include "record_pipeline.h"
#include "source_writer.h"

#include <array>
#include <atomic>
#include <cstdlib>
#include <future>
#include <latch>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
void Check(bool value) {
  if (!value) std::abort();
}

void CheckManifestRows() {
  using abcd::tools::ManifestRows;
#if defined(_WIN32)
  const auto staging = abcd::corpus::detail::WindowsTemporarySibling("manifest-test");
  Check(std::filesystem::create_directory(staging));
#else
  char staging[] = "manifest-test.XXXXXX";
  Check(mkdtemp(staging) != nullptr);
#endif
  for (const unsigned count : {0, 1, 200, 201, 400, 800}) {
    std::ostringstream expected, reordered;
    ManifestRows direct(expected), rows(reordered);
    Check(rows.Reorder(staging, count));
    const auto row = [](unsigned i) {
      return "\"" + std::to_string(i) + "\\n" + std::string(i == 0 ? 65536 : i, 'x') + "\"";
    };
    for (unsigned i = 0; i < count; ++i) {
      Check(direct.Append(i, row(i)));
      Check(rows.Append(count - 1 - i, row(count - 1 - i)));
    }
    Check(direct.Finish() && rows.Finish());
    Check(expected.str() == reordered.str());
  }
  {
    std::ostringstream output;
    ManifestRows sparse(output, ManifestRows::Table::kDependencies);
    Check(sparse.Reorder(staging, 6));
    Check(sparse.Append(4, "4") && sparse.Append(1, "1"));
    Check(!sparse.Append(4, "4") && !sparse.Append(6, "6"));
    Check(sparse.Finish() && output.str() == "1,4");
  }
  std::ostringstream output;
  ManifestRows missing(output);
  Check(missing.Reorder(staging, 2));
  Check(missing.Append(1, "{}"));
  Check(!missing.Append(1, "{}") && !missing.Append(2, "{}"));
  Check(!missing.Finish());
  ManifestRows broken(output);
  Check(broken.Reorder(staging, 1) && broken.Append(0, "{}"));
  output.setstate(std::ios::badbit);
  Check(!broken.Finish());
  {
    std::ostringstream abandoned;
    ManifestRows rows(abandoned);
    Check(rows.Reorder(staging, 1));
    Check(rows.Append(0, "{}"));
  }
  {
    const auto dir = std::filesystem::path(staging) / "nested";
    abcd::tools::SourceWriter writer;
    for (unsigned i = 0; i < 80; ++i) {
      const auto text = std::to_string(i);
      Check(!writer.Submit(i, dir / text, abcd::source::SourceText(text), " suffix", "prefix " + text));
    }
    Check(!writer.Finish());
    // A job larger than the queue capacity can run alone. The next
    // submission must resume once the writer drains it.
    abcd::tools::SourceWriter burst;
    const auto large = abcd::tools::kQueuedSourceBytes + 1;
    Check(!burst.Submit(80, dir / "large", abcd::source::SourceText(std::string(large, 'x')), {}));
    Check(!burst.Submit(81, dir / "other" / "small", {}, "ok"));
    Check(!burst.Submit(82, dir / "last", {}, "end"));
    Check(!burst.Finish());
    Check(std::filesystem::file_size(dir / "large") == large);
    Check(std::filesystem::file_size(dir / "other" / "small") == 2);
    Check(std::filesystem::file_size(dir / "last") == 3);
    Check(std::filesystem::remove(dir / "large"));
    Check(std::filesystem::remove(dir / "other" / "small"));
    Check(std::filesystem::remove(dir / "other"));
    Check(std::filesystem::remove(dir / "last"));
    for (unsigned i = 0; i < 80; ++i) {
      const auto text = std::to_string(i);
      std::ifstream input(dir / text);
      std::string contents;
      Check(std::getline(input, contents) && contents == "prefix " + text + text + " suffix");
      input.close();
      Check(std::filesystem::remove(dir / text));
    }
    abcd::tools::SourceWriter broken_writer;
    Check(!broken_writer.Submit(42, dir, {}, {}));
    Check(broken_writer.Finish() == 42);
    Check(std::filesystem::remove(dir));
  }
  Check(std::filesystem::is_empty(staging));
  Check(std::filesystem::remove(staging));
}

// Hold the first workers in prepare. The remaining worker must take the
// entire suffix in input order, even when publishing in completion order.
void CheckNextAvailableWorker(abcd::tools::RecordWriteOrder order) {
  using namespace abcd::tools;
  constexpr std::size_t workers = 4, count = 12;
  std::latch first_batch(workers);
  std::promise<void> suffix_done;
  auto done = suffix_done.get_future().share();
  std::thread::id available;
  std::size_t next = workers;
  std::array<bool, count> written{};
  const auto prepare = [&](std::size_t ordinal) {
    if (ordinal < workers) first_batch.arrive_and_wait();
    if (ordinal == 1) {
      available = std::this_thread::get_id();
    } else if (ordinal < workers) {
      Check(done.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    } else {
      Check(available == std::this_thread::get_id() && ordinal == next++);
      if (ordinal + 1 == count) suffix_done.set_value();
    }
    return ordinal;
  };
  Check(ExportRecords(count, workers, prepare, [](std::size_t) {
    return RecordCharge{1, 1};
  }, [&](std::size_t ordinal, std::size_t result) {
    Check(result == ordinal && !written[ordinal]);
    written[ordinal] = true;
    return 0;
  }, nullptr, order) == 0);
  Check(next == count);
  for (bool present : written) Check(present);
}
// Exercise both directions without depending on host topology or QoS.
struct SyntheticPlacement : abcd::tools::CpuPlan {
  // Let the efficiency role enter placement first, even if its thread
  // was launched last. Neither role owns the first task.
  mutable std::latch slow_entered{1};
  static inline thread_local abcd::tools::WorkerClass current;
  bool Apply(abcd::tools::WorkerClass role) const {
    current = role;
    if (role == abcd::tools::WorkerClass::kEfficiency) slow_entered.count_down();
    else slow_entered.wait();
    return true;
  }
};

void CheckSharedQueue(abcd::tools::WorkerClass blocked, abcd::tools::RecordWriteOrder order) {
  using namespace abcd::tools;
  SyntheticPlacement cpu;
  cpu.policy = CpuPolicy::kBalanced;
  cpu.performance = cpu.efficiency = 1;
  std::promise<void> release;
  auto ready = release.get_future();
  std::latch both(2);
  constexpr std::size_t count = 7;
  RecordPipelineMetrics metrics;
  std::array<bool, count> seen{};
  Check(ExportRecords(count, 2, [&](std::size_t i) {
    // Both classes may claim first. Neither waits for the other to start.
    if (i < 2) both.arrive_and_wait();
    if (SyntheticPlacement::current == blocked) {
      Check(i < 2 && ready.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    } else if (i + 1 == count) {
      release.set_value();
    }
    return i;
  }, [](std::size_t) { return RecordCharge{1, 1}; },
  [&](std::size_t i, std::size_t result) {
    Check(i == result && !seen[i]);
    seen[i] = true;
    return 0;
  }, &metrics, order, cpu) == 0);
  for (bool present : seen) Check(present);
  Check(metrics.performance_workers == 1 && metrics.efficiency_workers == 1);
  Check(metrics.performance_claims == (blocked == WorkerClass::kPerformance ? 1 : count - 1));
  Check(metrics.performance_claims + metrics.efficiency_claims == count);
}

void CheckBytecodeBuckets() {
  using namespace abcd::tools;
  using abcd::abc::RecordInfo;
  constexpr std::array<std::size_t, 7> selection{4, 1, 6, 2, 3, 0, 5};
  std::vector<RecordInfo> records(selection.size());
  constexpr std::uint64_t sizes[]{8191, 4095, 4096, 0, 1, UINT64_MAX, 8192};
  for (std::size_t i = 0; i < selection.size(); ++i)
    records[selection[i]].instruction_bytes = sizes[i];
  const RecordSchedule schedule(records, selection, 0);
  // Equal bit widths preserve input order within the bucket, not exact size.
  Check(std::ranges::equal(schedule.Ordinals(), std::array{3u, 4u, 1u, 0u, 2u, 6u, 5u}));
  const RecordSchedule warm(records, selection, 6);
  Check(std::ranges::equal(warm.Ordinals(), std::array{0u, 1u, 2u, 3u, 4u, 5u, 6u}));
  Check(RecordSchedule(records, selection, selection.size()).Ordinals().empty());
  const auto charge = [](std::size_t) { return RecordCharge{kQueuedSourceBytes + 1, 1}; };
  SyntheticPlacement cpu;
  cpu.policy = CpuPolicy::kBalanced;
  cpu.performance = cpu.efficiency = 1;
  std::latch started(2);
  std::array<bool, selection.size()> seen{};
  auto prepare = [&](std::size_t i) {
    const bool fast = SyntheticPlacement::current == WorkerClass::kPerformance;
    if (i == 3 || i == 5) {
      Check(fast == (i == 5));
      started.arrive_and_wait();
    }
    return i;
  };
  auto write = [&](std::size_t ordinal, std::size_t result) {
    Check(ordinal == result && !seen[ordinal]);
    seen[ordinal] = true;
    return 0;
  };
  Check(ExportRecords(selection.size(), 2, prepare, charge, write, nullptr,
                      RecordWriteOrder::kCompletion, cpu, schedule) == 0);
  for (bool present : seen) Check(present);
  try {
    ExportRecords(selection.size(), 2, prepare, charge, write, nullptr,
                  RecordWriteOrder::kInput, cpu, schedule);
    Check(false);
  } catch (const std::invalid_argument&) {}
  for (std::size_t count : {200, 201, 400, 800, 1600}) {
    std::vector<RecordInfo> batch(count);
    std::vector<std::size_t> selected(count);
    for (std::size_t i = 0; i < count; ++i) {
      selected[i] = i;
      batch[i].instruction_bytes = std::uint64_t{1} << (i % 64);
    }
    const RecordSchedule plan(batch, selected, 0);
    std::vector<bool> visited(count);
    std::uint64_t last = 0;
    Check(plan.Ordinals().size() == count);
    for (auto i : plan.Ordinals()) {
      Check(i < count && !visited[i] && last <= batch[i].instruction_bytes);
      visited[i] = true;
      last = batch[i].instruction_bytes;
    }
  }
}

void CheckCpuPlan() {
  using namespace abcd::tools;
  constexpr auto fast = WorkerClass::kPerformance, slow = WorkerClass::kEfficiency;
  CpuPlan cpu;
  Check(cpu.Automatic(0) == 1);
  cpu.policy = CpuPolicy::kBalanced;
  Check(cpu.Automatic(12) == 12 && cpu.Role(0) == WorkerClass::kSystem);
  Check(cpu.Automatic(1) == 1 && cpu.Automatic(2) == 2 && cpu.Automatic(3) == 3);
  cpu.allowed_threads = 4;
  Check(cpu.Automatic(24) == 4);
  cpu.allowed_threads = 0;
  cpu.performance = 4;
  cpu.efficiency = 6;
  Check(cpu.RequestsPlacement() && cpu.Automatic(14) == 10 && cpu.Role(3) == fast && cpu.Role(4) == slow && cpu.Role(10) == fast);
  cpu.policy = CpuPolicy::kPerformance;
  Check(cpu.Automatic(14) == 4 && cpu.Role(7) == fast);
  cpu.policy = CpuPolicy::kEfficiency;
  Check(cpu.Automatic(14) == 6 && cpu.Role(0) == slow);
  cpu.policy = CpuPolicy::kAuto;
  Check(!cpu.RequestsPlacement() && cpu.Automatic(14) == 14 && cpu.Role(0) == fast && cpu.Role(4) == slow);
  // In auto the logical roles must survive even when any OS placement
  // attempt would fail. Also exercise the manual placement fallback.
  struct RejectedPlacement : CpuPlan {
    mutable std::atomic<unsigned> attempts{0};
    bool Apply(WorkerClass) const { ++attempts; return false; }
  } placement;
  placement.performance = placement.efficiency = 1;
  for (auto policy : {CpuPolicy::kAuto, CpuPolicy::kBalanced}) {
    placement.policy = policy;
    RecordPipelineMetrics pipeline;
    Check(ExportRecords(201, 2, [](std::size_t i) { return i; },
        [](std::size_t) { return RecordCharge{1, 1}; },
        [](std::size_t i, std::size_t value) { return i == value ? 0 : 1; },
        &pipeline, RecordWriteOrder::kCompletion, placement) == 0);
    const bool automatic = policy == CpuPolicy::kAuto;
    Check(placement.attempts == (automatic ? 0u : 2u));
    Check(pipeline.performance_workers == automatic && pipeline.efficiency_workers == automatic);
    Check(pipeline.performance_claims + pipeline.efficiency_claims == (automatic ? 201u : 0u));
  }
  for (auto order : {RecordWriteOrder::kInput, RecordWriteOrder::kCompletion}) {
    CheckSharedQueue(slow, order);
    CheckSharedQueue(fast, order);
  }
}
}  // namespace

int main() {
  for (auto order : {abcd::tools::RecordWriteOrder::kInput, abcd::tools::RecordWriteOrder::kCompletion}) {
    using namespace abcd::tools;
    std::array<unsigned, 3> attempts{}, writes{};
    const bool deferred = order == RecordWriteOrder::kCompletion;
    Check(ExportWithSerialRetry(3, 2, [&](std::size_t i) {
      ++attempts[i];
      return i == 0 || (i == 1 && attempts[i] == 1);
    }, [](bool) { return RecordCharge{1, 1}; }, [&](std::size_t i, bool failed) {
      ++writes[i];
      Check(failed == (i == 0 || (i == 1 && !deferred)));
      return 0;
    }, [](bool failed) { return failed; }, nullptr, order, {}, {}) == 0);
    for (std::size_t i = 0; i < writes.size(); ++i) {
      Check(writes[i] == 1 && attempts[i] == (deferred && i < 2 ? 2U : 1U));
    }
  }
  {
    using Slots = abcd::tools::RecordCacheSlots;
    std::vector<abcd::abc::RecordInfo> records(Slots::kCount * 2);
    Slots slots;
    for (std::size_t i = 0; i < records.size(); ++i) slots.Consider(i, records);
    for (std::size_t i = 0; i < records.size(); ++i) Check(slots.Owns(i) == (i < Slots::kCount));
    const auto later = Slots::kCount;
    const auto earlier = Slots::Slot(later);
    Check(earlier != 0);
    records[later].method_count = 10;
    Slots shard;
    shard.Consider(later, records);
    shard.Consider(earlier, records);
    Check(shard.Owns(later) && !shard.Owns(earlier));
    slots.Consider(later, records);
    Check(slots.Owns(later) && !slots.Owns(earlier));
  }
  using namespace abcd::tools;
  CheckCpuPlan();
  // An explicit request above hardware concurrency remains legal. Only
  // actual records can start workers, including on small CI hosts.
  Check(ExportRecords(1, std::numeric_limits<unsigned>::max(), [](std::size_t i) { return i; },
      [](std::size_t) { return RecordCharge{1, 1}; },
      [](std::size_t i, std::size_t value) { return i == value ? 0 : 1; }) == 0);
  CheckBytecodeBuckets();
  CheckManifestRows();
  CheckNextAvailableWorker(abcd::tools::RecordWriteOrder::kInput);
  CheckNextAvailableWorker(abcd::tools::RecordWriteOrder::kCompletion);
  constexpr unsigned workers = 8;
  constexpr std::size_t records = 201;
  std::array<std::atomic<unsigned>, records> visits{};
  std::latch started(workers);
  std::size_t written = 0;
  const auto prepare = [&](std::size_t i) {
    ++visits[i];
    if (i < workers) started.arrive_and_wait();
    return i;
  };
  const auto bytes = [](std::size_t i) {
    return RecordCharge{i % 3 ? kQueuedSourceBytes / 2 : kQueuedSourceBytes + 1, 1};
  };
  RecordPipelineMetrics metrics;
  Check(ExportRecords(records, workers, prepare, bytes, [&](std::size_t i, std::size_t result) {
    Check(i == written++ && result == i);
    return 0;
  }, &metrics) == 0);
  Check(metrics.peak_output_bytes <= 2 * kQueuedSourceBytes + 1);
  Check(metrics.peak_prepared_source_capacity >= 1 && metrics.peak_prepared_source_capacity < records);
  Check(metrics.writer_work_ns);
  Check(written == records);
  for (auto& visit : visits) Check(visit == 1);

  // A slow first record must not prevent independent source files from reaching
  // disk, including files beyond the entire read-ahead window.
  std::promise<void> last_written;
  auto last = last_written.get_future();
  std::array<bool, records> published{};
  Check(ExportRecords(records, 2, [&](std::size_t i) {
    if (i == 0) Check(last.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    return i;
  }, bytes, [&](std::size_t i, std::size_t result) {
    Check(i == result && !published[i]);
    published[i] = true;
    if (i + 1 == records) last_written.set_value();
    return 0;
  }, nullptr, RecordWriteOrder::kCompletion) == 0);
  for (const bool file : published) Check(file);

  // One CPU worker can prepare the second record while the first is on disk.
  std::promise<void> next;
  auto second = next.get_future();
  Check(ExportRecords(2, 1, [&](std::size_t i) {
    if (i == 1) next.set_value();
    return i;
  }, [](std::size_t) { return RecordCharge{1, 1}; }, [&](std::size_t i, std::size_t) {
    if (!i) Check(second.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    return 0;
  }) == 0);

  // An output error or compute exception wakes blocked publishers and joins
  // every worker before the staging tree and borrowed input are destroyed.
  Check(ExportRecords(records, workers, [](std::size_t i) { return i; }, bytes,
                      [](std::size_t i, std::size_t) { return i == 3 ? 19 : 0; }) == 19);
  try {
    ExportRecords(records, workers, [](std::size_t i) {
      if (i == 4) throw std::runtime_error("record");
      return i;
    }, bytes, [](std::size_t, std::size_t) { return 0; });
    std::abort();
  } catch (const std::runtime_error&) {}
  try {
    ExportRecords(records, workers, [](std::size_t i) { return i; }, bytes,
                  [](std::size_t, std::size_t) -> int { throw std::runtime_error("output"); });
    std::abort();
  } catch (const std::runtime_error&) {}
  std::size_t published_results = 0;
  Check(ExportRecords(records, workers, [](std::size_t ordinal) {
    return ordinal;
  }, bytes, [&](std::size_t ordinal, std::size_t result) {
    Check(ordinal == result);
    ++published_results;
    return 0;
  }) == 0);
  Check(published_results == records);
  Check(ExportRecords(0, 0, [](std::size_t) { std::abort(); return 0; },
                      bytes, [](std::size_t, int) { std::abort(); return 0; }) == 0);
}
