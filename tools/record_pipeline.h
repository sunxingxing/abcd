#ifndef ABCD_TOOLS_RECORD_PIPELINE_H_
#define ABCD_TOOLS_RECORD_PIPELINE_H_

#include <pthread.h>

#include <algorithm>
#include <condition_variable>
#include <cstddef>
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

// Export acceptance includes eight compute workers. The caller is the sole
// disk writer and owns the ordered manifest and atomic publication.
inline constexpr unsigned kMaxRecordWorkers = 8;
inline constexpr std::size_t kQueuedSourceBytes = 8 * 1024 * 1024;

class RecordThreads {
 public:
  explicit RecordThreads(std::function<void()> work);
  ~RecordThreads();
  RecordThreads(const RecordThreads&) = delete;
  RecordThreads& operator=(const RecordThreads&) = delete;
  void Start(unsigned count);
 private:
  static void* Run(void* state) noexcept;
  std::function<void()> work_;
  std::vector<pthread_t> threads_;
};

// Each worker holds at most one completed record while waiting for admission.
// Additional read-ahead is bounded by both slots and payload bytes. The next
// record can transfer directly to the writer even if it exceeds the queue
// budget. Only this one record may bypass it, so reorder cannot deadlock.
template<class Prepare, class Charge, class Write>
int ExportRecords(std::size_t count, unsigned requested, Prepare prepare, Charge charge, Write write) {
  if (!count) return 0;
  if (!requested || requested > kMaxRecordWorkers) throw std::invalid_argument("record workers");
  const auto workers = static_cast<unsigned>(std::min<std::size_t>(count, requested));
  using Result = std::invoke_result_t<Prepare&, std::size_t>;
  struct Slot {
    std::optional<Result> result;
    std::size_t bytes = 0;
  };
  // Four positions per worker absorb short records behind a longer predecessor.
  // Capacity is fixed before launching threads. Payload admission is separate.
  constexpr std::size_t kReadAheadPerWorker = 4;
  std::vector<Slot> slots(std::min(count, kReadAheadPerWorker * workers));
  std::mutex mutex;
  std::condition_variable changed;
  std::size_t claimed = 0, written = 0, queued_bytes = 0;
  bool stopping = false;
  std::exception_ptr failure;
  auto stop = [&] {
    {
      std::lock_guard lock(mutex);
      stopping = true;
    }
    changed.notify_all();
  };
  RecordThreads pool([&] {
    try {
      std::unique_lock lock(mutex);
      for (;;) {
        changed.wait(lock, [&] {
          return stopping || claimed == count || claimed - written < slots.size();
        });
        if (stopping || claimed == count) return;
        const auto ordinal = claimed++;
        lock.unlock();
        auto result = prepare(ordinal);
        const auto bytes = charge(result);
        lock.lock();
        changed.wait(lock, [&] {
          return stopping || ordinal == written ||
              (bytes <= kQueuedSourceBytes && queued_bytes <= kQueuedSourceBytes - bytes);
        });
        if (stopping) return;
        auto& slot = slots[ordinal % slots.size()];
        slot.result.emplace(std::move(result));
        slot.bytes = bytes;
        queued_bytes += bytes;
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
    for (std::size_t ordinal = 0; ordinal < count; ++ordinal) {
      std::unique_lock lock(mutex);
      auto& slot = slots[ordinal % slots.size()];
      changed.wait(lock, [&] { return stopping || slot.result.has_value(); });
      if (failure) std::rethrow_exception(failure);
      const auto bytes = slot.bytes;
      {
        auto result = std::move(*slot.result);
        slot.result.reset();
        lock.unlock();
        const int status = write(ordinal, result);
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

}  // namespace abcd::tools
#endif  // ABCD_TOOLS_RECORD_PIPELINE_H_
