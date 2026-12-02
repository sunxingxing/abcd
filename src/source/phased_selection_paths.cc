#include "phased_selection_paths.h"
#include "reference_arguments.h"
#include "evaluation_plan.h"
#include "evaluation_liveness.h"
#include "for_in_evaluation.h"
#include "for_of_evaluation.h"
#include "logical_evaluation.h"
#include "phase_predicate_prefix.h"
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
std::vector<SelectionRegion> NestedPhaseSelections(const ValueProgram& graph,
    const EvaluationPlan& plan, std::span<const SelectionRegion> candidates,
    std::span<const std::uint32_t> normal_incoming, std::span<const std::uint8_t> staged,
    std::span<const OpId> roots, const ReferenceArguments& references, TreeCheckBudget& budget) {
  RequireTree(staged.size() == graph.ops.size() && roots.size() == graph.ops.size() &&
      normal_incoming.size() == graph.blocks.size(),
      TreeStructureError::kOwnership);
  struct Path {
    ValueId value;
    std::optional<WorkBlockId> tail;  // absent for a bare branch edge into the join
    WorkBlockId join;
    std::optional<EdgeId> incoming;
    SelectionOperand operand;
    std::size_t leaves = 1;
    std::optional<std::size_t> child;
  };
  struct Visit { WorkBlockId block; std::uint32_t edge = 0; };
  enum class State : std::uint8_t { kUnseen, kActive, kDone };
  enum class ArgumentUse : std::uint8_t { kUnseen, kRejected, kOwned };
  struct PhiInputs {
    std::uint32_t leaves = 0;
    ArgumentUse argument = ArgumentUse::kUnseen;
    const SelectionRegion* attached_prefix = nullptr;
    bool conflicting_prefix = false;
  };
  std::vector<std::optional<Path>> paths;
  std::vector<std::optional<UseId>> inputs;
  std::vector<std::optional<OpId>> leaf_parents;
  std::vector<PhiInputs> phi_inputs;
  std::vector<State> color;
  std::vector<Visit> stack;
  std::vector<WorkBlockId> order;
  std::vector<std::optional<OpId>> prefix_owner;
  budget.Array(paths, graph.blocks.size()); budget.Array(color, graph.blocks.size());
  budget.Array(stack, graph.blocks.size()); budget.Array(order, graph.blocks.size());
  budget.Array(inputs, graph.edges.size()); budget.Array(phi_inputs, graph.values.size());
  budget.Array(leaf_parents, graph.edges.size());
  budget.Array(prefix_owner, graph.ops.size());
  for (const auto& region : candidates) {
    budget.Step();
    // A prefix attached to another Phi has an existing execution owner.
    // Only a completion of that same decision may replace it.
    if (region.prefix_parent) {
      auto& input = phi_inputs[region.merged.value];
      input.conflicting_prefix |= input.attached_prefix != nullptr;
      input.attached_prefix = &region;
    }
  }
  const auto prefixes = IndexPhasePredicatePrefixes(graph, plan, roots, budget,
      plan.phase_prefix_domain == PhasePrefixDomain::kSelection ? candidates : std::span<const SelectionRegion>{});
  for (std::size_t b = 0; b < prefixes.ranges.size(); ++b) {
    budget.Step(); const auto range = prefixes.ranges[b];
    for (std::size_t i = 0; i < range.count; ++i) {
      budget.Step(); prefix_owner[prefixes.operations[range.first + i].value] = OpId{static_cast<std::uint32_t>(b)};
    }
  }
  for (const auto& use : graph.uses) {
    budget.Step(); if (use.life != ValueLife::kLive) continue;
    if (const auto* value = std::get_if<ValueId>(&use.owner)) ++phi_inputs[value->value].leaves;
  }
  for (const auto& bundle : plan.phis->bundles) {
    budget.Step(); const auto* edge = std::get_if<EdgeId>(&bundle.incoming);
    if (edge && bundle.expression_input && bundle.schedule.steps.size() == 1 && !bundle.schedule.temporaries)
      inputs[edge->value] = bundle.expression_input;
  }
  std::size_t ordered = 0;
  for (std::size_t start = 0; start < graph.blocks.size(); ++start) {
    budget.Step(); if (color[start] != State::kUnseen) continue;
    std::size_t depth = 1; stack[0] = {WorkBlockId{static_cast<std::uint32_t>(start)}}; color[start] = State::kActive;
    while (depth) {
      budget.Step(); auto& visit = stack[depth - 1]; const auto& block = graph.blocks[visit.block.value];
      if (visit.edge == block.edge_count) { color[visit.block.value] = State::kDone; order[ordered++] = visit.block; --depth; continue; }
      const auto& edge = graph.edges[block.first_edge.value + visit.edge++];
      if (edge.kind == FlowEdgeKind::kException || color[edge.target.value] != State::kUnseen) continue;
      color[edge.target.value] = State::kActive; stack[depth++] = {edge.target};
    }
  }
  std::vector<SelectionRegion> regions;
  const auto owned_path = [&](EdgeId edge) -> std::optional<Path> {
    const auto target = graph.edges[edge.value].target;
    // Covering all phi inputs proves the join's values, not execution of
    // the deciding predicate. Another entry into an arm can bypass it.
    // Shared-arm discovery accounts for those entries as a single decision.
    if (normal_incoming[target.value] != 1) return {};
    return paths[target.value];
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
      if (child && (roots[id.value] == *child || prefix_owner[roots[id.value].value] == child)) continue;
      if (result && roots[id.value] == result->op &&
          BeforeLogicalFusion(graph, plan, result->op.value).kind == EvaluationKind::kPhiInput) continue;
      return false;
    }
    return true;
  };
  const auto one_argument = [&](ValueId merged) {
    auto& argument = phi_inputs[merged.value].argument;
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
      if (!references.NeedsMemberArgument(graph, plan, *occurrence) ||
          references.ArgumentCall(*occurrence) != references.ArgumentCall(*receiver)) return false;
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
      std::optional<Path> path;
      if (inputs[first->value]) {
        const auto& use = graph.uses[inputs[first->value]->value];
        const auto* merged = std::get_if<ValueId>(&use.owner);
        const auto operand = ResolveEvaluationOperand(plan, use.operand);
        const auto* value = std::get_if<ValueId>(&operand);
        if (!merged || !value) continue;
        const auto* producer = std::get_if<OpResult>(&graph.values[value->value].origin);
        SelectionOperand selected = SelectionSnapshot{*value};
        if (producer && BeforeLogicalFusion(graph, plan, producer->op.value).kind == EvaluationKind::kPhiInput &&
            plan.operations[producer->op.value].consumer == inputs[first->value]) selected = *value;
        else if (!HasRetainedEvaluationValue(graph, plan, *value)) continue;
        path = Path{*merged, block_id, graph.edges[first->value].target, first, selected};
      } else path = owned_path(*first);
      if (path && accepts(block_id, *path)) paths[block_id.value] = std::move(path);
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
      if (!inputs[edge.value]) return owned_path(edge);
      const auto& use = graph.uses[inputs[edge.value]->value];
      const auto* merged = std::get_if<ValueId>(&use.owner);
      const auto operand = ResolveEvaluationOperand(plan, use.operand);
      const auto* value = std::get_if<ValueId>(&operand);
      if (!merged || !value || !HasRetainedEvaluationValue(graph, plan, *value)) return {};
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
    if ((yes->incoming && leaf_parents[yes->incoming->value]) ||
        (no->incoming && leaf_parents[no->incoming->value])) continue;
    const auto count = yes->leaves + no->leaves;
    const auto* phi = std::get_if<PhiDefinition>(&graph.values[yes->value.value].origin);
    const auto leaves = phi_inputs[yes->value.value].leaves;
    if (!phi || phi->block != yes->join || count > leaves ||
        !graph.values[yes->value.value].domain.IsLanguage()) continue;
    SelectionRegion region{TreeLogical::kOr, predicate->op, branch, yes->value, *condition,
        no->operand, block_id, yes->tail, no->tail, yes->join, yes->incoming, no->incoming};
    region.consequent = yes->operand; region.complete_phi = count == leaves;
    if (region.complete_phi) {
      const auto& input = phi_inputs[region.merged.value];
      if (const auto* attached = input.attached_prefix) {
        // The path proof cannot transfer an existing sub-prefix that belongs
        // to an individual arm. Keep the original family in that case.
        if (input.conflicting_prefix || attached->branch != branch || attached->header != region.header ||
            attached->join != region.join || !attached->complete_phi || !attached->arm_prefixes.empty()) continue;
        region.prefix_parent = attached->prefix_parent;
      }
    }
    budget.Array(region.conditions, 1); region.conditions[0] = {branch, true};
    const Path closed{yes->value, block_id, yes->join, {}, SelectionChild{branch}, count, regions.size()};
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
    if (!accepts(block_id, closed)) { regions.pop_back(); continue; }
    for (const auto* arm : {&*yes, &*no}) {
      if (arm->child) regions[*arm->child].parent = branch;
      else if (arm->incoming) leaf_parents[arm->incoming->value] = branch;
    }
    paths[block_id.value] = closed;
  }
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
