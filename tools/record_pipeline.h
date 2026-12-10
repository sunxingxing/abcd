#ifndef ABCD_TOOLS_RECORD_PIPELINE_H_
#define ABCD_TOOLS_RECORD_PIPELINE_H_

#if !defined(_WIN32)
#include <pthread.h>
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace abcd::tools {

// Export acceptance includes eight compute workers. The caller is the sole
// disk writer and owns the ordered manifest and atomic publication.
inline constexpr unsigned kMaxRecordWorkers = 8;
inline constexpr std::size_t kQueuedSourceBytes = 8 * 1024 * 1024;

enum class RecordWriteOrder { kInput, kCompletion };

struct RecordPipelineMetrics {
  std::uint64_t worker_dispatch_wait_ns = 0;
  std::uint64_t worker_window_wait_ns = 0;
  std::uint64_t worker_output_wait_ns = 0;
  std::uint64_t writer_input_wait_ns = 0;
  std::uint64_t writer_work_ns = 0;
  std::uint64_t staggered_prepare_wall_ns = 0;
  std::uint64_t exclusive_prepare_wall_ns = 0;
  std::size_t peak_output_bytes = 0;
};

inline bool ValidRecordOrdinals(std::span<const std::size_t> ordinals, std::size_t count) {
  return ordinals.empty() || (ordinals.back() < count && std::ranges::is_sorted(ordinals) &&
                             std::ranges::adjacent_find(ordinals) == ordinals.end());
}

class RecordThreads {
 public:
  explicit RecordThreads(std::function<void()> work);
  ~RecordThreads();
  RecordThreads(const RecordThreads&) = delete;
  RecordThreads& operator=(const RecordThreads&) = delete;
  void Start(unsigned count);
 private:
  std::function<void()> work_;
#if defined(_WIN32)
  static unsigned __stdcall Run(void* state) noexcept;
  std::vector<void*> threads_;
#else
  static void* Run(void* state) noexcept;
  std::vector<pthread_t> threads_;
#endif
};

// Each worker holds at most one completed record while waiting for admission.
// Additional read-ahead is bounded by both slots and payload bytes. The next
// record can transfer directly to the writer even if it exceeds the queue
// budget. Only this one record may bypass it, so reorder cannot deadlock.
template<class Prepare, class Charge, class Write>
int ExportRecords(std::size_t count, unsigned requested, Prepare prepare, Charge charge, Write write,
                  RecordPipelineMetrics* metrics = nullptr,
                  RecordWriteOrder order = RecordWriteOrder::kInput,
                  std::span<const std::size_t> staggered = {}) {
  if (!count) return 0;
  if (!requested || requested > kMaxRecordWorkers) throw std::invalid_argument("record workers");
  if ((!staggered.empty() && order != RecordWriteOrder::kCompletion) ||
      !ValidRecordOrdinals(staggered, count)) throw std::invalid_argument("staggered record schedule");
  const auto workers = static_cast<unsigned>(std::min<std::size_t>(count, requested));
  using Result = std::invoke_result_t<Prepare&, std::size_t>;
  struct Slot {
    std::optional<Result> result;
    std::size_t ordinal = 0;
    std::size_t bytes = 0;
  };
  // Four positions per worker absorb bursts of prepared records.
  // Capacity is fixed before launching threads. Payload admission is separate.
  constexpr std::size_t kReadAheadPerWorker = 4;
  std::vector<Slot> slots(std::min(count, kReadAheadPerWorker * workers));
  std::mutex mutex;
  std::condition_variable changed;
  std::size_t claimed = 0, completed = 0, written = 0, queued_bytes = 0;
  std::size_t next_ordinary = 0;
  auto skipped = staggered.begin(), next_staggered = staggered.begin();
  const auto skip_staggered = [&] {
    while (skipped != staggered.end() && next_ordinary == *skipped) {
      ++next_ordinary;
      ++skipped;
    }
  };
  skip_staggered();
  bool preparing_staggered = false;
  const auto can_prepare_staggered = [&] {
    return !preparing_staggered && next_staggered != staggered.end();
  };
  bool stopping = false;
  std::exception_ptr failure;
  auto stop = [&] {
    {
      std::lock_guard lock(mutex);
      stopping = true;
    }
    changed.notify_all();
  };
  using Clock = std::chrono::steady_clock;
  const auto elapsed = [](Clock::time_point since) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - since).count();
  };
  const auto wait = [&](std::unique_lock<std::mutex>& lock, auto ready,
                        std::uint64_t RecordPipelineMetrics::* metric) {
    if (ready()) return;
    const auto start = metrics ? Clock::now() : Clock::time_point{};
    changed.wait(lock, ready);
    if (metrics) metrics->*metric += elapsed(start);
  };
  RecordThreads pool([&] {
    try {
      std::unique_lock lock(mutex);
      for (;;) {
        wait(lock, [&] {
          return stopping || claimed == count || next_ordinary < count || can_prepare_staggered();
        }, &RecordPipelineMetrics::worker_dispatch_wait_ns);
        if (stopping || claimed == count) return;
        // Reserve the one large-record turn before claiming work. Workers
        // unable to take that turn can still take an independent ordinary job.
        const bool large = can_prepare_staggered() && *next_staggered < next_ordinary;
        const auto ordinal = large ? *next_staggered++ : next_ordinary++;
        if (large) preparing_staggered = true;
        else skip_staggered();
        ++claimed;
        lock.unlock();
        const auto start = metrics && large ? Clock::now() : Clock::time_point{};
        auto result = prepare(ordinal);
        const auto prepare_ns = metrics && large ? elapsed(start) : 0;
        const auto bytes = charge(result);
        lock.lock();
        if (large) {
          if (metrics) metrics->staggered_prepare_wall_ns += prepare_ns;
          preparing_staggered = false;
          changed.notify_all();
        }
        // Input-ordered export does not reorder claims. Unique source files
        // and manifests with a reorder index may publish in completion order.
        const auto ticket = order == RecordWriteOrder::kInput ? ordinal : completed++;
        wait(lock, [&] { return stopping || ticket - written < slots.size(); },
             &RecordPipelineMetrics::worker_window_wait_ns);
        wait(lock, [&] {
          return stopping || ticket == written ||
              (bytes <= kQueuedSourceBytes && queued_bytes <= kQueuedSourceBytes - bytes);
        }, &RecordPipelineMetrics::worker_output_wait_ns);
        if (stopping) return;
        auto& slot = slots[ticket % slots.size()];
        slot.result.emplace(std::move(result));
        slot.ordinal = ordinal;
        slot.bytes = bytes;
        queued_bytes += bytes;
        if (metrics) metrics->peak_output_bytes = std::max(metrics->peak_output_bytes, queued_bytes);
        changed.notify_all();
      }
    } catch (...) {
      {
        std::lock_guard lock(mutex);
        if (!failure) failure = std::current_exception();
        stopping = true;
      }
      changed.notify_all();
    }
  });
  try {
    pool.Start(workers);
    for (std::size_t ticket = 0; ticket < count; ++ticket) {
      std::unique_lock lock(mutex);
      auto& slot = slots[ticket % slots.size()];
      wait(lock, [&] { return stopping || slot.result.has_value(); },
           &RecordPipelineMetrics::writer_input_wait_ns);
      if (failure) std::rethrow_exception(failure);
      const auto ordinal = slot.ordinal;
      const auto bytes = slot.bytes;
      {
        auto result = std::move(*slot.result);
        slot.result.reset();
        lock.unlock();
        const auto start = metrics ? Clock::now() : Clock::time_point{};
        const int status = write(ordinal, result);
        if (metrics) metrics->writer_work_ns += elapsed(start);
        if (status) {
          stop();
          return status;
        }
      }
      lock.lock();
      queued_bytes -= bytes;
      ++written;
      lock.unlock();
      changed.notify_all();
    }
  } catch (...) {
    stop();
    throw;
  }
  return 0;
}

