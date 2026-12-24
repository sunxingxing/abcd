// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/control_layout.h"

#include <algorithm>

namespace abcd::native {
FramePlan PlanFrameSlots(std::span<const Point> graph, const RegisterRoles& roles,
                         std::vector<FrameAccess> accesses) {
  std::ranges::sort(accesses, {}, [](const FrameAccess& use) {
    return use.range.begin;
  });
  FramePlan plan;
  std::size_t kept = 0;
  for (std::size_t first = 0; first < accesses.size();) {
    const auto range = accesses[first].range;
    auto end = range.end;
    auto next = first;
    std::size_t loads = 0, stores = 0;
    bool valid = end <= 0;
    // Sweep the entire overlap component, including chained partial aliases.
    // Rejected views must still block other interpretations of those bytes.
    do {
      const auto& use = accesses[next++];
      end = std::max(end, use.range.end);
      const auto& op = *graph[use.site].operation;
      const auto& access = op.memory;
      if (use.range.begin != range.begin || use.range.end != range.end ||
          !op.GeneralData() || access.pair || access.exclusive ||
          access.unprivileged_request || access.order != MemoryOrder::kPlain ||
          op.dst == roles.link ||
          (op.dst >= roles.first_preserved && op.dst <= roles.last_preserved) ||
          (op.op != Op::kLoad && op.op != Op::kStore))
        valid = false;
      if (op.op == Op::kLoad)
        ++loads;
      else
        ++stores;
    } while (next < accesses.size() && accesses[next].range.begin < end);
    if (valid && loads && stores) {
      plan.slots.push_back({range.begin,
                            static_cast<unsigned>(range.end - range.begin) * 8,
                            loads, stores});
      for (auto i = first; i < next; ++i) accesses[kept++] = accesses[i];
    }
    first = next;
  }
  if (kept) {
    accesses.resize(kept);
    std::ranges::sort(accesses, {}, &FrameAccess::site);
    plan.accesses = std::move(accesses);
  }
  return plan;
}
}  // namespace abcd::native
