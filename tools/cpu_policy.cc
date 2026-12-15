// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cpu_policy.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread/qos.h>
#include <sys/sysctl.h>
#elif defined(__linux__)
#include <fstream>
#include <pthread.h>
#include <sched.h>
#endif

namespace abcd::tools {

std::string_view PolicyName(CpuPolicy policy) {
  switch (policy) {
    case CpuPolicy::kAuto: return "auto";
    case CpuPolicy::kPerformance: return "performance";
    case CpuPolicy::kEfficiency: return "efficiency";
    case CpuPolicy::kBalanced: return "balanced";
  }
  return {};
}

std::optional<CpuPolicy> ParseCpuPolicy(std::string_view name) {
  for (auto policy : {CpuPolicy::kAuto, CpuPolicy::kPerformance, CpuPolicy::kEfficiency,
                      CpuPolicy::kBalanced})
    if (PolicyName(policy) == name) return policy;
  return std::nullopt;
}

unsigned CpuPlan::Automatic(unsigned fallback) const {
  // One coordinator and one source writer share the efficiency class.
  constexpr unsigned kServiceThreads = 2;
  const auto available = [](unsigned n) { return n > kServiceThreads ? n - kServiceThreads : 1u; };
  if (!Hybrid()) return available(allowed_threads ? allowed_threads : fallback);
  switch (policy) {
    case CpuPolicy::kAuto:
    case CpuPolicy::kBalanced: return std::max(performance, available(performance + efficiency));
    case CpuPolicy::kPerformance: return performance;
    case CpuPolicy::kEfficiency: return available(efficiency);
  }
  return fallback;
}

WorkerClass CpuPlan::Role(unsigned index) const {
  if (!Hybrid()) return WorkerClass::kSystem;
  switch (policy) {
    case CpuPolicy::kPerformance: return WorkerClass::kPerformance;
    case CpuPolicy::kEfficiency: return WorkerClass::kEfficiency;
    case CpuPolicy::kAuto:
    case CpuPolicy::kBalanced:
      return index % (performance + efficiency) < performance
          ? WorkerClass::kPerformance : WorkerClass::kEfficiency;
  }
  return WorkerClass::kSystem;
}

#if defined(__linux__)
// Linux hybrid x86 PMUs expose CPU lists. Never infer core type from CPU number or clock.
static bool ReadCpuList(const char* file, cpu_set_t& cpus) {
  std::ifstream input(file);
  CPU_ZERO(&cpus);
  unsigned first;
  while (input >> first) {
    unsigned last = first;
    if (input.peek() == '-') {
      input.get();
      if (!(input >> last) || last < first) return false;
    }
    for (unsigned i = first; i <= last && i < CPU_SETSIZE; ++i) CPU_SET(i, &cpus);
    if (input.peek() != ',') return true;
    input.get();
  }
  return false;
}
#endif

CpuPlan DetectCpuPlan(CpuPolicy policy) {
  CpuPlan plan;
  plan.policy = policy;
#if defined(__APPLE__)
  const auto read = [](const std::string& key) {
    unsigned value = 0;
    size_t size = sizeof(value);
    return sysctlbyname(key.c_str(), &value, &size, nullptr, 0) == 0 ? value : 0u;
  };
  // Darwin orders performance levels from fastest to slowest.
  const auto levels = read("hw.nperflevels");
  if (levels >= 2) {
    for (unsigned i = 0; i < levels; ++i) {
      const auto cores = read("hw.perflevel" + std::to_string(i) + ".physicalcpu");
      if (!cores) return CpuPlan{policy};
      (i == 0 ? plan.performance : plan.efficiency) += cores;
    }
  }
#elif defined(_WIN32) || defined(__linux__)
  // Count SMT siblings once for concurrency, keep all allowed IDs for placement.
  struct Group {
    std::set<std::string> cores;
    std::vector<CpuId> ids;
  };
  std::map<unsigned, Group> groups;
#if defined(_WIN32)
  DWORD bytes = 0;
  const auto process = GetCurrentProcess();
  GetSystemCpuSetInformation(nullptr, 0, &bytes, process, 0);
  std::vector<unsigned char> buffer(bytes);
  if (!bytes || !GetSystemCpuSetInformation(
      reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buffer.data()), bytes, &bytes, process, 0)) return plan;
  DWORD_PTR allowed = 0, system = 0;
  const bool masked = GetActiveProcessorGroupCount() == 1 && GetProcessAffinityMask(process, &allowed, &system);
  for (DWORD offset = 0; offset < bytes;) {
    const auto& info = *reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buffer.data() + offset);
    if (!info.Size || info.Size > bytes - offset) return plan;
    offset += info.Size;
    if (info.Type != CpuSetInformation) continue;
    const auto& cpu = info.CpuSet;
    if (cpu.Allocated && !cpu.AllocatedToTargetProcess) continue;
    if (masked && (cpu.LogicalProcessorIndex >= sizeof(allowed) * 8 ||
                   !(allowed & (DWORD_PTR{1} << cpu.LogicalProcessorIndex)))) continue;
    ++plan.allowed_threads;
    auto& group = groups[cpu.EfficiencyClass];
    group.cores.insert(std::to_string(cpu.Group) + "/" + std::to_string(cpu.CoreIndex));
    group.ids.push_back(cpu.Id);
  }
