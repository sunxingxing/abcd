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
                    std::string_view suffix,
                    std::filesystem::path* last_directory = nullptr, std::string_view prefix = {}) {
    const auto parent = path.parent_path();
    const auto ensure = [&] {
      std::error_code error;
      std::filesystem::create_directories(parent, error);
      if (!error && last_directory) *last_directory = parent;
      return !error;
    };
    const bool known = last_directory && *last_directory == parent;
    if (!known && !ensure()) return false;
    std::ofstream file(path, std::ios::binary);
    // An external removal can invalidate the per-writer hint.
    if (!file && known && ensure()) file.open(path, std::ios::binary);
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
    const auto bytes = text.AllocatedBytes() + (prefix.empty() ? 0 : prefix.capacity() + 1);
    std::unique_lock lock(mutex_);
    const auto ready = [&] {
      return failure_ || !pending_ || (pending_ < 32 && bytes <= kQueuedSourceBytes &&
                                      retained_ <= kQueuedSourceBytes - bytes);
    };
    if (!ready()) {
      using Clock = std::chrono::steady_clock;
      const auto start = measure_ ? Clock::now() : Clock::time_point{};
      changed_.wait(lock, ready);
      if (measure_) {
        ++blocked_;
        submit_wait_ns_ += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
      }
    }
    if (failure_) return failure_;
    queue_.push_back({entity, std::move(path), std::move(text), suffix, bytes, std::move(prefix)});
    retained_ += bytes;
    ++pending_;
    changed_.notify_all();
    return {};
  }

  std::optional<std::uint32_t> Finish() {
    {
      std::lock_guard lock(mutex_);
      closing_ = true;
    }
    changed_.notify_all();
    if (thread_.joinable()) thread_.join();
    return failure_;
  }

 private:
  struct Job {
    std::uint32_t entity;
    std::filesystem::path path;
    source::SourceText text;
    std::string_view suffix;  // Static bundle note, or empty.
    std::size_t bytes;
    std::string prefix;
  };
  void Run() {
    std::filesystem::path last_directory;
    std::unique_lock lock(mutex_);
    for (;;) {
      changed_.wait(lock, [&] { return closing_ || !queue_.empty(); });
      if (queue_.empty()) return;
      auto job = std::move(queue_.front());
      queue_.pop_front();
      lock.unlock();
      bool ok = false;
      try {
        ok = Write(job.path, job.text, job.suffix, &last_directory, job.prefix);
      } catch (...) {
        // Preserve the entity on filesystem and stream exceptions.
      }
      job.text = {};
      lock.lock();
      if (!ok && !failure_) failure_ = job.entity;
      retained_ -= job.bytes;
      --pending_;
      changed_.notify_all();
    }
  }
  std::mutex mutex_;
  std::condition_variable changed_;
  std::deque<Job> queue_;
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
