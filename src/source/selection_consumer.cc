// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "selection_consumer.h"
#include "evaluation_sequence.h"
#include "../phase_arena.h"
#include "assignment_values.h"
#include "reference_arguments.h"
#include "tree_checks.h"
#include <algorithm>
#include <bit>
namespace abcd::source {
using namespace analysis;
namespace {
template<class Link>
void IndexOrdinaryLinks(const ValueProgram& graph, std::span<std::size_t> incoming, Link link) {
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
    link(b, edge.target);
  }
}
}  // namespace

EvaluationSequence::EvaluationSequence(const analysis::ValueProgram& graph, const EvaluationPlan& plan)
    : graph_(graph), normal_(plan.flow == EvaluationFlow::kNormal) {
  std::size_t physical = 0;
  for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
    const auto& block = graph.blocks[b];
    RequireTree(block.first_op.value == physical && block.op_count <= graph.ops.size() - physical,
                TreeStructureError::kOwnership);
    for (std::size_t n = 0; n < block.op_count; ++n) {
      const auto& op = graph.ops[physical++];
      RequireTree(op.block.value == b && op.order == n, TreeStructureError::kOwnership);
    }
  }
  RequireTree(physical == graph.ops.size(), TreeStructureError::kOwnership);
  // Without joins between execution corridors, physical order and the
  // validated block table already ARE the schedule and coordinate indexes.
  if (!normal_ || graph.blocks.size() <= 1) return;
  // The schedule needs links only. Count rooted chains before splitting
  // phi edges, so a copy in an unentered cycle cannot create a new root.
  PhaseArena arena;
  struct Link {
    std::optional<WorkBlockId> next;
    bool previous = false, rooted = false, visited = false;
  };
  std::pmr::vector<Link> links(graph.blocks.size(), &arena);
  std::pmr::vector<std::size_t> incoming(graph.blocks.size(), &arena);
  std::size_t joined = 0;
  IndexOrdinaryLinks(graph, incoming, [&](std::size_t b, WorkBlockId target) {
    links[b].next = target;
    links[target.value].previous = true;
    ++joined;
  });
  if (!joined) return;
  std::pmr::vector<std::uint8_t> copied(&arena);
  if (plan.phis) {
    copied.resize(graph.edges.size());
    for (const auto& bundle : plan.phis->bundles) {
      if (const auto* edge = std::get_if<EdgeId>(&bundle.incoming))
        copied[edge->value] = !bundle.schedule.steps.empty();
    }
  }
  std::size_t rooted = 0;
  for (std::size_t root = 0; root < links.size(); ++root) {
    if (links[root].previous) continue;
    for (auto b = root;;) {
      auto& row = links[b];
      RequireTree(!row.rooted, TreeStructureError::kOwnership);
      row.rooted = true;
      ++rooted;
      if (!row.next) break;
      b = row.next->value;
    }
  }
  if (rooted != links.size() || !copied.empty()) {
    for (std::size_t b = 0; b < links.size(); ++b) {
      auto& row = links[b];
      if (row.next && (!row.rooted || (!copied.empty() && copied[graph.blocks[b].first_edge.value]))) {
        links[row.next->value].previous = false;
        row.next.reset();
        --joined;
      }
    }
    if (!joined) return;
  }
  physical_ = false;
  operations_.resize(graph.ops.size());
  position_.resize(graph.ops.size());
  domain_.resize(graph.ops.size());
  ends_.resize(graph.blocks.size());
  std::size_t count = 0, groups = 0;
  for (std::size_t root = 0; root < graph.blocks.size(); ++root) {
    if (links[root].previous) continue;
    auto b = root;
    for (;;) {
      RequireTree(!links[b].visited, TreeStructureError::kOwnership);
      links[b].visited = true;
      const auto& block = graph.blocks[b];
      for (std::size_t n = 0; n < block.op_count; ++n) {
        const auto op = block.first_op.value + n;
        operations_[count] = OpId{static_cast<std::uint32_t>(op)};
        position_[op] = count++;
        domain_[op] = groups;
      }
      if (!links[b].next) break;
      b = links[b].next->value;
    }
    ends_[groups++] = count;
  }
  RequireTree(count == graph.ops.size(), TreeStructureError::kOwnership);
  ends_.resize(groups);
}

SelectionCorridors::SelectionCorridors(const ValueProgram& graph,
    std::span<const DiscardedSelection> discarded) {
    previous.resize(graph.blocks.size());
    corridor.resize(graph.blocks.size()); position.resize(graph.blocks.size());
    tails.resize(graph.blocks.size());
    // Counts are dead before ranking. Each successor is consumed before
    // its slot becomes a tail, and only a root can have a published tail.
    auto& incoming = position;
    auto& next = tails;
    IndexOrdinaryLinks(graph, incoming, [&](std::size_t b, WorkBlockId target) {
      next[b] = target;
      previous[target.value] = WorkBlockId{static_cast<std::uint32_t>(b)};
    });
    if (!discarded.empty()) selections.resize(graph.blocks.size());
    for (const auto& selection : discarded) {
      const auto header = graph.ops[selection.branch.value].block;
      const auto join = selection.join;
      // Both arms have independently proved their complete paths. A third
      // entry to the join would break equal execution of header and suffix.
      if (incoming[join.value] != selection.arms.size() ||
          selection.arms[0].exit == selection.arms[1].exit ||
          next[header.value] || previous[join.value]) continue;
      next[header.value] = join;
      previous[join.value] = header;
      selections[header.value] = &selection;
    }
    std::size_t ranked = 0;
    for (std::size_t root = 0; root < graph.blocks.size(); ++root) {
      if (previous[root]) continue;
      auto block = WorkBlockId{static_cast<std::uint32_t>(root)};
      std::size_t rank = 0;
      for (;;) {
        RequireTree(!corridor[block.value],TreeStructureError::kOwnership);
        corridor[block.value] = WorkBlockId{static_cast<std::uint32_t>(root)}; position[block.value] = rank++;
        if (!next[block.value]) break;
        const auto following = *next[block.value];
        next[block.value].reset();
        block = following;
      }
      tails[root]=block;
      ranked += rank;
    }
    // Rootless cycles have no execution-count proof. Do not expose their
    // temporary links, even when a later phi copy would split the cycle.
    if (ranked != graph.blocks.size()) {
      for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
        if (corridor[b]) continue;
        previous[b].reset();
        tails[b].reset();
        position[b] = 0;
      }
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
