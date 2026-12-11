// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "close_frame_receivers.h"
#include "abcd/analysis/dominators.h"
#include "../analysis/value_edits.h"
#include "../analysis/dominator_builder.h"
#include "recovery_scratch.h"

namespace abcd::source {
using namespace analysis;
namespace {
// A unanimous SSA phi can still carry an older dynamic instance of its input.
// Check each reachable copy and phi input at its own use after the transition.
// Share the traversal across consumers and expand each value at most once.
bool FreshOperands(const ExceptionFlow& flow, const ValueProgram& graph, const DominatorTree& dom,
                   std::span<const CloseFramePhase> routes, std::span<const CloseReceiverUse> cuts,
                   TreeCheckBudget& budget) {
  auto& scratch = *std::pmr::new_delete_resource();
  std::pmr::vector<std::uint8_t> expanded(graph.values.size(), 0, &scratch);
  std::pmr::vector<ValueId> pending(&scratch);
  std::pmr::vector<std::optional<UseId>> phi_heads(&scratch), phi_next(&scratch);
  const auto demand = [&](ValueId value, ExceptionNodeId use) {
    budget.Step();
    if (!dom.nodes[use.value].begin) return true;
    const auto& origin = graph.values[value.value].origin;
    std::optional<WorkBlockId> definition;
    if (const auto* op = std::get_if<OpResult>(&origin)) definition = op->commit;
    if (const auto* phi = std::get_if<PhiDefinition>(&origin)) definition = phi->block;
    if (!definition) return false;
    const auto site = graph.phases[definition->value].input;
    if (!dom.Dominates({site.value}, {use.value}) || routes[site.value].transition_target) return false;
    if (!expanded[value.value]) {
      expanded[value.value] = true;
      pending.push_back(value);
    }
    return true;
  };
  for (const auto& cut : cuts) if (!demand(cut.operand, cut.before)) return false;
  for (std::size_t i = 0; i < pending.size(); ++i) {
    budget.Step();
    const auto value = pending[i];
    if (const auto* result = std::get_if<OpResult>(&graph.values[value.value].origin)) {
      const auto& op = graph.ops[result->op.value];
      if (std::holds_alternative<ValueLexicalLoad>(op.operation)) {
        if (!routes[graph.phases[op.block.value].input.value].selected_read) return false;
        continue;
      }
      if (!std::holds_alternative<ValueCopy>(op.operation) || !CanErasePureOp(op) || op.use_count != 1)
        return false;
      const auto* input = std::get_if<ValueId>(&graph.uses[op.first_use.value].operand);
      if (!input || !demand(*input, graph.phases[op.block.value].input)) return false;
      continue;
    }
    if (phi_heads.empty()) {
      phi_heads.resize(graph.values.size());
      phi_next.resize(graph.uses.size());
      for (std::uint32_t u = 0; u < graph.uses.size(); ++u) {
        budget.Step();
        const auto& use = graph.uses[u];
        if (use.life != ValueLife::kLive) continue;
        if (const auto* phi = std::get_if<ValueId>(&use.owner)) {
          phi_next[u] = phi_heads[phi->value];
          phi_heads[phi->value] = UseId{u};
        }
      }
    }
    if (!phi_heads[value.value]) return false;
    for (auto u = phi_heads[value.value]; u; u = phi_next[u->value]) {
      budget.Step();
      const auto& use = graph.uses[u->value];
      const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
      const auto* input = std::get_if<ValueId>(&use.operand);
      if (!edge || !input) return false;
      const auto& incoming = graph.edges[edge->value];
      const auto source = graph.phases[incoming.source.value].input;
      const auto& node = flow.nodes[source.value];
      if (incoming.successor >= node.successor_count) return false;
      const auto& arc = node.successors[incoming.successor];
      const auto route = routes[source.value].Arc(incoming.successor, routes[arc.target.value].blocked_commit);
      // A phi at an actual transition target was rejected by demand. The
      // remaining phi arms can only contribute from an after-state source.
      if (!route.Follow(EnvironmentCaptureStage::kAfterTransition)) {
        if (arc.target != graph.phases[incoming.target.value].input ||
            (route.inactive && (incoming.kind != FlowEdgeKind::kException ||
                                arc.kind != ExceptionArcKind::kException))) return false;
        continue;
      }
      if (!demand(*input, source)) return false;
    }
  }
  return true;
}

// The depth proof cuts Commit targets. Keep those cuts and the synthetic
// transition root as a view of the exact same exception edges.
struct CloseReceiverAdjacency {
  const ExceptionFlow& flow;
  std::span<const CloseFramePhase> routes;
  std::span<const EnvironmentFrameEdge> transitions;
  std::size_t Size() const { return flow.nodes.size() + 1; }
  bool Continues(std::uint32_t from, std::uint8_t edge) const {
    const auto target = flow.nodes[from].successors[edge].target;
    return routes[from].Arc(edge, routes[target.value].blocked_commit)
        .Follow(EnvironmentCaptureStage::kAfterTransition).has_value();
  }
  bool Valid(std::uint32_t from) const {
    if (from == flow.nodes.size()) {
      for (const auto& edge : transitions)
        if (edge.source.value >= flow.nodes.size() ||
            edge.ordinal >= flow.nodes[edge.source.value].successor_count ||
            edge.ordinal >= flow.nodes[edge.source.value].successors.size())
          return false;
      return true;
    }
    const auto& node = flow.nodes[from];
    if (node.successor_count > node.successors.size()) return false;
    for (std::uint8_t edge = 0; edge < node.successor_count; ++edge)
      if (node.successors[edge].target.value >= routes.size()) return false;
    return true;
  }
  std::size_t Count(std::uint32_t from) const {
    if (from == flow.nodes.size()) return transitions.size();
    const auto& node = flow.nodes[from];
    std::size_t count = 0;
    // The synthetic root holds transition targets only: this is the graph
    // of the second state, whose decided branches are not taken.
    for (std::uint8_t edge = 0; edge < node.successor_count; ++edge)
      count += Continues(from, edge);
    return count;
  }
  BlockId Target(std::uint32_t from, std::size_t ordinal) const {
    if (from == flow.nodes.size()) {
      const auto& edge = transitions[ordinal];
      return {flow.nodes[edge.source.value].successors[edge.ordinal].target.value};
    }
    const auto& node = flow.nodes[from];
    for (std::uint8_t edge = 0; edge < node.successor_count; ++edge)
      if (Continues(from, edge) && ordinal-- == 0)
        return {node.successors[edge].target.value};
    return {UINT32_MAX};  // The builder uses only ordinals smaller than Count.
  }
};

}  // namespace

// A receiver saved before close could still have the nominal value. Dominance
// from *all* transition targets proves that the particular read supplying a
// blocked Commit executed again. Use the same pruned graph as the depth proof.
bool VerifyCloseReceivers(const ExceptionFlow& flow, const ValueProgram& graph, std::span<const CloseFramePhase> routes,
                          std::span<const EnvironmentFrameEdge> transitions,
                          std::span<const CloseReceiverUse> cuts, TreeCheckBudget& budget) {
  if (flow.nodes.size() >= UINT32_MAX - 1 || routes.size() != flow.nodes.size()) return false;
  const auto left = budget.Remaining();
  const auto built = [&]() -> DominatorResult {
    try {
      return detail::DominatorBuilder(CloseReceiverAdjacency{flow, routes, transitions},
          {static_cast<std::uint32_t>(flow.nodes.size())}, {left.bytes, left.work}).Build();
    } catch (DominatorError error) {
      return error;
    } catch (const std::bad_alloc&) {
      return DominatorError::kResourceLimit;
    }
  }();
  const auto* dom = std::get_if<DominatorTree>(&built);
  if (!dom) return false;
  budget.Admit(dom->work.allocated_bytes, 1);
  budget.Step(dom->work.steps);
  return FreshOperands(flow, graph, *dom, routes, cuts, budget);
}

}  // namespace abcd::source
