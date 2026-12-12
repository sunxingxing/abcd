// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "process_limit.h"

#include <atomic>
#include <cstdio>
#include <new>

namespace abcd::tools {
#if defined(ABCD_NO_RESOURCE_DIAGNOSTICS)
ProcessLimit EstablishProcessLimit() { return {}; }
bool ProcessLimitAcceptable(const ProcessLimit&) { return true; }
void InstallAllocationFailureMonitor() {}
bool AllocationFailureObserved() { return false; }
void ReportLimitFailure(std::ostream&, const ProcessLimit&) {}
void ReportProcessMemory(nlohmann::json&, const ProcessLimit&) {}
#else
ProcessLimit EstablishProcessLimit() {
#if defined(__APPLE__) || defined(_WIN32)
  return {LimitKind::kNone, std::nullopt, false};
#else
  rlimit limit{};
  if (getrlimit(RLIMIT_AS, &limit) != 0 || limit.rlim_cur == RLIM_INFINITY) return {};
  return {LimitKind::kAddressSpace, static_cast<std::uint64_t>(limit.rlim_cur), true};
#endif
}

bool ProcessLimitAcceptable(const ProcessLimit& limit) {
  return limit.kind == LimitKind::kNone || limit.established;
}

namespace {
std::atomic<bool> allocation_failed{false};
void OnAllocationFailure() {
  if (!allocation_failed.exchange(true, std::memory_order_relaxed))
    std::fputs("{\"warning\":\"allocation_failure_observed\"}\n", stderr);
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
  report["allocation_failure_observed"] = AllocationFailureObserved();
  report["process_limit"] = DescribeLimit(limit);
  report["address_space_limit_bytes"] =
      limit.established ? nlohmann::json(*limit.bytes) : nlohmann::json(nullptr);
  const auto peak = PeakResidentBytes();
  CheckProcessMemory(peak);
  report["memory_baseline_bytes"] = kProcessMemoryBytes;
  report["memory_baseline_exceeded"] = peak ? nlohmann::json(*peak > kProcessMemoryBytes) : nlohmann::json(nullptr);
  report["peak_rss_bytes"] = peak ? nlohmann::json(*peak) : nlohmann::json(nullptr);
}
#endif
}  // namespace abcd::tools
