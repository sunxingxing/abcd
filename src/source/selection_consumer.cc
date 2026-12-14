// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "selection_consumer.h"
#include "assignment_values.h"
#include "reference_arguments.h"
#include "tree_checks.h"
#include <algorithm>
#include <bit>
namespace abcd::source {
using namespace analysis;
SelectionCorridors::SelectionCorridors(const ValueProgram& graph,
    std::span<const DiscardedSelection> discarded) {
    previous.resize(graph.blocks.size());
    corridor.resize(graph.blocks.size()); position.resize(graph.blocks.size());
    tails.resize(graph.blocks.size());
    std::vector<std::size_t> incoming;
    std::vector<std::optional<WorkBlockId>> next;
    std::vector<std::uint8_t> predecessors, visited;
    incoming.resize(graph.blocks.size()); next.resize(graph.blocks.size());
    predecessors.resize(graph.blocks.size()); visited.resize(graph.blocks.size());
    for (const auto& edge : graph.edges) { ++incoming[edge.target.value]; }
    // The normal importer places MethodEntry at block zero, with no stored
    // edge for that path. A sole backedge cannot connect across iterations.
    if (graph.phases.empty() && !incoming.empty()) ++incoming.front();
    // A sole ordinary successor and sole incoming edge prove equal execution
    // counts along a linear corridor. Edge polarity and physical block order
    // do not define it. Resume/exception transfers and unentered cycles stay out.
    for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
      const auto& block = graph.blocks[b];
      if (block.edge_count != 1) continue;
      const auto& edge = graph.edges[block.first_edge.value];
      if ((edge.kind != FlowEdgeKind::kTaken && edge.kind != FlowEdgeKind::kFallthrough) ||
          incoming[edge.target.value] != 1) continue;
      next[b] = edge.target; predecessors[edge.target.value] = 1;
    }
    if (!discarded.empty()) selections.resize(graph.blocks.size());
    for (const auto& selection : discarded) {
      const auto header = graph.ops[selection.branch.value].block;
      const auto join = selection.join;
      // Both arms have independently proved their complete paths. A third
      // entry to the join would break equal execution of header and suffix.
      if (incoming[join.value] != selection.arms.size() ||
          selection.arms[0].exit == selection.arms[1].exit ||
          next[header.value] || predecessors[join.value]) continue;
      next[header.value] = join;
      predecessors[join.value] = 1;
      selections[header.value] = &selection;
    }
    for (std::size_t root = 0; root < graph.blocks.size(); ++root) {
      if (predecessors[root]) continue;
      auto block = WorkBlockId{static_cast<std::uint32_t>(root)};
      std::size_t rank = 0;
      for (;;) {
        RequireTree(!visited[block.value],TreeStructureError::kOwnership); visited[block.value] = 1;
        corridor[block.value] = WorkBlockId{static_cast<std::uint32_t>(root)}; position[block.value] = rank++;
        if (!next[block.value]) break;
        const auto following = *next[block.value];
        previous[following.value] = block; block = following;
      }
      tails[root]=block;
    }
}
bool SelectionCorridors::Follows(WorkBlockId start,WorkBlockId end) const {
  return start==end || (corridor[start.value] && corridor[start.value]==corridor[end.value] &&
      position[start.value]<position[end.value]);
}

SelectionConsumer FindSelectionConsumer(const ValueProgram& graph, const SelectionRegion& region,
    const SelectionRegion* logical_left, const SelectionCorridors* corridors,
    const EvaluationPlan* evaluation, const ReferenceArguments* references) {
  SelectionConsumer result;
  const auto* projection = logical_left && logical_left->logical ? &*logical_left->logical : nullptr;
  std::vector<analysis::OpId> predicates;
  if (projection) {
    predicates.resize(projection->truths.size());
    std::copy(projection->truths.begin(), projection->truths.end(), predicates.begin());
    std::sort(predicates.begin(), predicates.end());
  }
  const auto refuse = [&](SelectionExitReason reason, UseId witness) {
    result.kind = reason == SelectionExitReason::kSnapshot ? SelectionExitKind::kSnapshot : SelectionExitKind::kMaterialized;
    result.reason = reason; result.witness = witness;
    const auto& occurrence = graph.uses[witness.value];
    if (occurrence.incoming) if (const auto* edge = std::get_if<EdgeId>(&*occurrence.incoming)) result.edge = *edge;
    return result;
  };
  for (auto use = graph.values[region.merged.value].first_use; use; use = graph.uses[use->value].next) {
    const auto& occurrence = graph.uses[use->value];
    // A projected assignment result is produced by the write. Only the
    // write's stored operand observes the RHS selection in source.
    if (occurrence.life != ValueLife::kLive ||
        (evaluation && AssignmentProducer(*evaluation, *use)) ||
        (evaluation && references && references->ReceiverTransport(graph, *evaluation, occurrence))) continue;
    if (logical_left && occurrence.owner == decltype(occurrence.owner){logical_left->merged}) {
      const auto* edge = occurrence.incoming ? std::get_if<EdgeId>(&*occurrence.incoming) : nullptr;
      if (result.keep || !edge || (projection && !projection->keep_consequent ? logical_left->evaluate_input : logical_left->keep_input) != *edge || occurrence.role != OperandRole::kPhiInput)
        return refuse(SelectionExitReason::kKeepEdge, *use);
      result.keep = use; result.edge = *edge; continue;
    }
    const auto* owner = std::get_if<OpId>(&occurrence.owner);
    if (!owner) return refuse(SelectionExitReason::kPhiUse, *use);
    if (projection) {
      // The truth projection proves these original observations are pure tests
      // of the same retained value; every other observation still refuses.
      if (!std::binary_search(predicates.begin(), predicates.end(), *owner)) return refuse(SelectionExitReason::kProtocolRole, *use);
      if (*use == projection->input) result.use = use;
      continue;
    }
    if (result.use) return refuse(SelectionExitReason::kMultipleUses, *use);
    if (graph.ops[owner->value].block != region.join &&
        (!corridors || !corridors->Follows(region.join,graph.ops[owner->value].block)))
      return refuse(SelectionExitReason::kCrossBlock, *use);
    if (logical_left && *use != graph.ops[logical_left->boolean.value].first_use)
      return refuse(SelectionExitReason::kProtocolRole, *use);
    // Spread's source is an eager read only in a checked private array.
    if (evaluation && SelectedArrayInput(*evaluation, *use) == region.merged) {
      result.use = use;
      continue;
    }
    const auto shape = DescribeEvaluation(graph.ops[owner->value].operation);
    if (!shape || occurrence.role == OperandRole::kReceiver) return refuse(SelectionExitReason::kProtocolRole, *use);
    const bool snapshot = evaluation ? shape->NeedsSnapshot(*evaluation, *owner, occurrence.role) :
        shape->NeedsSnapshot(occurrence.role);
    if (snapshot || PredicateSnapshot(graph, graph.ops[owner->value], occurrence.operand))
      return refuse(SelectionExitReason::kSnapshot, *use);
    result.use = use;
  }
  if (logical_left && !result.keep) { result.reason = SelectionExitReason::kKeepEdge; return result; }
  if (result.use) {
    result.kind = result.keep ? SelectionExitKind::kPredicateKeep : SelectionExitKind::kUnique;
    result.reason = SelectionExitReason::kNone;
  }
  return result;
}
}
