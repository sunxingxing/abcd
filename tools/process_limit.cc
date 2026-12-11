// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "process_limit.h"

#include <algorithm>
#include <atomic>
#include <new>

namespace abcd::tools {
ProcessLimit EstablishProcessLimit() {
#if defined(__APPLE__) || defined(_WIN32)
  return {LimitKind::kNone, std::nullopt, false};
#else
  ProcessLimit result{LimitKind::kAddressSpace, std::nullopt, false};
  rlimit limit{};
  if (getrlimit(RLIMIT_AS, &limit) != 0) return result;
  limit.rlim_cur = std::min<rlim_t>(limit.rlim_cur, kProcessMemoryBytes);
  if (setrlimit(RLIMIT_AS, &limit) != 0) return result;
  result.bytes = static_cast<std::uint64_t>(limit.rlim_cur);
  result.established = true;
  return result;
#endif
}

bool ProcessLimitAcceptable(const ProcessLimit& limit) {
  return limit.kind == LimitKind::kNone || limit.established;
}

namespace {
std::atomic<bool> allocation_failed{false};
void OnAllocationFailure() {
  allocation_failed.store(true, std::memory_order_relaxed);
  throw std::bad_alloc();
}
nlohmann::json DescribeLimit(const ProcessLimit& limit) {
  return {{"kind", limit.kind == LimitKind::kAddressSpace ? "address_space" : "none"},
          {"bytes", limit.bytes ? nlohmann::json(*limit.bytes) : nlohmann::json(nullptr)},
          {"established", limit.established}};
}
}  // namespace

void InstallAllocationFailureMonitor() { std::set_new_handler(OnAllocationFailure); }
bool AllocationFailureObserved() {
  return allocation_failed.load(std::memory_order_relaxed);
}

void ReportLimitFailure(std::ostream& output, const ProcessLimit& limit) {
  output << nlohmann::json{{"error", "process_limit"},
                           {"process_limit", DescribeLimit(limit)}}
         << '\n';
}

void ReportProcessMemory(nlohmann::json& report, const ProcessLimit& limit) {
  report["process_limit"] = DescribeLimit(limit);
  report["address_space_limit_bytes"] =
      limit.established ? nlohmann::json(*limit.bytes) : nlohmann::json(nullptr);
  const auto peak = PeakResidentBytes();
  report["peak_rss_bytes"] = peak ? nlohmann::json(*peak) : nlohmann::json(nullptr);
}
}  // namespace abcd::tools
