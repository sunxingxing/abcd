#include "phase_snapshot_reads.h"

#include <limits>

namespace abcd::source {
namespace {
using namespace analysis;
void Need(bool ok) { RequireTree(ok, TreeStructureError::kOwnership); }
}
PhaseSnapshotReads::PhaseSnapshotReads(const ValueProgram& graph, const EvaluationPlan& plan,
    WorkBlockId entry, TreeCheckBudget& budget) : graph_(graph), plan_(plan) {
  Need(graph.phases.size() == graph.blocks.size() && plan.operations.size() == graph.ops.size());
  Need(plan.aliases.empty() || plan.aliases.size() == graph.values.size());
  RequireTree(graph.edges.size() < std::numeric_limits<std::uint32_t>::max(), TreeStructureError::kResourceLimit);
  budget.Array(completions_, graph.ops.size());
  for (std::size_t i = 0; i < graph.phases.size(); ++i) {
    budget.Step(); const auto& phase = graph.phases[i];
    if (phase.phase != ExceptionPhase::kCommit || !phase.operation) continue;
    Need(phase.operation->value < graph.ops.size() && !completions_[phase.operation->value]);
    completions_[phase.operation->value] = WorkBlockId{static_cast<std::uint32_t>(i)};
  }
  std::vector<std::uint32_t> offsets, cursors;
  std::vector<BlockId> successors;
  budget.Array(offsets, graph.blocks.size() + 1);
  budget.Array(cursors, graph.blocks.size());
  budget.Array(successors, graph.edges.size());
  // All completions, including exceptions: a handler read may bypass the
  // proposed save even when every ordinary continuation follows it.
  for (const auto& edge : graph.edges) {
    budget.Step(); Need(edge.source.value < graph.blocks.size() && edge.target.value < graph.blocks.size());
    ++offsets[edge.source.value + 1];
  }
  for (std::size_t i = 0; i < graph.blocks.size(); ++i) {
    budget.Step(); offsets[i + 1] += offsets[i]; cursors[i] = offsets[i];
  }
  for (const auto& edge : graph.edges) {
    budget.Step(); successors[cursors[edge.source.value]++] = BlockId{edge.target.value};
  }
  const auto left = budget.Remaining();
  auto built = BuildDominators({offsets, successors}, BlockId{entry.value}, {left.bytes, left.work});
  if (const auto* error = std::get_if<DominatorError>(&built)) {
    switch (*error) {
      case DominatorError::kWorkLimit: throw TreeStructureError::kWorkLimit;
      case DominatorError::kResourceLimit: throw TreeStructureError::kResourceLimit;
      case DominatorError::kEmptyGraph: case DominatorError::kInvalidEntry:
      case DominatorError::kInvalidEdge: throw TreeStructureError::kOwnership;
    }
  }
  order_ = std::get<DominatorTree>(std::move(built));
  budget.Admit(order_.work.allocated_bytes, 1); budget.Step(order_.work.steps);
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
      if (op.life != ValueLife::kLive || plan.operations[owner->value].kind == EvaluationKind::kAlias) continue;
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
    Need(block.value < order_.nodes.size());
    const auto begin = order_.nodes[block.value].begin;
    if (!begin) continue;
    auto& demand = demands_[canonical.value];
    if (!demand.first || begin < demand.first) { demand.first = begin; demand.earliest = position; }
    else if (begin == demand.first && position < demand.earliest) demand.earliest = position;
    demand.last = std::max(demand.last, begin);
  }
}
bool PhaseSnapshotReads::CompletedBefore(OpId enclosure, UseId read) const {
  if (enclosure.value >= graph_.ops.size() || read.value >= graph_.uses.size()) return false;
  const auto completion = completions_[enclosure.value];
  if (!completion) return false;
  const auto& use = graph_.uses[read.value];
  if (use.life != ValueLife::kLive) return false;
  std::optional<WorkBlockId> at;
  if (const auto* owner = std::get_if<OpId>(&use.owner)) {
    if (owner->value >= graph_.ops.size() || *owner == enclosure) return false;
    at = graph_.ops[owner->value].block;
  } else if (use.incoming) {
    if (const auto* edge = std::get_if<EdgeId>(&*use.incoming); edge && edge->value < graph_.edges.size())
      at = graph_.edges[edge->value].source;
  }
  return at && order_.Dominates(BlockId{completion->value}, BlockId{at->value});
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
  if (consumer.life != ValueLife::kLive || plan_.operations[owner->value].kind == EvaluationKind::kAlias ||
      save.value < consumer.first_use.value || save.value - consumer.first_use.value >= consumer.use_count ||
      consumer.block.value >= order_.nodes.size() || source->commit->value >= order_.nodes.size()) return false;
  const auto shape = DescribeEvaluation(consumer.operation);
  if (!shape || shape->inputs != InputEvaluation::kEager) return false;
  if (!order_.Dominates(BlockId{source->commit->value}, BlockId{consumer.block.value})) return false;
  const auto& subtree = order_.nodes[consumer.block.value];
  const auto& demand = demands_[canonical.value];
  const Position position{consumer.order, save.value - consumer.first_use.value};
  return demand.first && subtree.begin <= demand.first && demand.last < subtree.end &&
      (demand.first != subtree.begin || position <= demand.earliest);
}
}
