// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_METHOD_TIMING_H_
#define ABCD_SOURCE_METHOD_TIMING_H_

#include "abcd/source/method_limits.h"
#include "method_performance.h"
#include "abcd/process_memory.h"

namespace abcd::source {
// Scoped to the synchronous record route. A worker can own the same session
// independently. Only the innermost actual method accrues time.
class MethodTimingSession {
 public:
  using Clock = std::chrono::steady_clock;
  using Now = Clock::time_point (*)(abc::EntityOffset) noexcept;
  explicit MethodTimingSession(SlowMethodObserver observer = nullptr,
                               Now now = ReadClock)
      : previous_(active_), observer_(observer), now_(now) {
    if (!active_) active_ = this;
  }
  ~MethodTimingSession() { active_ = previous_; }
  MethodTimingSession(const MethodTimingSession&) = delete;
  MethodTimingSession& operator=(const MethodTimingSession&) = delete;
 private:
  friend class MethodTiming;
  static Clock::time_point ReadClock(abc::EntityOffset) noexcept { return Clock::now(); }
  inline static thread_local const MethodTimingSession* active_ = nullptr;
  const MethodTimingSession* previous_;
  SlowMethodObserver observer_;
  Now now_;
};

struct MethodElapsed {
  MethodTimingSession::Clock::duration time{};
  bool warned = false;
};

class MethodTiming {
 public:
  MethodTiming(abc::EntityOffset method, MethodElapsed& elapsed)
      : session_(MethodTimingSession::active_), previous_(active_),
        method_(method), elapsed_(elapsed), performance_(method) {
    if (!session_) return;
    if (previous_) previous_->Pause(previous_->Now());
    started_ = Now();
    active_ = this;
  }
  ~MethodTiming() { Close(); }
  MethodTiming(const MethodTiming&) = delete;
  MethodTiming& operator=(const MethodTiming&) = delete;

  // Clock polling is sampled independently of work and memory admission.
  // A caller with a tight local traversal can debit a group of visits at once.
  template <unsigned Visits = 1>
  static void Poll() {
    static_assert(Visits > 0 && Visits <= kClockPollInterval);
    if (auto* method = active_) {
      if (method->checks_ > Visits) method->checks_ -= Visits;
      else method->Check(method->Now());
    }
  }
  static void Checkpoint() {
    if (active_) active_->Check(active_->Now());
  }
  void Finish() {
    if (!session_) return;
    const auto now = Now();
    Check(now);
    CloseAt(now);
  }

 private:
  using Clock = MethodTimingSession::Clock;
  static constexpr unsigned kClockPollInterval = 256;
  [[nodiscard]] Clock::time_point Now() const noexcept { return session_->now_(method_); }
  void Pause(Clock::time_point now) { elapsed_.time += now - started_; }
  void Close() {
    if (!session_) return;
    CloseAt(Now());
  }
  void CloseAt(Clock::time_point now) {
    performance_.Close();
    Pause(now);
    active_ = previous_;
    if (previous_) previous_->started_ = previous_->Now();
    session_ = nullptr;
  }
  void Check(Clock::time_point now) {
    PollProcessMemory(now);
    checks_ = kClockPollInterval;
    const auto elapsed = elapsed_.time + (now - started_);
    if (elapsed < kSlowMethodTime) return;
    const auto duration = std::chrono::ceil<std::chrono::milliseconds>(elapsed);
    if (!elapsed_.warned) {
      elapsed_.warned = true;
      if (session_->observer_) session_->observer_(method_, duration);
    }
    if (elapsed > kMethodTimeout) throw MethodTimeout{MethodLimitError::kTimeout, method_, duration};
  }

  inline static thread_local MethodTiming* active_ = nullptr;
  const MethodTimingSession* session_;
  MethodTiming* previous_;
  abc::EntityOffset method_;
  MethodElapsed& elapsed_;
  MethodPerformanceFrame performance_;
  Clock::time_point started_{};
  unsigned checks_ = kClockPollInterval;
};
}  // namespace abcd::source
#endif
