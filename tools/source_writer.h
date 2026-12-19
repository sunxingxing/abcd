// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TOOLS_SOURCE_WRITER_H_
#define ABCD_TOOLS_SOURCE_WRITER_H_

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "abcd/source/source_text.h"
#include "record_pipeline.h"

namespace abcd::tools {
// Only collision-checked source paths enter this queue. The coordinator
// retains all diagnostics, counters and manifest order. Capacity includes
// active writes, so a slow filesystem cannot retain unbounded source text.
class SourceWriter {
 public:
  explicit SourceWriter(bool enabled = true, bool measure = false) : measure_(measure) {
    if (enabled) thread_ = std::thread([this] { Run(); });
  }
  std::int64_t SubmitWaitNs() const { return submit_wait_ns_; }
  std::size_t BlockedSubmissions() const { return blocked_; }
  ~SourceWriter() { Finish(); }

  static bool Write(const std::filesystem::path& path, const source::SourceText& text,
                    std::string_view suffix, std::string_view prefix = {}) {
    // Successful opens need no directory lookup, even for interleaved paths.
    std::ofstream file(path, std::ios::binary);
    if (!file) {
      std::error_code error;
      std::filesystem::create_directories(path.parent_path(), error);
      if (error) return false;
      file.open(path, std::ios::binary);
      if (!file) return false;
    }
    if (!prefix.empty()) file << prefix;
    file << text;
    if (!suffix.empty()) file << suffix;
    file.close();
    return !!file;
  }

  std::optional<std::uint32_t> Submit(std::uint32_t entity, std::filesystem::path path,
                                       source::SourceText text, std::string_view suffix, std::string prefix = {}) {
    if (closing_) return entity;
    if (!thread_.joinable()) return entity;
    // Tiny files can arrive in bursts. Let them share the same byte queue
    // as larger sources. Count the job and path even for empty sources.
    const auto bytes = sizeof(Job) + path.native().capacity() * sizeof(std::filesystem::path::value_type) +
                       text.AllocatedBytes() + (prefix.empty() ? 0 : prefix.capacity() + 1);
    std::unique_lock lock(mutex_);
    const auto ready = [&] { return CanSubmit(bytes); };
    if (!ready()) {
      using Clock = std::chrono::steady_clock;
      const auto start = measure_ ? Clock::now() : Clock::time_point{};
      waiting_bytes_ = bytes;
      space_.wait(lock, ready);
      waiting_bytes_.reset();
      if (measure_) {
        ++blocked_;
        submit_wait_ns_ += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
      }
    }
    if (failure_) return failure_;
    const bool wake = !pending_;
    queue_.push_back({entity, std::move(path), std::move(text), suffix, bytes, std::move(prefix)});
    retained_ += bytes;
    ++pending_;
    lock.unlock();
    if (wake) work_.notify_one();
    return {};
  }

  std::optional<std::uint32_t> Finish() {
    {
      std::lock_guard lock(mutex_);
      closing_ = true;
    }
    work_.notify_one();
    if (thread_.joinable()) thread_.join();
    return failure_;
  }

 private:
  bool CanSubmit(std::size_t bytes) const {
    return failure_ || !pending_ || (bytes <= kQueuedSourceBytes &&
                                    retained_ <= kQueuedSourceBytes - bytes);
  }
  struct Job {
    std::uint32_t entity;
    std::filesystem::path path;
    source::SourceText text;
    std::string_view suffix;  // Static bundle note, or empty.
    std::size_t bytes;
    std::string prefix;
  };
  void Run() {
    auto& batch = batch_;
    std::unique_lock lock(mutex_);
    for (;;) {
      work_.wait(lock, [&] { return closing_ || !queue_.empty(); });
      if (queue_.empty()) return;
      // Keep the whole batch charged until its payloads are released.
      // The coordinator can fill the other deque while we write in FIFO order.
      batch.swap(queue_);
      lock.unlock();
      std::optional<std::uint32_t> failed;
      std::size_t released = 0;
      const auto count = batch.size();
      while (!batch.empty()) {
        const auto& job = batch.front();
        bool ok = false;
        try {
          ok = Write(job.path, job.text, job.suffix, job.prefix);
        } catch (...) {
          // Preserve the entity on filesystem and stream exceptions.
        }
        if (!ok && !failed) failed = job.entity;
        released += job.bytes;
        batch.pop_front();
      }
      lock.lock();
      if (!failure_) failure_ = failed;
      retained_ -= released;
      pending_ -= count;
      if (waiting_bytes_ && CanSubmit(*waiting_bytes_)) {
        waiting_bytes_.reset();
        space_.notify_one();
      }
    }
  }
  std::mutex mutex_;
  // One coordinator submits and finishes, one writer drains.
  std::condition_variable work_, space_;
  std::optional<std::size_t> waiting_bytes_;
  std::deque<Job> queue_, batch_;
  std::thread thread_;
  const bool measure_;
  std::int64_t submit_wait_ns_ = 0;
  std::size_t blocked_ = 0;
  std::optional<std::uint32_t> failure_;
  std::size_t pending_ = 0, retained_ = 0;
  bool closing_ = false;
};
}  // namespace abcd::tools
#endif
