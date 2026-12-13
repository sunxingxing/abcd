// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#if defined(_WIN32)
#include "../../../src/corpus/windows_file.h"
#else
#include <unistd.h>
#endif

#include "record_manifest.h"
#include "record_pipeline.h"
#include "abcd/process_memory.h"

#include <array>
#include <atomic>
#include <cstdlib>
#include <future>
#include <latch>
#include <sstream>
#include <stdexcept>
#include <string_view>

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
  Check(std::filesystem::is_empty(staging));
  Check(std::filesystem::remove(staging));
}

void CheckStaggeredRecordsDoNotParkOrdinaryWorkers(bool overlap) {
  using namespace abcd::tools;
  constexpr std::array<std::size_t, kMaxRecordWorkers> staggered{0, 1, 2, 3, 4, 5, 6, 7};
  const unsigned staggered_workers = overlap ? 2 : 1;
  const auto can_overlap = overlap ? +[] { return true; } : +[] { return false; };
  for (const std::size_t count : {200U, 201U}) {
    std::promise<void> last_ordinary, second_staggered;
    const auto ordinary_written = last_ordinary.get_future().share();
    auto second_started = second_staggered.get_future();
    std::atomic<unsigned> running_staggered = 0;
    std::vector<bool> written(count);
    RecordPipelineMetrics metrics;
    const auto prepare = [&](std::size_t ordinal) {
      if (ordinal < staggered.size()) {
        Check(running_staggered.fetch_add(1) < staggered_workers);
        if (overlap && ordinal == 1) second_staggered.set_value();
        if (ordinal < staggered_workers)
          Check(ordinary_written.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        if (overlap && ordinal == 0)
          Check(second_started.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        --running_staggered;
      }
      return ordinal;
    };
    const auto write = [&](std::size_t ordinal, std::size_t prepared) {
      Check(ordinal == prepared && !written[ordinal]);
      written[ordinal] = true;
      if (ordinal == count - 1) last_ordinary.set_value();
      return 0;
    };
    // With two workers an early second large claim would park both workers.
    Check(ExportRecords(count, 2, prepare, [](std::size_t) { return RecordCharge{1, 1}; }, write,
                        &metrics, RecordWriteOrder::kCompletion, staggered, can_overlap) == 0);
    Check(std::ranges::all_of(written, [](bool value) { return value; }));
    Check(metrics.staggered_prepare_wall_ns > 0);
    Check(metrics.peak_staggered_workers == staggered_workers);
    Check(metrics.peak_staggered_handoffs == 0);
  }
}

void CheckLateLargeRecordStartsWithOrdinaryWork() {
  using namespace abcd::tools;
  constexpr std::size_t count = 201;
  constexpr std::array<std::size_t, 1> staggered{count - 1};
  std::promise<void> large, ordinary;
  auto large_started = large.get_future().share();
  auto ordinary_started = ordinary.get_future();
  std::vector<bool> written(count);
  const auto prepare = [&](std::size_t ordinal) {
    if (ordinal == staggered.front()) {
      large.set_value();
      Check(ordinary_started.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    } else {
      if (ordinal == 0) ordinary.set_value();
      Check(large_started.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    }
    return ordinal;
  };
  const auto write = [&](std::size_t ordinal, std::size_t result) {
    Check(ordinal == result && !written[ordinal]);
    written[ordinal] = true;
    return 0;
  };
  Check(ExportRecords(count, 2, prepare, [](std::size_t) { return RecordCharge{1, 1}; },
                      write, nullptr, RecordWriteOrder::kCompletion, staggered) == 0);
  Check(std::ranges::all_of(written, [](bool value) { return value; }));
}

void CheckStaggeredWorkerReuse() {
  using namespace abcd::tools;
  constexpr std::array<std::size_t, 6> large{1, 4, 7, 10, 13, 16};
  std::array<std::thread::id, 21> prepared_by{};
  const auto prepare = [&](std::size_t ordinal) {
    prepared_by[ordinal] = std::this_thread::get_id();
    return ordinal;
  };
  auto charge = [&](std::size_t ordinal) {
    return RecordCharge{std::ranges::binary_search(large, ordinal) ? kQueuedSourceBytes + 1 : 1, 1};
  };
  const auto write = [](std::size_t ordinal, std::size_t result) {
    Check(ordinal == result);
    return 0;
  };
  Check(ExportRecords(prepared_by.size(), 4, prepare, charge, write, nullptr,
                      RecordWriteOrder::kCompletion, large) == 0);
  for (auto ordinal : large) Check(prepared_by[ordinal] == prepared_by[large.front()]);
  std::size_t next = 0;
  Check(ExportRecords(prepared_by.size(), 1, prepare, charge,
                      [&](std::size_t ordinal, std::size_t) {
                        Check(ordinal == next++);
                        return 0;
                      }, nullptr, RecordWriteOrder::kCompletion, large) == 0);
  Check(next == prepared_by.size());
}

void CheckOversizedHandoff(bool overlap) {
  using namespace abcd::tools;
  constexpr std::array<std::size_t, kMaxRecordWorkers> staggered{0, 1, 2, 3, 4, 5, 6, 7};
  constexpr std::size_t capacity = kQueuedSourceBytes + 1;
  const auto can_overlap = overlap ? +[] { return true; } : +[] { return false; };
  std::atomic<unsigned> held = 0;
  const unsigned limit = overlap ? 2 : 1;
  RecordPipelineMetrics metrics;
  const auto prepare = [&](std::size_t ordinal) {
    Check(++held <= limit);
    return ordinal;
  };
  const auto charge = [](std::size_t) { return RecordCharge{capacity, capacity}; };
  const auto write = [&](std::size_t ordinal, std::size_t result) {
    Check(result == ordinal);
    --held;
    return 0;
  };
  Check(ExportRecords(staggered.size(), kMaxRecordWorkers, prepare, charge, write,
                      &metrics, RecordWriteOrder::kCompletion, staggered, can_overlap) == 0);
  Check(held == 0 && metrics.peak_prepared_source_capacity <= capacity * limit);
  Check(metrics.peak_staggered_handoffs >= 1 && metrics.peak_staggered_handoffs <= limit);
}

void CheckStaggeredPrepareFailure() {
  using namespace abcd::tools;
  constexpr std::array<std::size_t, kMaxRecordWorkers> staggered{0, 1, 2, 3, 4, 5, 6, 7};
  try {
    ExportRecords(staggered.size(), kMaxRecordWorkers, [](std::size_t) -> std::size_t {
      throw std::runtime_error("staggered record");
    }, [](std::size_t) { return RecordCharge{1, 1}; }, [](std::size_t, std::size_t) { return 0; },
        nullptr, RecordWriteOrder::kCompletion, staggered);
    Check(false);
  } catch (const std::runtime_error& error) {
    Check(std::string_view(error.what()) == "staggered record");
  }
}
}  // namespace

int main() {
  CheckLateLargeRecordStartsWithOrdinaryWork();
  CheckManifestRows();
  CheckStaggeredRecordsDoNotParkOrdinaryWorkers(false);
  CheckStaggeredRecordsDoNotParkOrdinaryWorkers(true);
  CheckStaggeredPrepareFailure();
  CheckStaggeredWorkerReuse();
  CheckOversizedHandoff(false);
  CheckOversizedHandoff(true);
  using namespace abcd::tools;
  constexpr unsigned workers = kMaxRecordWorkers;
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
  std::size_t published_after_warning = 0;
  Check(ExportRecords(records, workers, [](std::size_t ordinal) {
#if defined(ABCD_NO_RESOURCE_DIAGNOSTICS)
    Check(!abcd::CheckProcessMemory(abcd::kProcessMemoryBytes + 1));
#else
    Check(abcd::CheckProcessMemory(abcd::kProcessMemoryBytes + 1));
#endif
    return ordinal;
  }, bytes, [&](std::size_t ordinal, std::size_t result) {
    Check(ordinal == result);
    ++published_after_warning;
    return 0;
  }) == 0);
  Check(published_after_warning == records);
  Check(ExportRecords(0, 0, [](std::size_t) { std::abort(); return 0; },
                      bytes, [](std::size_t, int) { std::abort(); return 0; }) == 0);
}
