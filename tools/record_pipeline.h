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

struct RecordCharge {
  std::size_t admission_bytes;
  std::size_t source_capacity;
};

struct RecordPipelineMetrics {
  std::uint64_t worker_dispatch_wait_ns = 0;
  std::uint64_t worker_window_wait_ns = 0;
  std::uint64_t worker_output_wait_ns = 0;
  std::uint64_t writer_input_wait_ns = 0;
  std::uint64_t writer_work_ns = 0;
  std::uint64_t staggered_prepare_wall_ns = 0;
  unsigned peak_staggered_workers = 0;
  unsigned peak_staggered_handoffs = 0;
  std::size_t peak_output_bytes = 0;
  std::uint64_t peak_prepared_source_capacity = 0;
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

// Each worker holds at most one completed record while waiting for admission. Additional read-ahead is
// bounded by both slots and payload bytes. The next record can always transfer directly to the writer.
// Only this one record may bypass it, so reorder cannot deadlock.
template<class Prepare, class Charge, class Write>
int ExportRecords(std::size_t count, unsigned requested, Prepare prepare, Charge charge, Write write,
                  RecordPipelineMetrics* metrics = nullptr,
                  RecordWriteOrder order = RecordWriteOrder::kInput,
                  std::span<const std::size_t> staggered = {},
                  bool (*can_overlap_staggered)() = nullptr) {
  if (!count) return 0;
  if (!requested || requested > kMaxRecordWorkers) throw std::invalid_argument("record workers");
  if ((!staggered.empty() && order != RecordWriteOrder::kCompletion) ||
      !ValidRecordOrdinals(staggered, count)) throw std::invalid_argument("staggered record schedule");
  const auto workers = static_cast<unsigned>(std::min<std::size_t>(count, requested));
  using Result = std::invoke_result_t<Prepare&, std::size_t>;
  struct Slot {
    std::optional<Result> result;
    std::size_t ordinal = 0;
    RecordCharge charge{};
    bool holds_staggered_turn = false;
  };
  // Four positions per worker absorb bursts of prepared records.
  // Capacity is fixed before launching threads. Payload admission is separate.
  constexpr std::size_t kReadAheadPerWorker = 4;
  std::vector<Slot> slots(std::min(count, kReadAheadPerWorker * workers));
  std::mutex mutex;
  std::condition_variable changed;
  std::size_t claimed = 0, completed = 0, written = 0, queued_bytes = 0;
  std::uint64_t prepared_source_capacity = 0;
  std::size_t next_ordinary = 0;
  auto skipped = staggered.begin(), next_staggered = staggered.begin();
  const auto skip_staggered = [&] {
    while (skipped != staggered.end() && next_ordinary == *skipped) {
      ++next_ordinary;
      ++skipped;
    }
  };
  skip_staggered();
  unsigned preparing_staggered = 0;
  unsigned staggered_handoffs = 0;
  const auto can_prepare_staggered = [&] {
    const auto occupied = preparing_staggered + staggered_handoffs;
    if (occupied == 0) return true;
    // Use the extra slot once no ordinary work remains to be dispatched.
    // An ordinary job can overlap either large preparation.
    if (occupied != 1 || next_ordinary != count || !can_overlap_staggered) return false;
    if (can_overlap_staggered()) return true;
    // The high-water RSS gate only closes during an export.
    can_overlap_staggered = nullptr;
    return false;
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
  unsigned next_worker = 0;
  RecordThreads pool([&] {
    try {
      std::unique_lock lock(mutex);
      const unsigned worker = next_worker++;
      for (;;) {
        bool large = false;
        wait(lock, [&] {
          if (stopping || claimed == count) return true;
          // Keep consecutive large records on the same worker, even when
          // the writer holds its turn. This lets the allocator reuse the
          // same thread's storage instead of growing a new arena per handoff.
          if (next_staggered == staggered.end()) return next_ordinary < count;
          if (workers == 1) {
            large = *next_staggered < next_ordinary && can_prepare_staggered();
            return next_ordinary < count || large;
          }
          if (worker == 0) {
            large = can_prepare_staggered();
            return large;
          }
          if (next_ordinary < count) return true;
          // Allow just one helper once the ordinary cursor is exhausted.
          if (worker == 1 && preparing_staggered + staggered_handoffs == 1)
            large = can_prepare_staggered();
          return large;
        }, &RecordPipelineMetrics::worker_dispatch_wait_ns);
        if (stopping || claimed == count) return;
        // Reserve the large-record turn at claim time. Other workers can
        // still take ordinary jobs while both large-record turns are occupied.
        const auto ordinal = large ? *next_staggered++ : next_ordinary++;
        if (large) {
          ++preparing_staggered;
          if (metrics) metrics->peak_staggered_workers =
              std::max(metrics->peak_staggered_workers, preparing_staggered);
        } else {
          skip_staggered();
        }
        ++claimed;
        lock.unlock();
        const auto start = metrics && large ? Clock::now() : Clock::time_point{};
        auto result = prepare(ordinal);
        const auto prepare_ns = metrics && large ? elapsed(start) : 0;
        const RecordCharge cost = charge(result);
        const auto bytes = cost.admission_bytes;
        lock.lock();
        if (metrics) {
          prepared_source_capacity += cost.source_capacity;
          metrics->peak_prepared_source_capacity =
              std::max(metrics->peak_prepared_source_capacity, prepared_source_capacity);
        }
        const bool hold_turn = large && bytes > kQueuedSourceBytes;
        if (large) {
          if (metrics) metrics->staggered_prepare_wall_ns += prepare_ns;
          --preparing_staggered;
          if (hold_turn) {
            ++staggered_handoffs;
            if (metrics) metrics->peak_staggered_handoffs =
                std::max(metrics->peak_staggered_handoffs, staggered_handoffs);
          } else {
            changed.notify_all();
          }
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
        slot.charge = cost;
        slot.holds_staggered_turn = hold_turn;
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
      const bool release_turn = slot.holds_staggered_turn;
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
      if (release_turn) --staggered_handoffs;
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
