// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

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
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace abcd::tools {

// Auto follows logical processors. Keep explicit -j8 valid on smaller
// hosts for reproducible exports, including when detection returns zero.
struct RecordWorkerCounts {
  unsigned automatic;
  unsigned maximum;
};

constexpr RecordWorkerCounts RecordWorkersFor(unsigned hardware_threads) {
  constexpr unsigned kPortableWorkerCount = 8;
  return {std::max(1u, hardware_threads), std::max(kPortableWorkerCount, hardware_threads)};
}

inline RecordWorkerCounts RecordWorkers() {
  static const auto counts = RecordWorkersFor(std::thread::hardware_concurrency());
  return counts;
}

inline constexpr std::size_t kQueuedSourceBytes = 8 * 1024 * 1024;

enum class RecordWriteOrder { kInput, kCompletion };

struct RecordCharge {
  std::size_t admission_bytes;
  std::size_t source_capacity;
};

struct RecordPipelineMetrics {
  std::uint64_t worker_window_wait_ns = 0;
  std::uint64_t worker_output_wait_ns = 0;
  std::uint64_t writer_input_wait_ns = 0;
  std::uint64_t writer_work_ns = 0;
  std::size_t peak_output_bytes = 0;
  std::uint64_t peak_prepared_source_capacity = 0;
};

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

// Each worker holds at most one completed record while waiting for admission. Additional read-ahead is
// bounded by both slots and payload bytes. The next record can always transfer directly to the writer.
// Only this one record may bypass it, so reorder cannot deadlock.
template<class Prepare, class Charge, class Write>
int ExportRecords(std::size_t count, unsigned requested, Prepare prepare, Charge charge, Write write,
                  RecordPipelineMetrics* metrics = nullptr,
                  RecordWriteOrder order = RecordWriteOrder::kInput) {
  if (!count) return 0;
  if (!requested || requested > RecordWorkers().maximum) throw std::invalid_argument("record workers");
  const auto workers = static_cast<unsigned>(std::min<std::size_t>(count, requested));
  using Result = std::invoke_result_t<Prepare&, std::size_t>;
  struct Slot {
    std::optional<Result> result;
    std::size_t ordinal = 0;
    RecordCharge charge{};
  };
  // Four positions per worker absorb bursts of prepared records.
  // Capacity is fixed before launching threads. Payload admission is separate.
  constexpr std::size_t kReadAheadPerWorker = 4;
  std::vector<Slot> slots(workers > count / kReadAheadPerWorker ? count : kReadAheadPerWorker * workers);
  std::mutex mutex;
  std::condition_variable changed;
  std::size_t claimed = 0, completed = 0, written = 0, queued_bytes = 0;
  std::uint64_t prepared_source_capacity = 0;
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
      // Claim exactly the next selected input under the queue lock. Only
      // publication order depends on the writer, never the worker or size.
      while (!stopping && claimed < count) {
        const auto ordinal = claimed++;
        lock.unlock();
        auto result = prepare(ordinal);
        const RecordCharge cost = charge(result);
        const auto bytes = cost.admission_bytes;
        lock.lock();
        if (metrics) {
          prepared_source_capacity += cost.source_capacity;
          metrics->peak_prepared_source_capacity =
              std::max(metrics->peak_prepared_source_capacity, prepared_source_capacity);
        }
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
        slot.charge = cost;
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
      const auto cost = slot.charge;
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
      queued_bytes -= cost.admission_bytes;
      if (metrics) prepared_source_capacity -= cost.source_capacity;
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

}  // namespace abcd::tools
#endif  // ABCD_TOOLS_RECORD_PIPELINE_H_
