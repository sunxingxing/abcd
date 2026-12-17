// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_METHOD_TIMING_H_
#define ABCD_SOURCE_METHOD_TIMING_H_

#include "abcd/source/method_limits.h"
#include "method_performance.h"

namespace abcd::source {
#if defined(ABCD_NO_RESOURCE_DIAGNOSTICS)
class MethodTimingSession {
 public:
  using Clock = std::chrono::steady_clock;
  using Now = Clock::time_point (*)(abc::EntityOffset) noexcept;
  explicit MethodTimingSession(SlowMethodObserver = nullptr, Now = nullptr) {}
};

struct MethodElapsed {};

class MethodTiming {
 public:
  MethodTiming(abc::EntityOffset method, MethodElapsed&) : performance_(method) {}
  void Finish() { performance_.Close(); }

 private:
  MethodPerformanceFrame performance_;
};
#else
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
  bool over_baseline = false;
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

  void Finish() {
    if (!session_) return;
    const auto now = Now();
    Check(now);
    CloseAt(now);
  }

 private:
  using Clock = MethodTimingSession::Clock;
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
    const auto elapsed = elapsed_.time + (now - started_);
    if (elapsed < kSlowMethodTime) return;
    const auto duration = std::chrono::ceil<std::chrono::milliseconds>(elapsed);
    const bool over_baseline = elapsed > kMethodTimeBaseline;
    if (!elapsed_.warned || (over_baseline && !elapsed_.over_baseline)) {
      elapsed_.warned = true;
      elapsed_.over_baseline = over_baseline;
      if (session_->observer_) session_->observer_(method_, duration);
    }
  }

  inline static thread_local MethodTiming* active_ = nullptr;
  const MethodTimingSession* session_;
  MethodTiming* previous_;
  abc::EntityOffset method_;
  MethodElapsed& elapsed_;
  MethodPerformanceFrame performance_;
  Clock::time_point started_{};
};
#endif
}  // namespace abcd::source
#endif
