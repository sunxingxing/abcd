// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_METHOD_PERFORMANCE_H_
#define ABCD_SOURCE_METHOD_PERFORMANCE_H_

#include "abcd/abc/method_body.h"

#include <chrono>
#include <ctime>
#include <optional>

namespace abcd::source {

enum class MethodPhase : std::uint8_t {
  kMethod, kRead, kPrepare, kEvaluation, kTree, kTreeValidation, kControl, kControlValidation,
  kCloseSolve, kPortSolve, kCloseReuse, kCloseEntries, kPrint,
  kSourceVariables, kRecoveryProjection, kFlowValueStates, kLiveness, kEffectOrder,
  kProjectionExpressions, kProjectionGraph, kFlowInitialization, kFlowNormalKinds,
  kFlowRefinement, kCount,
};
struct MethodAnalysisInput {
  // Arena identity is scoped to a single export; diagnostics renumber it.
  // The same immutable arena can move between the preparation and tree owners.
  const void* flow;
  const void* operations;
  std::uint64_t ir, cfg;
  std::size_t nodes, edges, values;
  std::uint32_t replay;
  bool guarded;
  std::optional<std::uint32_t> region, first_exit, second_exit;
};
struct MethodPerformanceSample {
  MethodPhase phase;
  std::optional<MethodPhase> caller;
  std::optional<MethodAnalysisInput> input;
  bool verification = false;
  std::uint64_t wall_ns = 0, exclusive_wall_ns = 0;
  std::optional<std::uint64_t> cpu_ns, exclusive_cpu_ns;
  std::optional<std::size_t> scratch_peak, retained_bytes;
  std::optional<std::uint64_t> work;
};
class MethodPerformanceScope;
class MethodPerformanceFrame;

// Diagnostics belong to one synchronous export and never authorize reuse or
// affect timeout/admission. A diagnostic session selects one method or aggregates the export.
class MethodPerformanceSession {
 public:
  using Observer = void (*)(void*, const MethodPerformanceSample&) noexcept;
  MethodPerformanceSession(std::optional<abc::EntityOffset> target, Observer observer, void* state)
      : prior_(active_), target_(target), observer_(observer), state_(state) { active_ = this; }
  ~MethodPerformanceSession() { active_ = prior_; }
  MethodPerformanceSession(const MethodPerformanceSession&) = delete;
  MethodPerformanceSession& operator=(const MethodPerformanceSession&) = delete;

 private:
  friend class MethodPerformanceFrame;
  friend class MethodPerformanceScope;
  inline static thread_local MethodPerformanceSession* active_ = nullptr;
  MethodPerformanceSession* prior_;
  std::optional<abc::EntityOffset> target_;
  Observer observer_;
  void* state_;
  bool selected_ = false;
  MethodPerformanceScope* top_ = nullptr;
};

class MethodPerformanceScope {
 public:
  explicit MethodPerformanceScope(MethodPhase phase, bool outside_method = false)
      : session_(MethodPerformanceSession::active_) {
    if (!session_ || (!session_->selected_ && (!outside_method || session_->target_))) { session_ = nullptr; return; }
    // A production export has no active session. Keep its hot-path scopes
    // from building diagnostic samples that no observer can consume.
    auto& sample = sample_.emplace();
    sample.phase = phase;
    const auto now = Now();
    parent_ = session_->top_;
    if (parent_) {
      sample.caller = parent_->sample_->phase;
      parent_->Pause(now);
    }
    if (now.cpu) {
      sample.cpu_ns = 0;
      sample.exclusive_cpu_ns = 0;
    }
    Resume(now);
    session_->top_ = this;
  }
  ~MethodPerformanceScope() {
    if (!session_) return;
    Pause(Now());
    auto& sample = *sample_;
    sample.wall_ns += sample.exclusive_wall_ns;
    if (sample.cpu_ns && sample.exclusive_cpu_ns) *sample.cpu_ns += *sample.exclusive_cpu_ns;
    else sample.cpu_ns.reset();
    session_->top_ = parent_;
    session_->observer_(session_->state_, sample);
    if (parent_) {
      auto& parent = *parent_->sample_;
      parent.wall_ns += sample.wall_ns;
      if (parent.cpu_ns && sample.cpu_ns) *parent.cpu_ns += *sample.cpu_ns;
      else parent.cpu_ns.reset();
      parent_->Resume(Now());
    }
  }
  MethodPerformanceScope(const MethodPerformanceScope&) = delete;
  MethodPerformanceScope& operator=(const MethodPerformanceScope&) = delete;
  explicit operator bool() const { return session_ != nullptr; }
  void Analysis(MethodAnalysisInput input, bool verification) {
    if (sample_) { sample_->input = input; sample_->verification = verification; }
  }
  void Measure(std::optional<std::size_t> peak, std::optional<std::size_t> retained, std::uint64_t work) {
    if (sample_) { sample_->scratch_peak = peak; sample_->retained_bytes = retained; sample_->work = work; }
  }

 private:
  friend class MethodPerformanceFrame;
  struct Time {
    std::chrono::steady_clock::time_point wall;
    std::optional<std::uint64_t> cpu;
  };
  static Time Now() noexcept {
    Time now{std::chrono::steady_clock::now(), {}};
#if defined(CLOCK_THREAD_CPUTIME_ID)
    struct timespec cpu {};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu) == 0)
      now.cpu = std::uint64_t(cpu.tv_sec) * 1'000'000'000 + std::uint64_t(cpu.tv_nsec);
#endif
    return now;
  }
  void Pause(const Time& now) noexcept {
    auto& sample = *sample_;
    sample.exclusive_wall_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(now.wall - started_.wall).count();
    if (sample.exclusive_cpu_ns && started_.cpu && now.cpu)
      *sample.exclusive_cpu_ns += *now.cpu - *started_.cpu;
    else sample.exclusive_cpu_ns.reset();
  }
  void Resume(Time now) noexcept { started_ = now; }
  MethodPerformanceSession* session_;
  MethodPerformanceScope* parent_ = nullptr;
  std::optional<MethodPerformanceSample> sample_;
  Time started_{};
};

class MethodPerformanceFrame {
 public:
  explicit MethodPerformanceFrame(abc::EntityOffset method) : session_(MethodPerformanceSession::active_) {
    if (!session_) return;
    prior_ = session_->top_;
    selected_ = session_->selected_;
    if (prior_) prior_->Pause(MethodPerformanceScope::Now());
    session_->top_ = nullptr;
    session_->selected_ = !session_->target_ || method == *session_->target_;
    if (session_->selected_) total_.emplace(MethodPhase::kMethod);
  }
  ~MethodPerformanceFrame() { Close(); }
  MethodPerformanceFrame(const MethodPerformanceFrame&) = delete;
  MethodPerformanceFrame& operator=(const MethodPerformanceFrame&) = delete;
  void Close() noexcept {
    if (!session_) return;
    total_.reset();
    session_->selected_ = selected_;
    session_->top_ = prior_;
    if (prior_) prior_->Resume(MethodPerformanceScope::Now());
    session_ = nullptr;
  }

 private:
  MethodPerformanceSession* session_;
  MethodPerformanceScope* prior_ = nullptr;
  bool selected_ = false;
  std::optional<MethodPerformanceScope> total_;
};
}  // namespace abcd::source
#endif
