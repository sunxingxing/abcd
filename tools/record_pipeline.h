// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TOOLS_RECORD_PIPELINE_H_
#define ABCD_TOOLS_RECORD_PIPELINE_H_

#if !defined(_WIN32)
#include <pthread.h>
#endif

#include "cpu_policy.h"
#include "record_schedule.h"

#include <algorithm>
#include <atomic>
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

// Keep explicit -j8 valid on smaller
// hosts for reproducible exports, including when detection returns zero.
struct RecordWorkerCounts {
  unsigned logical;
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

inline unsigned AutomaticWorkers(const CpuPlan& cpu) {
  const auto limits = RecordWorkers();
  return std::min(limits.maximum, cpu.Automatic(limits.logical));
}

inline constexpr std::size_t kQueuedSourceBytes = 8 * 1024 * 1024;

enum class RecordWriteOrder { kInput, kCompletion };

struct RecordCharge {
  std::size_t admission_bytes;
  std::size_t source_capacity;
};

// At dispatch, ready performance workers go first at every queue depth.
// Computing or waiting for output space does not count as ready.
constexpr bool CanClaim(WorkerClass role, std::size_t remaining, unsigned ready_fast) {
  return remaining && (role != WorkerClass::kEfficiency || ready_fast == 0);
}

struct RecordPipelineMetrics {
  unsigned performance_workers = 0, efficiency_workers = 0;
  std::size_t performance_claims = 0, efficiency_claims = 0;
  std::size_t priority_deferrals = 0;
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
template<class Prepare, class Charge, class Write, class Placement = CpuPlan>
int ExportRecords(std::size_t count, unsigned requested, Prepare prepare, Charge charge, Write write,
                  RecordPipelineMetrics* metrics = nullptr,
                  RecordWriteOrder order = RecordWriteOrder::kInput, const Placement& cpu = {},
                  const RecordSchedule& schedule = {}) {
  if (!count) return 0;
  if (!requested || requested > RecordWorkers().maximum) throw std::invalid_argument("record workers");
  auto pending = schedule.Ordinals();
  // Input-order slots must claim sequentially. Otherwise all workers could
  // block on future slots while the next required ordinal is still pending.
  if (!pending.empty() && (pending.size() != count || order != RecordWriteOrder::kCompletion))
    throw std::invalid_argument("record schedule requires completion order and matching selection");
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
  // Register initial contenders before launch. A slow worker can finish
  // its placement call first, even though the fast role was assigned first.
  unsigned initial_fast = 0, deferred = 0;
  for (unsigned i = 0; i < workers; ++i)
    initial_fast += cpu.Role(i) == WorkerClass::kPerformance;
  std::atomic<unsigned> next_worker{0}, ready_fast{initial_fast};
  RecordThreads pool([&] {
    try {
      auto role = cpu.Role(next_worker.fetch_add(1, std::memory_order_relaxed));
      const bool initially_fast = role == WorkerClass::kPerformance;
      // Queue roles are independent of OS placement in automatic mode.
      if (cpu.RequestsPlacement() && !cpu.Apply(role)) role = WorkerClass::kSystem;
      const bool fast = role == WorkerClass::kPerformance;
      const bool slow = role == WorkerClass::kEfficiency;
      std::unique_lock lock(mutex);
      const auto withdraw = [&] {
        // Notify under the queue lock. On release the fast worker will
        // have claimed, blocked on publication, or fallen back to system.
        if (--ready_fast == 0 && deferred) changed.notify_all();
      };
      if (initially_fast) withdraw();
      if (metrics) {
        metrics->performance_workers += fast;
        metrics->efficiency_workers += slow;
      }
      // Both classes drain the same span. The lock protects the endpoints
      // and the claim count, never the recovery itself.
      while (!stopping && claimed < count) {
        if (slow && !CanClaim(role, count - claimed, ready_fast.load())) {
          ++deferred;
          if (metrics) ++metrics->priority_deferrals;
          changed.wait(lock, [&] {
            return stopping || claimed == count || CanClaim(role, count - claimed, ready_fast.load());
          });
          --deferred;
          if (stopping || claimed == count) break;
        }
        auto ordinal = claimed++;
        if (!pending.empty()) {
          ordinal = slow ? pending.front() : pending.back();
          pending = slow ? pending.subspan(1) : pending.first(pending.size() - 1);
        }
        if (metrics) {
          metrics->performance_claims += fast;
          metrics->efficiency_claims += slow;
        }
        lock.unlock();
        auto result = prepare(ordinal);
        const RecordCharge cost = charge(result);
        const auto bytes = cost.admission_bytes;
        const bool announce = fast && initial_fast < workers;
        if (announce) ++ready_fast;
        lock.lock();
        if (announce) withdraw();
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

// With concurrent producers a worker can exhaust address space that becomes
// available when its peers exit. Defer only unpublished results. The second
// pass has one worker and publishes even a repeated failure exactly once.
template<class Prepare, class Charge, class Write, class Retry>
int ExportWithSerialRetry(std::size_t count, unsigned workers, Prepare prepare, Charge charge,
                          Write write, Retry retry, RecordPipelineMetrics* metrics,
                          RecordWriteOrder order, const CpuPlan& cpu, const RecordSchedule& schedule) {
  std::vector<std::size_t> pending;
  const auto publish = [&](std::size_t ordinal, auto& result) {
    if (workers > 1 && order == RecordWriteOrder::kCompletion && retry(result)) {
      pending.push_back(ordinal);
      return 0;
    }
    return write(ordinal, result);
  };
  const int status = ExportRecords(count, workers, prepare, charge, publish, metrics, order, cpu, schedule);
  if (status || pending.empty()) return status;
  return ExportRecords(pending.size(), 1,
      [&](std::size_t i) { return prepare(pending[i]); }, charge,
      [&](std::size_t i, auto& result) { return write(pending[i], result); });
}

}  // namespace abcd::tools
#endif  // ABCD_TOOLS_RECORD_PIPELINE_H_
