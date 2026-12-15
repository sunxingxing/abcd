// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TOOLS_CPU_POLICY_H_
#define ABCD_TOOLS_CPU_POLICY_H_

#include <optional>
#include <string_view>
#include <vector>

#if defined(__linux__)
#include <sched.h>
#endif

namespace abcd::tools {

enum class CpuPolicy { kAuto, kPerformance, kEfficiency, kBalanced };
enum class WorkerClass { kSystem, kPerformance, kEfficiency };

std::string_view PolicyName(CpuPolicy policy);
std::optional<CpuPolicy> ParseCpuPolicy(std::string_view name);

#if defined(_WIN32)
using CpuId = unsigned long;  // Windows CPU Set ID (ULONG).
#else
using CpuId = unsigned;
#endif

struct CpuPlan {
  CpuPolicy policy = CpuPolicy::kAuto;
  unsigned performance = 0;
  unsigned efficiency = 0;
  unsigned allowed_threads = 0;
#if defined(_WIN32)
  std::vector<CpuId> performance_ids;
  std::vector<CpuId> efficiency_ids;
#elif defined(__linux__)
  cpu_set_t performance_mask{};
  cpu_set_t efficiency_mask{};
#endif

  bool Hybrid() const { return performance && efficiency; }
  unsigned Automatic(unsigned fallback) const;
  WorkerClass Role(unsigned index) const;
  bool Apply(WorkerClass role) const;
  bool RequestsPlacement() const { return policy != CpuPolicy::kAuto && Hybrid(); }
};

CpuPlan DetectCpuPlan(CpuPolicy policy);
std::string_view CpuMechanism();

}  // namespace abcd::tools
#endif
