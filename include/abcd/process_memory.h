// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_PROCESS_MEMORY_H_
#define ABCD_PROCESS_MEMORY_H_

#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

#include <cstdint>
#include <optional>

namespace abcd {
#if defined(ABCD_NO_RESOURCE_DIAGNOSTICS)
inline std::optional<std::uint64_t> PeakResidentBytes() { return {}; }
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
#endif
}  // namespace abcd
#endif