// Exclusive ordinals are sorted and unique. The writer accepts original
// ordinals out of order, as it does for completion-order publication.
template<class Prepare, class Charge, class Write>
int ExportRecordsWithExclusive(std::size_t count, unsigned requested,
                               std::span<const std::size_t> exclusive, Prepare prepare, Charge charge,
                               Write write, RecordPipelineMetrics* metrics, RecordWriteOrder order,
                               std::span<const std::size_t> staggered = {}) {
  if (exclusive.empty()) return ExportRecords(count, requested, prepare, charge, write, metrics, order, staggered);
  if (order != RecordWriteOrder::kCompletion || !requested || requested > kMaxRecordWorkers ||
      !ValidRecordOrdinals(exclusive, count) || !ValidRecordOrdinals(staggered, count) ||
      std::ranges::any_of(exclusive, [&](std::size_t ordinal) {
        return std::ranges::binary_search(staggered, ordinal);
      }))
    throw std::invalid_argument("exclusive record schedule");
  using Clock = std::chrono::steady_clock;
  for (const auto ordinal : exclusive) {
    const auto preparing = metrics ? Clock::now() : Clock::time_point{};
    auto result = prepare(ordinal);
    const auto start = metrics ? Clock::now() : Clock::time_point{};
    if (metrics) metrics->exclusive_prepare_wall_ns +=
        std::chrono::duration_cast<std::chrono::nanoseconds>(start - preparing).count();
    const int status = write(ordinal, result);
    if (metrics)
      metrics->writer_work_ns +=
          std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    if (status) return status;
  }
  std::vector<std::size_t> parallel;
  parallel.reserve(count - exclusive.size());
  std::vector<std::size_t> parallel_staggered;
  parallel_staggered.reserve(staggered.size());
  auto next_exclusive = exclusive.begin();
  auto next_staggered = staggered.begin();
  for (std::size_t ordinal = 0; ordinal < count; ++ordinal) {
    if (next_exclusive != exclusive.end() && *next_exclusive == ordinal) {
      ++next_exclusive;
    } else {
      if (next_staggered != staggered.end() && *next_staggered == ordinal) {
        parallel_staggered.push_back(parallel.size());
        ++next_staggered;
      }
      parallel.push_back(ordinal);
    }
  }
  const auto parallel_prepare = [&](std::size_t i) { return prepare(parallel[i]); };
  const auto parallel_write = [&](std::size_t i, auto& result) { return write(parallel[i], result); };
  return ExportRecords(parallel.size(), requested, parallel_prepare, charge, parallel_write, metrics, order,
                       parallel_staggered);
}

}  // namespace abcd::tools
#endif  // ABCD_TOOLS_RECORD_PIPELINE_H_
