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
#include <cstdio>
#include <optional>

namespace abcd {
#if defined(ABCD_NO_RESOURCE_DIAGNOSTICS)
inline std::optional<std::uint64_t> PeakResidentBytes() { return {}; }
inline bool CheckProcessMemory(std::optional<std::uint64_t> = {}) noexcept { return false; }
#else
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

inline bool CheckProcessMemory(std::optional<std::uint64_t> peak = PeakResidentBytes()) noexcept {
  static std::atomic_flag unavailable{};
  static std::atomic_flag exceeded{};
  if (!peak) {
    if (!unavailable.test_and_set(std::memory_order_relaxed))
      std::fputs("{\"warning\":\"rss_unavailable\"}\n", stderr);
    return false;
  }
  if (*peak <= kProcessMemoryBytes) return false;
  if (!exceeded.test_and_set(std::memory_order_relaxed))
    std::fprintf(stderr, "{\"warning\":\"memory_baseline_exceeded\",\"peak_rss_bytes\":%llu,\"baseline_bytes\":%zu}\n",
                 static_cast<unsigned long long>(*peak), kProcessMemoryBytes);
  return true;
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
#endif
}  // namespace abcd
#endif
