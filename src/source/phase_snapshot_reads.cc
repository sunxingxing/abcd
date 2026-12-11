// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phase_snapshot_reads.h"

#include "../analysis/phased_availability_scope.h"

#include <limits>

namespace abcd::source {
namespace {
using namespace analysis;
void Need(bool ok) { RequireTree(ok, TreeStructureError::kOwnership); }
bool SourceRead(const ValueOp& operation, const OpEvaluation& placement) {
  return operation.life == ValueLife::kLive && placement.kind != EvaluationKind::kAlias &&
      placement.kind != EvaluationKind::kElidedPure;
}
}
PhaseSnapshotReads::PhaseSnapshotReads(const ValueProgram& graph, const EvaluationPlan& plan,
    WorkBlockId entry, TreeCheckBudget& budget) : graph_(graph), plan_(plan) {
  Need(graph.phases.size() == graph.blocks.size() && plan.operations.size() == graph.ops.size());
  Need(plan.aliases.empty() || plan.aliases.size() == graph.values.size());
  RequireTree(graph.edges.size() < std::numeric_limits<std::uint32_t>::max(), TreeStructureError::kResourceLimit);
  // The verified availability scope covers the imported entry and every
  // completion, including exceptions. Explicit proposals can use another
  // entry and need the full-flow tree rooted at that entry.
  if (entry == WorkBlockId{}) borrowed_order_ = PhasedAvailabilityScope::Dominators(graph);
  if (!borrowed_order_) {
    const auto left = budget.Remaining();
    auto built = BuildValueDominators(graph, BlockId{entry.value}, {left.bytes, left.work});
    if (const auto* error = std::get_if<DominatorError>(&built)) {
      switch (*error) {
        case DominatorError::kWorkLimit: throw TreeStructureError::kWorkLimit;
        case DominatorError::kResourceLimit: throw TreeStructureError::kResourceLimit;
        case DominatorError::kEmptyGraph: case DominatorError::kInvalidEntry:
        case DominatorError::kInvalidEdge: throw TreeStructureError::kOwnership;
      }
    }
    owned_order_ = std::get<DominatorTree>(std::move(built));
    budget.Admit(owned_order_.work.allocated_bytes, 1);
    budget.Step(owned_order_.work.steps);
    budget.Release(owned_order_.work.allocated_bytes -
        owned_order_.nodes.capacity() * sizeof(DominatorNode));
  }
  const auto& order = Order();
  budget.Array(demands_, graph.values.size());
  // A dominator subtree is an interval. The extrema of all demand positions
  // suffice for O(1) queries; no per-producer CFG walk or pairwise use scan.
  // Indexing is O(B+E+V+U), plus the shared LT dominator construction.
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    budget.Step(); const auto& use = graph.uses[i];
    const auto* value = std::get_if<ValueId>(&use.operand);
    if (use.life != ValueLife::kLive || !value) continue;
    Need(value->value < graph.values.size());
    const auto canonical = ResolveEvaluationValue(plan, *value);
    Need(canonical.value < graph.values.size());
    if (!std::holds_alternative<OpResult>(graph.values[canonical.value].origin)) continue;
    WorkBlockId block; Position position;
    if (const auto* owner = std::get_if<OpId>(&use.owner)) {
      Need(owner->value < graph.ops.size()); const auto& op = graph.ops[owner->value];
      // Elided pure reads have no source event. Their live downstream uses
      // are still indexed against the resolved value at their own sites.
      if (!SourceRead(op, plan.operations[owner->value])) continue;
      Need(i >= op.first_use.value && i - op.first_use.value < op.use_count);
      block = op.block; position = {op.order, static_cast<std::uint32_t>(i - op.first_use.value)};
    } else {
      Need(use.incoming.has_value());
      const auto* edge = std::get_if<EdgeId>(&*use.incoming);
      Need(edge && edge->value < graph.edges.size());
      block = graph.edges[edge->value].source;
      Need(block.value < graph.blocks.size());
      // Phi operands are read on the incoming edge, after all block operands.
      position = {graph.blocks[block.value].op_count, 0};
    }
    Need(block.value < order.nodes.size());
    const auto begin = order.nodes[block.value].begin;
    if (!begin) continue;
    auto& demand = demands_[canonical.value];
    if (!demand.first || begin < demand.first) { demand.first = begin; demand.earliest = position; }
    else if (begin == demand.first && position < demand.earliest) demand.earliest = position;
    demand.last = std::max(demand.last, begin);
  }
}
bool PhaseCompletionPrecedes(const ValueProgram& graph, const DominatorTree& order,
    OpId enclosure, UseId read) {
  if (enclosure.value >= graph.ops.size() || read.value >= graph.uses.size()) return false;
  const auto before = graph.ops[enclosure.value].block;
  if (before.value >= graph.phases.size() || before.value >= graph.blocks.size()) return false;
  const auto& phase = graph.phases[before.value];
  const auto& block = graph.blocks[before.value];
  if (phase.phase != ExceptionPhase::kBefore || phase.operation != enclosure ||
      !block.edge_count || block.first_edge.value >= graph.edges.size()) return false;
  // The verified phased flow places successful completion before the optional
  // exception edge. An always-throwing operation has no Commit successor.
  const auto& edge = graph.edges[block.first_edge.value];
  if (edge.kind != FlowEdgeKind::kFallthrough || edge.source != before ||
      edge.target.value >= graph.phases.size()) return false;
  const auto& commit = graph.phases[edge.target.value];
  if (commit.phase != ExceptionPhase::kCommit || commit.operation != enclosure) return false;
  const auto& use = graph.uses[read.value];
  if (use.life != ValueLife::kLive) return false;
  std::optional<WorkBlockId> at;
  if (const auto* owner = std::get_if<OpId>(&use.owner)) {
    if (owner->value >= graph.ops.size() || *owner == enclosure) return false;
    at = graph.ops[owner->value].block;
  } else if (use.incoming) {
    if (const auto* incoming = std::get_if<EdgeId>(&*use.incoming); incoming && incoming->value < graph.edges.size())
      at = graph.edges[incoming->value].source;
  }
  return at && order.Dominates(BlockId{edge.target.value}, BlockId{at->value});
}
bool PhaseSnapshotReads::Available(OpId producer, UseId save) const {
  if (producer.value >= graph_.ops.size() || save.value >= graph_.uses.size()) return false;
  const auto& op = graph_.ops[producer.value]; const auto& use = graph_.uses[save.value];
  const auto* owner = std::get_if<OpId>(&use.owner);
  const auto* value = std::get_if<ValueId>(&use.operand);
  if (!op.result || !owner || owner->value >= graph_.ops.size() || !value ||
      value->value >= graph_.values.size() || use.life != ValueLife::kLive) return false;
  const auto canonical = ResolveEvaluationValue(plan_, *value);
  if (canonical != *op.result || canonical.value >= graph_.values.size()) return false;
  const auto* source = std::get_if<OpResult>(&graph_.values[canonical.value].origin);
  if (!source || source->op != producer || !source->commit) return false;
  const auto& consumer = graph_.ops[owner->value];
  const auto& order = Order();
  if (!SourceRead(consumer, plan_.operations[owner->value]) ||
      save.value < consumer.first_use.value || save.value - consumer.first_use.value >= consumer.use_count ||
      consumer.block.value >= order.nodes.size() || source->commit->value >= order.nodes.size()) return false;
  const auto shape = DescribeEvaluation(consumer.operation);
  if (!shape || shape->inputs != InputEvaluation::kEager) return false;
  if (!order.Dominates(BlockId{source->commit->value}, BlockId{consumer.block.value})) return false;
  const auto& subtree = order.nodes[consumer.block.value];
  const auto& demand = demands_[canonical.value];
  const Position position{consumer.order, save.value - consumer.first_use.value};
  return demand.first && subtree.begin <= demand.first && demand.last < subtree.end &&
      (demand.first != subtree.begin || position <= demand.earliest);
}
}
