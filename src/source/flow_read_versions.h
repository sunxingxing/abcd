#ifndef ABCD_SOURCE_FLOW_READ_VERSIONS_H_
#define ABCD_SOURCE_FLOW_READ_VERSIONS_H_

#include "flow_dominance.h"
#include "recovery_scratch.h"

namespace abcd::source {
// Dominance in the graph of incoming binding values. A source write or a
// lifetime reset starts a new path at the root, even inside a cycle. A read
// dominating another read here sees the same dynamic binding version on
// every path. Ordinary execution dominance alone cannot prove that property.
class FlowReadVersions {
 public:
  FlowReadVersions(const RecoveryFlow& flow, const FlowLiveness& live,
      std::span<const std::uint8_t> bindings, TreeCheckBudget& budget) {
    using namespace analysis;
    using Error = TreeStructureError;
    std::size_t count = 0;
    for (const auto fact : live.live_in) {
      budget.Step(); count += bindings[fact.binding.value] && live.reachable[fact.point.value];
    }
    RequireTree(count < UINT32_MAX - 1, Error::kResourceLimit);
    budget.Array(facts_, count);
    std::size_t used = 0;
    for (const auto fact : live.live_in) {
      budget.Step(); if (bindings[fact.binding.value] && live.reachable[fact.point.value]) facts_[used++] = fact;
    }
    RecoveryScratch memory(budget);
    std::pmr::vector<std::pair<BlockId, BlockId>> edges(&memory);
    for (std::uint32_t i = 0; i < facts_.size(); ++i) {
      budget.Step(); const auto [point, binding] = facts_[i];
      const BlockId destination{i + 1};
      bool root = point == flow.entry;
      for (auto edge = flow.events[point.value].incoming; edge; edge = flow.edges[*edge].incoming) {
        budget.Step(); const auto& arc = flow.edges[*edge];
        if (!live.reachable[arc.from.value]) continue;
        const auto write = flow.events[arc.from.value].definition;
        if (flow.TransferBinding(binding, arc) != FlowUnitTransfer::kPreserved ||
            (write && flow.definitions[write->value].binding == binding)) {
          root = true;
          continue;
        }
        if (const auto from = Find({arc.from, binding}, budget)) edges.push_back({*from, destination});
        else root = true;
      }
      if (root) edges.push_back({BlockId{}, destination});
    }
    RequireTree(edges.size() < UINT32_MAX, Error::kResourceLimit);
    std::sort(edges.begin(), edges.end(), [&](const auto& a, const auto& b) { budget.Step(); return a < b; });
    std::pmr::vector<std::uint32_t> offsets(count + 2, 0, &memory);
    std::pmr::vector<BlockId> successors(&memory);
    successors.reserve(edges.size());
    std::uint32_t at = 0;
    for (std::uint32_t i = 0; i <= count; ++i) {
      budget.Step(); offsets[i] = at;
      while (at < edges.size() && edges[at].first.value == i) {
        budget.Step(); successors.push_back(edges[at++].second);
      }
    }
    offsets.back() = at;
    const auto left = budget.Remaining();
    auto built = BuildDominators({offsets, successors}, BlockId{}, {left.bytes, left.work});
    if (const auto* error = std::get_if<DominatorError>(&built))
      throw *error == DominatorError::kResourceLimit ? Error::kResourceLimit :
          *error == DominatorError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    versions_ = std::get<DominatorTree>(std::move(built));
    budget.Admit(versions_.work.allocated_bytes, 1);
    budget.Step(versions_.work.steps);
  }

  bool Preserved(LiveBinding earlier, LiveBinding later, TreeCheckBudget& budget) const {
    const auto start = Find(earlier, budget), end = Find(later, budget);
    return start && end && versions_.Dominates(*start, *end);
  }
 private:
  std::optional<analysis::BlockId> Find(LiveBinding fact, TreeCheckBudget& budget) const {
    const auto at = std::lower_bound(facts_.begin(), facts_.end(), fact,
        [&](const auto& a, const auto& b) { budget.Step(); return a < b; });
    if (at == facts_.end() || *at != fact) return {};
    return analysis::BlockId{static_cast<std::uint32_t>(at - facts_.begin() + 1)};
  }
  std::vector<LiveBinding> facts_;
  analysis::DominatorTree versions_;
};
}  // namespace abcd::source
#endif
