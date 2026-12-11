// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phased_selection_paths.h"
#include "reference_arguments.h"
#include "evaluation_plan.h"
#include "evaluation_liveness.h"
#include "for_in_evaluation.h"
#include "for_of_evaluation.h"
#include "logical_evaluation.h"
#include "tree_checks.h"
namespace abcd::source {
using namespace analysis;
namespace {
bool InertSelectionOperation(const ValueOp& op) {
  return op.normal == LanguageEffect::kNone && op.before_throw == LanguageEffect::kNone &&
      op.exceptional == ExceptionalCompletion::kImpossible;
}
// Closed paths are indexed once from successors to predecessors. A child is a
// SelectionRegion over original phi inputs, never a fabricated intermediate phi.
// Cycles, competing source observations and non-expression effects stay opaque;
// execution/catch admission remains with the common operand analysis.
}  // namespace
std::vector<WorkBlockId> PhaseSelectionPostorder(const ValueProgram& graph, TreeCheckBudget& budget) {
  RequireTree(graph.blocks.size() <= UINT32_MAX, TreeStructureError::kResourceLimit);
  std::vector<WorkBlockId> order;
  budget.Array(order, graph.blocks.size());
  const auto retained = budget.ActiveBytes();
  {
    struct Visit { WorkBlockId block; std::uint32_t edge = 0; };
    std::vector<std::uint8_t> seen;
    std::vector<Visit> stack;
    budget.Array(seen, graph.blocks.size()); budget.Array(stack, graph.blocks.size());
    std::size_t ordered = 0;
    for (std::size_t start = 0; start < graph.blocks.size(); ++start) {
      budget.Step(); if (seen[start]) continue;
      std::size_t depth = 1;
      stack[0] = {WorkBlockId{static_cast<std::uint32_t>(start)}};
      seen[start] = 1;
      while (depth) {
        budget.Step(); auto& visit = stack[depth - 1]; const auto& block = graph.blocks[visit.block.value];
        if (visit.edge == block.edge_count) { order[ordered++] = visit.block; --depth; continue; }
        const auto& edge = graph.edges[block.first_edge.value + visit.edge++];
        if (edge.kind == FlowEdgeKind::kException || seen[edge.target.value]) continue;
        seen[edge.target.value] = 1;
        stack[depth++] = {edge.target};
      }
    }
  }
  budget.Release(budget.ActiveBytes() - retained);
  return order;
}
std::vector<SelectionRegion> NestedPhaseSelections(const ValueProgram& graph,
    const EvaluationPlan& plan, std::span<const SelectionRegion> candidates, PhaseSelectionInputs inputs,
    std::span<const std::uint32_t> normal_incoming, std::span<const std::uint8_t> staged,
    std::span<const OpId> roots, std::span<const std::optional<OpId>> prefix_owners,
    const ReferenceArguments& references, std::vector<WorkBlockId> order, TreeCheckBudget& budget) {
  RequireTree(staged.size() == graph.ops.size() && roots.size() == graph.ops.size() &&
      prefix_owners.size() == graph.ops.size() && normal_incoming.size() == graph.blocks.size() &&
      inputs.edge_inputs.size() == graph.edges.size() && inputs.edge_copy_counts.size() == graph.edges.size() &&
      inputs.phi_input_counts.size() == graph.values.size() && (order.empty() || order.size() == graph.blocks.size()),
      TreeStructureError::kOwnership);
  RequireTree(graph.blocks.size() <= UINT32_MAX && graph.uses.size() <= UINT32_MAX,
      TreeStructureError::kResourceLimit);
  struct Path {
    ValueId value;
    std::optional<WorkBlockId> tail;  // absent for a bare branch edge into the join
    WorkBlockId join;
    std::optional<EdgeId> incoming;
    SelectionOperand operand;
    std::size_t leaves = 1;
    std::optional<std::size_t> child;
  };
  struct PhiPath { EdgeId edge; ValueId operand; };
  struct PhiSnapshotPath { PhiPath input; };
  struct SelectionPath { std::uint32_t region, leaves; };
  using PathOwner = std::variant<std::monostate, PhiPath, PhiSnapshotPath, SelectionPath>;
  static_assert(sizeof(PathOwner) <= sizeof(SelectionPath) + sizeof(std::uint32_t));
  enum class ArgumentUse : std::uint8_t { kUnseen, kRejected, kOwned };
  struct PrefixOwner { const SelectionRegion* region = nullptr; bool conflicting = false; };
  std::vector<PathOwner> block_paths;
  std::vector<std::uint8_t> claimed_leaves;
  std::vector<ArgumentUse> argument_uses;
  std::vector<PrefixOwner> attached_prefixes;
  for (const auto& region : candidates) {
    budget.Step();
    // A prefix attached to another Phi has an existing execution owner.
    // Only a completion of that same decision may replace it.
    if (region.prefix_parent) {
      if (attached_prefixes.empty()) budget.Array(attached_prefixes, graph.values.size());
      auto& prefix = attached_prefixes[region.merged.value];
      prefix.conflicting |= prefix.region != nullptr;
      prefix.region = &region;
    }
  }
  if (order.empty()) order = PhaseSelectionPostorder(graph, budget);
  std::vector<SelectionRegion> regions;
  const auto owned_path = [&](EdgeId edge) -> const PathOwner* {
    const auto target = graph.edges[edge.value].target;
    // Covering all phi inputs proves the join's values, not execution of
    // the deciding predicate. Another entry into an arm can bypass it.
    // Shared-arm discovery accounts for those entries as a single decision.
    if (normal_incoming[target.value] != 1 || block_paths.empty()) return nullptr;
    const auto& path = block_paths[target.value];
    return std::holds_alternative<std::monostate>(path) ? nullptr : &path;
  };
  const auto save_path = [&](WorkBlockId block, PathOwner path) {
    if (block_paths.empty()) budget.Array(block_paths, graph.blocks.size());
    block_paths[block.value] = path;
  };
  const auto read_path = [&](const PathOwner& owner) -> Path {
    // Path identities borrow the original incoming edge or the already
    // discovered region. Restore its fields without replaying a path search.
    if (const auto* selection = std::get_if<SelectionPath>(&owner)) {
      const auto& region = regions[selection->region];
      return {region.merged, region.header, region.join, {}, SelectionChild{region.branch},
          selection->leaves, selection->region};
    }
    const auto* snapshot = std::get_if<PhiSnapshotPath>(&owner);
    const auto& leaf = snapshot ? snapshot->input : std::get<PhiPath>(owner);
    const auto& edge = graph.edges[leaf.edge.value];
    const auto& use = graph.uses[inputs.SingleCopy(leaf.edge)->value];
    const SelectionOperand operand = snapshot ? SelectionOperand{SelectionSnapshot{leaf.operand}} :
        SelectionOperand{leaf.operand};
    return {std::get<ValueId>(use.owner), edge.source, edge.target, leaf.edge, operand};
  };
  const auto accepts = [&](WorkBlockId block, const Path& path) {
    const auto& range = graph.blocks[block.value];
    const auto child = path.child ? std::optional{regions[*path.child].branch} : std::nullopt;
    const auto* value = std::get_if<ValueId>(&path.operand);
    const auto* result = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    for (std::uint32_t i = 0; i < range.op_count; ++i) {
      budget.Step(); const OpId id{range.first_op.value + i}; const auto& op = graph.ops[id.value];
      if (op.life != ValueLife::kLive) continue;
      if (staged[id.value]) return false;
      const auto kind = BeforeLogicalFusion(graph, plan, id.value).kind;
      // Use the same initialized-cell evidence as flat arm discovery.
      // The guard supplies no source action; the lexical read still belongs
      // to its actual expression and a staged catch snapshot stays in place.
      if (kind == EvaluationKind::kCellGuard && plan.cells &&
          IsInitializedCellGuard(graph, *plan.cells, id)) continue;
      if (kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure ||
          IsForOfTransport(graph, plan, id) || IsForInTransport(graph, plan, id) ||
          std::holds_alternative<ValueJump>(op.operation) || std::holds_alternative<ValueNop>(op.operation)) {
        if (!InertSelectionOperation(op)) return false;
        continue;
      }
      if (child && (roots[id.value] == *child || prefix_owners[roots[id.value].value] == child)) continue;
      if (result && roots[id.value] == result->op &&
          BeforeLogicalFusion(graph, plan, result->op.value).kind == EvaluationKind::kPhiInput) continue;
      return false;
    }
    return true;
  };
  const auto one_argument = [&](ValueId merged) {
    if (argument_uses.empty()) budget.Array(argument_uses, graph.values.size());
    auto& argument = argument_uses[merged.value];
    if (argument != ArgumentUse::kUnseen) return argument == ArgumentUse::kOwned;
    argument = ArgumentUse::kRejected;
    const OperandUse* occurrence = nullptr;
    const OperandUse* receiver = nullptr;
    for (auto out = graph.values[merged.value].first_use; out; out = graph.uses[out->value].next) {
      budget.Step(); const auto& use = graph.uses[out->value];
      if (use.life != ValueLife::kLive) continue;
      if (plan.phase_prefix_domain == PhasePrefixDomain::kSelection && use.role == OperandRole::kReceiver) {
        // One native Reference has one receiver wire. A distinct invocation
        // stays a second observation even if it reads the same SSA value.
        if (receiver) return false;
        receiver = &use;
      } else {
        if (occurrence) return false;
        occurrence = &use;
      }
    }
    if (occurrence && receiver) {
      const auto call = references.ArgumentCall(*occurrence);
      if (!call || call != references.ArgumentCall(*receiver)) return false;
      // Replay a published selection after its enclosing Reference is inline.
      // The same original argument and receiver must still own both uses.
      const bool replay = merged.value < plan.logical_values.size() &&
          plan.logical_values[merged.value].has_value();
      if (!replay && !references.NeedsMemberArgument(graph, plan, *occurrence)) return false;
      std::uint64_t steps = 0;
      const auto same = references.ReceiverTransport(graph, plan, *receiver, &steps);
      budget.Step(steps);
      if (!same) return false;
    }
    const auto* use = occurrence ? occurrence : receiver;
    if (!use || !references.Contains(*use)) return false;
    argument = ArgumentUse::kOwned;
    return true;
  };
  for (const auto block_id : order) {
    budget.Step(); const auto& block = graph.blocks[block_id.value];
    if (graph.phases[block_id.value].phase == ExceptionPhase::kCatch) continue;
    std::optional<EdgeId> first, second;
    for (std::uint32_t i = 0; i < block.edge_count; ++i) {
      budget.Step(); const EdgeId edge{block.first_edge.value + i};
      if (graph.edges[edge.value].kind == FlowEdgeKind::kException) continue;
      if (!first) first = edge; else if (!second) second = edge; else { first.reset(); break; }
    }
    if (!first) continue;
    if (!second) {
      if (const auto input = inputs.SingleCopy(*first)) {
        const auto& use = graph.uses[input->value];
        const auto* merged = std::get_if<ValueId>(&use.owner);
        const auto operand = ResolveEvaluationOperand(plan, use.operand);
        const auto* value = std::get_if<ValueId>(&operand);
        if (!merged || !value) continue;
        const auto* producer = std::get_if<OpResult>(&graph.values[value->value].origin);
        const bool inline_operand = producer &&
            BeforeLogicalFusion(graph, plan, producer->op.value).kind == EvaluationKind::kPhiInput &&
            plan.operations[producer->op.value].consumer == input;
        if (!inline_operand && !HasForwardableSelectionValue(graph, plan, *value)) continue;
        const PhiPath leaf{*first, *value};
        const PathOwner path = inline_operand ? PathOwner{leaf} : PathOwner{PhiSnapshotPath{leaf}};
        if (accepts(block_id, read_path(path))) save_path(block_id, path);
      } else if (const auto* path = owned_path(*first); path && accepts(block_id, read_path(*path))) {
        block_paths[block_id.value] = *path;
      }
      continue;
    }
    const auto& phase = graph.phases[block_id.value];
    if (phase.phase != ExceptionPhase::kCommit || !phase.operation) continue;
    const auto branch = *phase.operation; const auto& op = graph.ops[branch.value];
    if (!std::holds_alternative<ValueBranch>(op.operation) || op.use_count != 1) continue;
    const auto* condition = std::get_if<ValueId>(&graph.uses[op.first_use.value].operand);
    const auto* predicate = condition ? std::get_if<OpResult>(&graph.values[condition->value].origin) : nullptr;
    // A branch edge straight into the join owns no block; it can only forward
    // an already available value, carried by that edge's own phi input.
    const auto arm_path = [&](EdgeId edge) -> std::optional<Path> {
      const auto input = inputs.SingleCopy(edge);
      if (!input) {
        const auto* path = owned_path(edge);
        return path ? std::optional{read_path(*path)} : std::nullopt;
      }
      const auto& use = graph.uses[input->value];
      const auto* merged = std::get_if<ValueId>(&use.owner);
      const auto operand = ResolveEvaluationOperand(plan, use.operand);
      const auto* value = std::get_if<ValueId>(&operand);
      if (!merged || !value || !HasForwardableSelectionValue(graph, plan, *value)) return {};
      // All direct edges into this phi share its original observation proof.
      if (!one_argument(*merged)) return {};
      return Path{*merged, std::nullopt, graph.edges[edge.value].target, edge, SelectionSnapshot{*value}};
    };
    const auto yes = arm_path(*first), no = arm_path(*second);
    if (!predicate || !yes || !no || yes->value != no->value || yes->join != no->join ||
        (yes->incoming && yes->incoming == no->incoming) || (yes->child && yes->child == no->child)) continue;
    if ((yes->child && regions[*yes->child].parent) || (no->child && regions[*no->child].parent)) continue;
    // Unique original edge ownership makes the leaf count a coverage proof.
    // Reconvergent paths cannot count the same phi occurrence twice or claim
    // an unrelated incoming edge merely because the cardinalities agree.
    if (!claimed_leaves.empty() && ((yes->incoming && claimed_leaves[yes->incoming->value]) ||
        (no->incoming && claimed_leaves[no->incoming->value]))) continue;
    const auto count = yes->leaves + no->leaves;
    const auto* phi = std::get_if<PhiDefinition>(&graph.values[yes->value.value].origin);
    const auto leaves = inputs.phi_input_counts[yes->value.value];
    if (!phi || phi->block != yes->join || count > leaves ||
        !graph.values[yes->value.value].domain.IsLanguage()) continue;
    SelectionRegion region{TreeLogical::kOr, predicate->op, branch, yes->value, *condition,
        no->operand, block_id, yes->tail, no->tail, yes->join, yes->incoming, no->incoming};
    region.consequent = yes->operand; region.complete_phi = count == leaves;
    if (region.complete_phi && !attached_prefixes.empty()) {
      const auto& prefix = attached_prefixes[region.merged.value];
      if (const auto* attached = prefix.region) {
        // The path proof cannot transfer an existing sub-prefix that belongs
        // to an individual arm. Keep the original family in that case.
        if (prefix.conflicting || attached->branch != branch || attached->header != region.header ||
            attached->join != region.join || !attached->complete_phi || !attached->arm_prefixes.empty()) continue;
        region.prefix_parent = attached->prefix_parent;
      }
    }
    budget.Array(region.conditions, 1); region.conditions[0] = {branch, true};
    // There is at most one region per block, and the checked leaf count
    // cannot exceed the original Phi's number of incoming observations.
    const SelectionPath closed{static_cast<std::uint32_t>(regions.size()),
        static_cast<std::uint32_t>(count)};
    // A phase-block index is dense. The much larger region rows are needed
    // only for discovered candidates. Child indices survive vector growth.
    if (regions.size() == regions.capacity()) {
      const auto old = regions.capacity();
      const auto wanted = old ? old + std::min(old, graph.blocks.size() - old) : 1;
      budget.Admit(wanted, sizeof(SelectionRegion)); regions.reserve(wanted);
      budget.Admit(regions.capacity() - wanted, sizeof(SelectionRegion));
      budget.Release(old * sizeof(SelectionRegion));
    }
    regions.push_back(std::move(region));
    if (!accepts(block_id, read_path(closed))) { regions.pop_back(); continue; }
    for (const auto* arm : {&*yes, &*no}) {
      if (arm->child) regions[*arm->child].parent = branch;
      else if (arm->incoming) {
        if (claimed_leaves.empty()) budget.Array(claimed_leaves, graph.edges.size());
        claimed_leaves[arm->incoming->value] = 1;
      }
    }
    save_path(block_id, closed);
  }
  // Retention below needs only the discovered regions. End the path search
  // before allocating its replacement branch index, while keeping its peak.
  const auto retire = [&]<class T>(std::vector<T>& column) {
    const auto bytes = column.capacity() * sizeof(T);
    std::vector<T>{}.swap(column);
    budget.Release(bytes);
  };
  retire(block_paths);
  retire(claimed_leaves);
  retire(argument_uses);
  retire(attached_prefixes);
  retire(order);
  // Flat discovery remains the compatibility path. Return closed nested
  // families, retaining partial children solely under their actual parent.
  if (regions.empty()) return regions;
  enum class Retention : std::uint8_t { kPending, kRetained, kCoveredCondition };
  std::vector<Retention> retention; budget.Array(retention, regions.size());
  std::vector<std::optional<std::size_t>> branch_indices; budget.Array(branch_indices, graph.ops.size());
  for (std::size_t i = 0; i < regions.size(); ++i) { budget.Step(); branch_indices[regions[i].branch.value] = i; }
  // Sharing a fallback can let a later test reach every phi edge, even
  // though the proved outer selection has an earlier test that bypasses it.
  // Keep that complete decision and its original evaluation order.
  for (const auto& candidate : candidates) {
    budget.Step(); if (!candidate.complete_phi) continue;
    for (const auto& condition : candidate.conditions) {
      budget.Step(); if (condition.branch == candidate.branch) continue;
      const auto index = branch_indices[condition.branch.value];
      if (index && !regions[*index].parent && regions[*index].merged == candidate.merged)
        retention[*index] = Retention::kCoveredCondition;
    }
  }
  for (std::size_t i = regions.size(); i-- > 0;) {
    budget.Step(); const auto& region = regions[i];
    if (region.parent) retention[i] = retention[*branch_indices[region.parent->value]];
    else if (retention[i] != Retention::kCoveredCondition && region.complete_phi &&
        (std::holds_alternative<SelectionChild>(region.right) ||
         std::holds_alternative<SelectionChild>(*region.consequent)))
      retention[i] = Retention::kRetained;
  }
  std::size_t count = 0;
  for (std::size_t i = 0; i < regions.size(); ++i) {
    budget.Step(); if (retention[i] != Retention::kRetained) continue;
    if (count != i) regions[count] = std::move(regions[i]);
    ++count;
  }
  regions.resize(count); return regions;
}
}  // namespace abcd::source
