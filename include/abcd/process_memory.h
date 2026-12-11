// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_PROCESS_MEMORY_H_
#define ABCD_PROCESS_MEMORY_H_

#include "abcd/memory_limit.h"
#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <optional>

namespace abcd {
inline std::optional<std::uint64_t> PeakResidentBytes() {
#if defined(_WIN32)
  PROCESS_MEMORY_COUNTERS usage{};
  if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &usage, sizeof(usage))) return {};
  return static_cast<std::uint64_t>(usage.PeakWorkingSetSize);
#else
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) != 0 || usage.ru_maxrss < 0) return {};
#if defined(__APPLE__)
  return static_cast<std::uint64_t>(usage.ru_maxrss);
#else
  return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024;  // Linux reports KiB.
#endif
#endif
}

struct ProcessMemoryFailure final : std::exception {
  explicit ProcessMemoryFailure(std::optional<std::uint64_t> measured) : peak(measured) {}
  const char* what() const noexcept override { return "process RSS unavailable or over limit"; }
  std::optional<std::uint64_t> peak;
};

inline void CheckProcessMemory(std::optional<std::uint64_t> peak = PeakResidentBytes()) {
  if (!peak || *peak > kProcessMemoryBytes) throw ProcessMemoryFailure(peak);
}

// Share one sample across workers. Peak RSS includes short-lived allocations
// between polls. This cooperative check cannot prevent a transient overshoot.
inline void PollProcessMemory(std::chrono::steady_clock::time_point now) {
  using namespace std::chrono;
  using Tick = steady_clock::duration;
  static std::atomic<Tick::rep> next{};
  const auto current = now.time_since_epoch();
  auto due = next.load(std::memory_order_relaxed);
  if (current.count() < due) return;
  constexpr auto interval = duration_cast<Tick>(milliseconds{10});
  if (next.compare_exchange_strong(due, (current + interval).count(), std::memory_order_relaxed))
    CheckProcessMemory();
}
}  // namespace abcd
#endif
