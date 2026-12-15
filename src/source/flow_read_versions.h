// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_READ_VERSIONS_H_
#define ABCD_SOURCE_FLOW_READ_VERSIONS_H_

#include "flow_dominance.h"
#include "recovery_scratch.h"

namespace abcd::source {
// Dominance in the graph of incoming binding values. A value-changing write or a
// lifetime reset starts a new path at the root, even inside a cycle. A read
// dominating another read here sees the same dynamic binding version on
// every path. Ordinary execution dominance alone cannot prove that property.
class FlowReadVersions {
 public:
  FlowReadVersions(const RecoveryFlow& flow, const FlowLiveness& live,
      std::span<const std::uint8_t> bindings) {
    using namespace analysis;
    using Error = TreeStructureError;
    std::size_t count = 0;
    for (const auto fact : live.live_in) {
      count += bindings[fact.binding.value] && live.reachable[fact.point.value];
    }
    RequireTree(count < UINT32_MAX - 1, Error::kResourceLimit);
    facts_.resize(count);
    std::size_t used = 0;
    for (const auto fact : live.live_in) {
      if (bindings[fact.binding.value] && live.reachable[fact.point.value]) facts_[used++] = fact;
    }
    auto& memory = *std::pmr::new_delete_resource();
    std::pmr::vector<std::pair<BlockId, BlockId>> edges(&memory);
    for (std::uint32_t i = 0; i < facts_.size(); ++i) {
      const auto [point, binding] = facts_[i];
      const BlockId destination{i + 1};
      bool root = point == flow.entry;
      for (auto edge = flow.events[point.value].incoming; edge; edge = flow.edges[*edge].incoming) {
        const auto& arc = flow.edges[*edge];
        if (!live.reachable[arc.from.value]) continue;
        const auto write = flow.events[arc.from.value].definition;
        const auto* definition = write ? &flow.definitions[write->value] : nullptr;
        // A direct assignment of the current private value preserves the
        // version at commit. A captured iteration input may be older.
        const bool writes = definition && definition->binding == binding;
        const bool unchanged = writes && definition->kind == FlowDefinitionKind::kAssignment &&
            definition->copy == binding && !definition->input &&
            !flow.bindings[binding.value].MayBeChangedByUserCode();
        if (flow.TransferBinding(binding, arc) != FlowUnitTransfer::kPreserved ||
            (writes && !unchanged)) {
          root = true;
          continue;
        }
        if (const auto from = Find({arc.from, binding})) edges.push_back({*from, destination});
        else root = true;
      }
      if (root) edges.push_back({BlockId{}, destination});
    }
    RequireTree(edges.size() < UINT32_MAX, Error::kResourceLimit);
    std::sort(edges.begin(), edges.end(), [&](const auto& a, const auto& b) { return a < b; });
    std::pmr::vector<std::uint32_t> offsets(count + 2, 0, &memory);
    std::uint32_t at = 0;
    for (std::uint32_t i = 0; i <= count; ++i) {
      offsets[i] = at;
      while (at < edges.size() && edges[at].first.value == i) {
        ++at;
      }
    }
    offsets.back() = at;

    auto built = BuildGroupedArcDominators(offsets, edges, BlockId{});
    if (const auto* error = std::get_if<DominatorError>(&built))
      throw *error == DominatorError::kResourceLimit ? Error::kResourceLimit :
          *error == DominatorError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    versions_ = std::get<DominatorTree>(std::move(built));
  }

  bool Preserved(LiveBinding earlier, LiveBinding later) const {
    const auto start = Find(earlier), end = Find(later);
    return start && end && versions_.Dominates(*start, *end);
  }
 private:
  std::optional<analysis::BlockId> Find(LiveBinding fact) const {
    const auto at = std::lower_bound(facts_.begin(), facts_.end(), fact,
        [&](const auto& a, const auto& b) { return a < b; });
    if (at == facts_.end() || *at != fact) return {};
    return analysis::BlockId{static_cast<std::uint32_t>(at - facts_.begin() + 1)};
  }
  std::vector<LiveBinding> facts_;
  analysis::DominatorTree versions_;
};
}  // namespace abcd::source
#endif