#else
  cpu_set_t allowed, fast, slow;
  if (sched_getaffinity(0, sizeof(allowed), &allowed)) return plan;
  plan.allowed_threads = static_cast<unsigned>(CPU_COUNT(&allowed));
  const bool hybrid = ReadCpuList("/sys/bus/event_source/devices/cpu_core/cpus", fast) &&
                      ReadCpuList("/sys/bus/event_source/devices/cpu_atom/cpus", slow);
  for (unsigned i = 0; i < CPU_SETSIZE; ++i) {
    if (!CPU_ISSET(i, &allowed)) continue;
    const auto base = "/sys/devices/system/cpu/cpu" + std::to_string(i);
    unsigned capacity;
    if (hybrid) {
      if (CPU_ISSET(i, &fast) == CPU_ISSET(i, &slow)) return plan;
      capacity = CPU_ISSET(i, &fast) ? 1u : 0u;
    } else if (!(std::ifstream(base + "/cpu_capacity") >> capacity)) return plan;
    std::string siblings;
    if (!(std::ifstream(base + "/topology/thread_siblings_list") >> siblings)) return plan;
    groups[capacity].cores.insert(siblings);
    groups[capacity].ids.push_back(i);
  }
#endif
  if (groups.size() >= 2) {
    for (const auto& [capacity, group] : groups) {
      const bool fastest = capacity == groups.rbegin()->first;
      (fastest ? plan.performance : plan.efficiency) += static_cast<unsigned>(group.cores.size());
#if defined(_WIN32)
      auto& ids = fastest ? plan.performance_ids : plan.efficiency_ids;
      ids.insert(ids.end(), group.ids.begin(), group.ids.end());
#else
      auto& mask = fastest ? plan.performance_mask : plan.efficiency_mask;
      for (auto id : group.ids) CPU_SET(id, &mask);
#endif
    }
  }
#endif
  return plan;
}

std::string_view CpuMechanism() {
#if defined(__APPLE__)
  return "qos";
#elif defined(_WIN32)
  return "cpu_sets";
#elif defined(__linux__)
  return "affinity";
#else
  return "system";
#endif
}

bool CpuPlan::Apply(WorkerClass role) const {
  if (role == WorkerClass::kSystem) return false;
#if defined(__APPLE__)
  const auto qos = role == WorkerClass::kPerformance ? QOS_CLASS_USER_INITIATED : QOS_CLASS_BACKGROUND;
  return pthread_set_qos_class_self_np(qos, 0) == 0;
#elif defined(_WIN32)
  const auto& ids = role == WorkerClass::kPerformance ? performance_ids : efficiency_ids;
  return !ids.empty() &&
      SetThreadSelectedCpuSets(GetCurrentThread(), ids.data(), static_cast<ULONG>(ids.size())) != 0;
#elif defined(__linux__)
  const auto& mask = role == WorkerClass::kPerformance ? performance_mask : efficiency_mask;
  return pthread_setaffinity_np(pthread_self(), sizeof(mask), &mask) == 0;
#else
  return false;
#endif
}

}  // namespace abcd::tools
