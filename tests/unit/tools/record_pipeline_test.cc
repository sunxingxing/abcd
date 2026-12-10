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

void CheckExclusiveRecords() {
  using namespace abcd::tools;
  constexpr std::array<std::size_t, 2> exclusive{1, 4};
  constexpr std::array<std::size_t, 2> staggered{2, 5};
  std::array<bool, 7> published{};
  unsigned written = 0;
  const auto prepare = [&](std::size_t ordinal) {
    if (ordinal != 1 && ordinal != 4) Check(published[1] && published[4]);
    return ordinal;
  };
  const auto charge = [](std::size_t) { return 1; };
  const auto write = [&](std::size_t ordinal, std::size_t result) {
    Check(ordinal == result && !published[ordinal]);
    if (written < exclusive.size()) Check(ordinal == exclusive[written]);
    published[ordinal] = true;
    ++written;
    return 0;
  };
  RecordPipelineMetrics metrics;
  Check(ExportRecordsWithExclusive(published.size(), kMaxRecordWorkers, exclusive, prepare, charge,
      write, &metrics, RecordWriteOrder::kCompletion, staggered) == 0);
  Check(written == published.size());
  for (const bool file : published) Check(file);

  unsigned prepared = 0;
  Check(ExportRecordsWithExclusive(published.size(), kMaxRecordWorkers, exclusive,
      [&](std::size_t ordinal) {
        ++prepared;
        return ordinal;
      }, charge, [](std::size_t ordinal, std::size_t result) {
        Check(ordinal == 1 && result == 1);
        return 7;
      }, nullptr, RecordWriteOrder::kCompletion) == 7);
  Check(prepared == 1);
}

void CheckStaggeredRecordsDoNotParkOrdinaryWorkers() {
  using namespace abcd::tools;
  constexpr std::array<std::size_t, kMaxRecordWorkers> staggered{0, 1, 2, 3, 4, 5, 6, 7};
  for (const std::size_t count : {200U, 201U}) {
    std::promise<void> last_ordinary;
    auto ordinary_written = last_ordinary.get_future();
    std::atomic<unsigned> running_staggered = 0;
    std::vector<bool> written(count);
    RecordPipelineMetrics metrics;
    const auto prepare = [&](std::size_t ordinal) {
      if (ordinal < staggered.size()) {
        Check(running_staggered.fetch_add(1) == 0);
        if (!ordinal)
          Check(ordinary_written.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        Check(running_staggered.fetch_sub(1) == 1);
      }
      return ordinal;
    };
    const auto write = [&](std::size_t ordinal, std::size_t prepared) {
      Check(ordinal == prepared && !written[ordinal]);
      written[ordinal] = true;
      if (ordinal == count - 1) last_ordinary.set_value();
      return 0;
    };
    Check(ExportRecords(count, kMaxRecordWorkers, prepare, [](std::size_t) { return 1; }, write,
                        &metrics, RecordWriteOrder::kCompletion, staggered) == 0);
    Check(std::ranges::all_of(written, [](bool value) { return value; }));
    Check(metrics.staggered_prepare_wall_ns > 0);
  }
  try {
    ExportRecords(staggered.size(), kMaxRecordWorkers, [](std::size_t) -> std::size_t {
      throw std::runtime_error("staggered record");
    }, [](std::size_t) { return 1; }, [](std::size_t, std::size_t) { return 0; },
        nullptr, RecordWriteOrder::kCompletion, staggered);
    Check(false);
  } catch (const std::runtime_error& error) {
    Check(std::string_view(error.what()) == "staggered record");
  }
}
}  // namespace

int main() {
  CheckManifestRows();
  CheckExclusiveRecords();
  CheckStaggeredRecordsDoNotParkOrdinaryWorkers();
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
    return i % 3 ? kQueuedSourceBytes / 2 : kQueuedSourceBytes + 1;
  };
  RecordPipelineMetrics metrics;
  Check(ExportRecords(records, workers, prepare, bytes, [&](std::size_t i, std::size_t result) {
    Check(i == written++ && result == i);
    return 0;
  }, &metrics) == 0);
  Check(metrics.peak_output_bytes <= 2 * kQueuedSourceBytes + 1);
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
  }, [](std::size_t) { return 1; }, [&](std::size_t i, std::size_t) {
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
  // A worker observing a process-wide breach must stop publication and
  // preserve the measured peak across the worker join.
  constexpr auto peak = abcd::kProcessMemoryBytes + 1;
  try {
    ExportRecords(records, workers, [](std::size_t i) {
      if (i == 4) abcd::CheckProcessMemory(abcd::kProcessMemoryBytes + 1);
      return i;
    }, bytes, [](std::size_t, std::size_t) { return 0; });
    std::abort();
  } catch (const abcd::ProcessMemoryFailure& failure) {
    Check(failure.peak == peak);
  }
  Check(ExportRecords(0, 0, [](std::size_t) { std::abort(); return 0; },
                      bytes, [](std::size_t, int) { std::abort(); return 0; }) == 0);
}
