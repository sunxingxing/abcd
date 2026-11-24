#include "close_frame_receivers.h"
#include "abcd/analysis/dominators.h"
#include "../analysis/value_edits.h"
#include "recovery_scratch.h"

namespace abcd::source {
using namespace analysis;
namespace {
// A unanimous SSA phi can still carry an older dynamic instance of its input.
// Check each reachable copy and phi input at its own use after the transition.
// Share the traversal across consumers and expand each value at most once.
bool FreshOperands(const ValueProgram& graph, const DominatorTree& dom, std::span<const CloseFramePhase> routes,
                   std::span<const CloseReceiverUse> cuts, TreeCheckBudget& budget) {
  RecoveryScratch scratch(budget);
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
      if (!edge || !input || !demand(*input, graph.phases[graph.edges[edge->value].source.value].input)) return false;
    }
  }
  return true;
}

}  // namespace

// A receiver saved before close could still have the nominal value. Dominance
// from *all* transition targets proves that the particular read supplying a
// blocked Commit executed again. Use the same pruned graph as the depth proof.
bool VerifyCloseReceivers(const ExceptionFlow& flow, const ValueProgram& graph, std::span<const CloseFramePhase> routes,
                          std::span<const EnvironmentFrameEdge> transitions,
                          std::span<const CloseReceiverUse> cuts, TreeCheckBudget& budget) {
  if (flow.nodes.size() >= UINT32_MAX - 1) return false;
  const auto size = static_cast<std::uint32_t>(flow.nodes.size());
  RecoveryScratch scratch(budget);
  std::pmr::vector<std::uint32_t> offsets(size + 2, 0, &scratch);
  std::pmr::vector<BlockId> successors(&scratch);
  successors.reserve(flow.nodes.size() * kMaxNormalSuccessors + transitions.size());
  for (std::uint32_t i = 0; i < size; ++i) {
    budget.Step();
    offsets[i] = static_cast<std::uint32_t>(successors.size());
    const auto& node = flow.nodes[i];
    for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      const auto dest = node.successors[e].target;
      if (!routes[dest.value].blocked_commit) successors.push_back({dest.value});
    }
  }
  offsets[size] = static_cast<std::uint32_t>(successors.size());
  for (const auto& edge : transitions) {
    budget.Step();
    successors.push_back({flow.nodes[edge.source.value].successors[edge.ordinal].target.value});
  }
  offsets[size + 1] = static_cast<std::uint32_t>(successors.size());
  const auto left = budget.Remaining();
  auto built = BuildDominators({offsets, successors}, {size}, {left.bytes, left.work});
  const auto* dom = std::get_if<DominatorTree>(&built);
  if (!dom) return false;
  budget.Admit(dom->work.allocated_bytes, 1);
  budget.Step(dom->work.steps);
  return FreshOperands(graph, *dom, routes, cuts, budget);
}

}  // namespace abcd::source
