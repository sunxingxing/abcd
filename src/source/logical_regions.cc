// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "../analysis/value_operation.h"
#include "assignment_values.h"
#include "constructor_event_view.h"
#include "evaluation_aliases.h"
#include "forward_control.h"
#include "selection_construction.h"
#include "selection_arm_coverage.h"
#include "literal_arm_view.h"
#include "literal_field_forest.h"
#include "reference_arguments.h"
#include "recovery_scratch.h"
#include "logical_regions.h"
#include "evaluation_plan.h"
#include "evaluation_liveness.h"
#include "logical_evaluation.h"
#include "tree_checks.h"
#include "module_evaluation.h"
#include "phi_copy_checks.h"
#include "cell_evaluation.h"

#include <array>
#include <algorithm>
#include <iterator>

namespace abcd::source {
std::optional<analysis::OpId> SelectionArmProducer(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, const SelectionOperand& operand) {
  if (const auto* assignment = std::get_if<SelectionAssignment>(&operand))
    return AssignmentProducer(evaluation, assignment->input);
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  const auto* origin = value ? std::get_if<analysis::OpResult>(&graph.values[value->value].origin) : nullptr;
  return origin ? std::optional{origin->op} : std::nullopt;
}
namespace {
using namespace analysis;
struct BlockSummary {
  std::optional<OpId> last;
  std::optional<OpId> previous;
  std::optional<ValueId> phi;
  bool multiple_phis = false;
  bool empty = true;
};
struct PhiInputs {
  std::array<UseId, 2> uses{};
  unsigned count = 0;
};
struct Arm {
  std::optional<WorkBlockId> block;
  EdgeId incoming;
  std::optional<ControlId> prefix;
};
std::vector<ControlId> ArmTails(const ControlPlan& control) {
  enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
  PhaseArena scratch;
  std::vector<ControlId> tails;
  std::pmr::vector<ControlId> path{&scratch};
  std::pmr::vector<Visit> state{&scratch};
  tails.resize(control.nodes.size()); path.resize(control.nodes.size());
  state.resize(control.nodes.size());
  for (std::size_t i = 0; i < control.nodes.size(); ++i) {
    if (state[i] != Visit::kUnseen) continue;
    auto current = ControlId{static_cast<std::uint32_t>(i)}; std::size_t size = 0;
    while (state[current.value] == Visit::kUnseen) {
      state[current.value] = Visit::kActive; path[size++] = current;
      const auto next = control.nodes[current.value].next;
      if (!next) { tails[current.value] = current; state[current.value] = Visit::kDone; --size; break; }
      if (next->value >= control.nodes.size()) return {};
      current = *next;
    }
    if (state[current.value] != Visit::kDone) return {};
    while (size) {
      const auto id = path[--size];
      tails[id.value] = tails[current.value]; state[id.value] = Visit::kDone;
    }
  }
  return tails;
}
bool SameValue(const ValueOperand& operand, ValueId expected) {
  const auto* value = std::get_if<ValueId>(&operand);
  return value && *value == expected;
}
bool Pure(const ValueOp& op) {
  return op.normal == LanguageEffect::kNone && op.before_throw == LanguageEffect::kNone &&
      op.exceptional == ExceptionalCompletion::kImpossible;
}
bool SelectionContinuation(const ControlPlan& control, const ControlNode& node) {
  // The contracted region resumes at the original join. A label whose body
  // starts there is a lexical boundary, with no operation between the two.
  return std::holds_alternative<std::monostate>(node.synthetic) ||
      (control.forward_regions && control.forward_regions->value_regions &&
       std::holds_alternative<RegionControl>(node.synthetic));
}
bool DiscoversCandidates(ConstructionArmDiscovery mode) {
  return mode == ConstructionArmDiscovery::kCandidates || mode == ConstructionArmDiscovery::kPendingReferences;
}
bool SelectionPrefixAvailable(const EvaluationPlan& plan, OpId branch, ConstructionArmDiscovery mode) {
  // Discovery can propose an expression prefix. Published coverage must
  // still leave a statement-owned selection in its original control region.
  return DiscoversCandidates(mode) ||
      plan.operations[branch.value].kind == EvaluationKind::kLogicalValue;
}
bool OwnedGuard(const ValueProgram& graph, const EvaluationPlan& evaluation,
    const ModuleEvaluationIndex& modules, std::size_t id) {
  // The common initialization proof discharges the guard, not the cell read.
  // Fresh evaluation verification checks both that fact and its anchor; no
  // extra consumer or event is introduced by conditional expression syntax.
  if (evaluation.cells && IsInitializedCellGuard(graph, *evaluation.cells,
      OpId{static_cast<std::uint32_t>(id)})) return true;
  // This classification carries the original receiver proof. A discharged
  // initialized check has no action in either a derived constructor or an
  // arrow reading its preserved cell. A real throwing native read has its own
  // protocol action; it is not a kReceiverGuard placement.
  if (evaluation.operations[id].kind == EvaluationKind::kReceiverGuard) {
    const auto* check = std::get_if<ValueSuperCheck>(&graph.ops[id].operation);
    return check && check->kind == SuperCheckKind::kRequireInitialized;
  }
  // The checked pair keeps its throwing guard at the read's expression
  // occurrence, including the assignment that initializes a predicate
  // snapshot. Later observations of the snapshot do not repeat the guard.
  if (modules.peers.empty() || !modules.peers[id] ||
      evaluation.operations[id].kind != EvaluationKind::kModuleGuard ||
      !analysis::IsValueOperation<ValueGuard>(graph.ops[id].operation)) return false;
  const auto read = modules.peers[id]->value;
  const auto kind = evaluation.operations[read].kind;
  return graph.ops[read].block == graph.ops[id].block &&
      (kind == EvaluationKind::kInline || kind == EvaluationKind::kPhiInput ||
       kind == EvaluationKind::kPredicateSnapshot);
}
// The ControlPlan owns single-entry region membership. This structural summary
// locates an arm's terminal; expression discovery separately closes its prefix.
std::optional<Arm> ReadArm(const ValueProgram& graph, const ControlPlan& control,
    const std::optional<ControlId>& id, WorkBlockId join, EdgeId entry, std::span<const ControlId> tails) {
  if (!id) {
    if (graph.edges[entry.value].target == join) return Arm{{}, entry};
    return {};
  }
  if (graph.edges[entry.value].target != control.nodes[id->value].block) return {};
  const auto tail = tails[id->value]; const auto& node = control.nodes[tail.value];
  if (node.next || node.arms || !std::holds_alternative<std::monostate>(node.synthetic)) return {};
  const auto& block = graph.blocks[node.block.value];
  if (block.edge_count != 1 ||
      graph.edges[block.first_edge.value].target != join) return {};
  return Arm{node.block, block.first_edge, tail != *id ? id : std::nullopt};
}
}  // namespace
std::vector<SelectionRegion> FindLogicalRegions(const ValueProgram& graph, const ControlPlan& control) {
  std::vector<SelectionRegion> result;
  if (!graph.phases.empty() || control.view != ControlViewKind::kNormal ||
      graph.revision != control.revision || graph.cfg_revision != control.cfg_revision) return result;
  const auto tails = ArmTails(control); if (tails.empty()) return result;
  PhaseArena scratch;
  std::pmr::vector<BlockSummary> blocks{&scratch};
  std::pmr::vector<PhiInputs> phis{&scratch};
  std::pmr::vector<unsigned> use_counts{&scratch};
  blocks.resize(graph.blocks.size()); phis.resize(graph.values.size());
  use_counts.resize(graph.values.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (op.life != ValueLife::kLive) continue;
    auto& block = blocks[op.block.value];
    block.previous = block.last; block.last = OpId{static_cast<std::uint32_t>(i)};
    if ((!analysis::IsValueOperation<ValueNop>(op.operation) &&
         !analysis::IsValueOperation<ValueJump>(op.operation)) || !Pure(op)) block.empty = false;
  }
  for (std::size_t i = 0; i < graph.values.size(); ++i) {
    const auto& value = graph.values[i];
    if (value.life != ValueLife::kLive) continue;
    if (const auto* phi = std::get_if<PhiDefinition>(&value.origin)) {
      auto& block = blocks[phi->block.value];
      if (block.phi) block.multiple_phis = true;
      else block.phi = ValueId{static_cast<std::uint32_t>(i)};
    }
  }
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    const auto& use = graph.uses[i];
    if (use.life != ValueLife::kLive) continue;
    if (const auto* value = std::get_if<ValueId>(&use.operand)) {
      // Saturation suffices: only single-use predicate ownership matters here.
      auto& count = use_counts[value->value]; if (count < 2) ++count;
    }
    if (const auto* owner = std::get_if<ValueId>(&use.owner)) {
      auto& inputs = phis[owner->value];
      if (inputs.count < inputs.uses.size()) inputs.uses[inputs.count] = UseId{static_cast<std::uint32_t>(i)};
      if (inputs.count <= inputs.uses.size()) ++inputs.count;
    }
  }
  for (const auto& node : control.nodes) {
    if (node.decision || !node.arms || !node.next || !std::holds_alternative<std::monostate>(node.synthetic)) continue;
    const auto& header = graph.blocks[node.block.value];
    const auto& summary = blocks[node.block.value];
    if (header.edge_count != 2 || !summary.last || !summary.previous) continue;
    const auto branch_id = *summary.last, boolean_id = *summary.previous;
    const auto& branch_op = graph.ops[branch_id.value];
    const auto& boolean_op = graph.ops[boolean_id.value];
    const auto* branch = std::get_if<ValueBranch>(&branch_op.operation);
    const auto* boolean = std::get_if<ValueUnary>(&boolean_op.operation);
    // es2abc tests the left value with ISTRUE or with ISFALSE and the
    // opposite jump; both are the same pure truth test of one input.
    if (!branch || !boolean || (boolean->op != UnaryOperator::kToBoolean && boolean->op != UnaryOperator::kLogicalNot) ||
        !Pure(branch_op) || !Pure(boolean_op) || !boolean_op.result ||
        branch_op.use_count != 1 || boolean_op.use_count != 1 ||
        use_counts[boolean_op.result->value] != 1 ||
        !SameValue(graph.uses[branch_op.first_use.value].operand, *boolean_op.result)) continue;
    const bool negated = boolean->op == UnaryOperator::kLogicalNot;
    if (branch->predicate != UnaryOperator::kTrueOrNonzeroNumber && branch->predicate != UnaryOperator::kFalseOrZero) continue;
    // Taken exactly when the LEFT input is truthy.
    const bool taken_truthy = (branch->predicate == UnaryOperator::kTrueOrNonzeroNumber) != negated;
    const auto* left = std::get_if<ValueId>(&graph.uses[boolean_op.first_use.value].operand);
    if (!left || !graph.values[left->value].domain.IsLanguage()) continue;
    const auto& join_node = control.nodes[node.next->value];
    if (!SelectionContinuation(control, join_node)) continue;
    const auto join = join_node.block;
    const auto& merged = blocks[join.value];
    if (!merged.phi || merged.multiple_phis || phis[merged.phi->value].count != 2 ||
        !graph.values[merged.phi->value].domain.IsLanguage()) continue;
    const auto taken = ReadArm(graph, control, node.arms->taken, join, header.first_edge, tails);
    const auto fallthrough = ReadArm(graph, control, node.arms->fallthrough, join, {header.first_edge.value + 1}, tails);
    if (!taken || !fallthrough) continue;
    const std::array<Arm, 2> arms{*taken, *fallthrough};
    for (unsigned keep = 0; keep < arms.size(); ++keep) {
      const auto& retained = arms[keep]; const auto& evaluated = arms[1 - keep];
      if (retained.prefix || (retained.block && (!blocks[retained.block->value].empty || blocks[retained.block->value].phi)) ||
          !evaluated.block || (blocks[evaluated.block->value].phi && !evaluated.prefix)) continue;
      const OperandUse* keep_use = nullptr; const OperandUse* evaluate_use = nullptr;
      for (const auto id : phis[merged.phi->value].uses) {
        const auto& use = graph.uses[id.value];
        if (!use.incoming) continue;
        const auto* edge = std::get_if<EdgeId>(&*use.incoming);
        if (!edge) continue;
        if (*edge == retained.incoming) keep_use = &use;
        if (*edge == evaluated.incoming) evaluate_use = &use;
      }
      if (!keep_use || !evaluate_use || !SameValue(keep_use->operand, *left)) continue;
      const bool keep_truthy = keep == 0 ? taken_truthy : !taken_truthy;
      result.push_back({keep_truthy ? TreeLogical::kOr : TreeLogical::kAnd,
          boolean_id, branch_id, *merged.phi, *left, SelectionLeaf(evaluate_use->operand),
          node.block, retained.block, *evaluated.block, join, retained.incoming, evaluated.incoming});
      result.back().evaluate_path = evaluated.prefix;
      // The existing verified ToBoolean/decision contract supplies meaning,
      // not an additional recovery admission or a native result alias.
      const std::initializer_list<SelectionPureTest> tests{
          {boolean_id,{TruthDomains::All(),negated?TruthDomains::Truthy().Complement():TruthDomains::Truthy(),PureTruthOutcome::kBoolean}},
          {branch_id,{TruthDomains::All(),taken_truthy?TruthDomains::Truthy():TruthDomains::Truthy().Complement(),PureTruthOutcome::kDecision}}};
      result.back().tests.resize(tests.size());
      std::copy(tests.begin(),tests.end(),result.back().tests.begin());
      break;
    }
  }
  return result;
}
// Independent two-arm selection. Both arms must be single, exclusively owned
// evaluation subtrees. No arm effects are made unconditional by this projection.
namespace {
// Seed only an unresolved member Reference's argument tree. The original
// placement view also lets independent verification reconstruct these seeds
// after the interval proof has moved the callee. No names/owners are allocated.

std::vector<SelectionRegion> FindConditionalExpressions(const ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, const ModuleEvaluationIndex& modules, std::span<const JointSelectionUse> joints, ConstructionArmDiscovery construction_mode,
    std::optional<MethodOrder>& availability, std::vector<DiscardedSelection>* discarded_selections) {
  std::vector<SelectionRegion> result;
  PhaseArena scratch;
  std::pmr::vector<const ConstructionSelection*> published{&scratch};
  if (construction_mode == ConstructionArmDiscovery::kPublished && !evaluation.construction_selections.empty()) {
    RequireTree(evaluation.logical_values.size() == graph.values.size() &&
        (evaluation.logical_objects.empty() || evaluation.logical_objects.size() == graph.ops.size()), TreeStructureError::kOwnership);
    published.resize(graph.ops.size());
    for (const auto& selection : evaluation.construction_selections) {
      const auto* first = ConstructionInput(selection.arms.front());
      const auto* last = ConstructionInput(selection.arms.back());
      RequireTree(selection.branch.value < graph.ops.size() && !published[selection.branch.value] && first,
          TreeStructureError::kOwnership);
      if (last) RequireTree(first->entry != last->entry, TreeStructureError::kOwnership);
      published[selection.branch.value] = &selection;
    }
  }
  const ReferenceArguments references(scratch, graph, evaluation);
  std::optional<LiteralArmIndex> literal_arms;
  std::optional<SelectionArmCoverage> expression_arms;
  const auto expression_coverage = [&]() -> SelectionArmCoverage& {
    if (!expression_arms) expression_arms.emplace(graph, evaluation, std::span<const SelectionRegion>{},
        modules, availability);
    return *expression_arms;
  };
  std::optional<ConstructorEventView> constructors;

  const auto literal_ends = evaluation.literals ? IndexPhiLiteralEnds(graph, *evaluation.literals) :
      std::vector<std::optional<OpId>>{};
  std::pmr::vector<std::optional<ValueId>> phis{&scratch};
  std::pmr::vector<std::uint8_t> multiple{&scratch};
  std::pmr::vector<std::size_t> inputs{&scratch}, incoming{&scratch};
  std::pmr::vector<std::optional<UseId>> edge_inputs{&scratch};
  enum class ArgumentScope : std::uint8_t { kUnknown, kVisiting, kArgument, kOutside };
  struct UniqueUse {
    std::optional<UseId> use;
    bool multiple = false;
    bool joint_result = false;
    ArgumentScope argument = ArgumentScope::kUnknown;
  };
  std::pmr::vector<UniqueUse> value_uses{&scratch};
  phis.resize(graph.blocks.size()); multiple.resize(graph.blocks.size());
  incoming.resize(graph.blocks.size());
  inputs.resize(graph.values.size()); edge_inputs.resize(graph.edges.size());
  value_uses.resize(graph.values.size());
  for (const auto& edge : graph.edges) { ++incoming[edge.target.value]; }
  for (std::size_t i = 0; i < graph.values.size(); ++i) {
    const auto& value = graph.values[i];
    if (value.life != ValueLife::kLive) continue;
    if (const auto* phi = std::get_if<PhiDefinition>(&value.origin)) {
      if (phis[phi->block.value]) multiple[phi->block.value] = 1;
      else phis[phi->block.value] = ValueId{static_cast<std::uint32_t>(i)};
    }
  }
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    const auto& use = graph.uses[i];
    if (use.life != ValueLife::kLive) continue;
    // The store owns the RHS. Keep all original incoming phi edges below,
    // but its projected result is not another observation of that RHS.
    const bool assignment_result = i < evaluation.assignment_values.size() && evaluation.assignment_values[i];
    if (const auto* value = std::get_if<ValueId>(&use.operand);
        value && !assignment_result && !references.ReceiverTransport(graph, evaluation, use)) {
      auto& used = value_uses[value->value];
      if (used.use) used.multiple = true;
      else used.use = UseId{static_cast<std::uint32_t>(i)};
    }
    if (const auto* value = std::get_if<ValueId>(&use.owner)) {
      ++inputs[value->value];
      const auto* phi = std::get_if<PhiDefinition>(&graph.values[value->value].origin);
      const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
      if (phi && edge && !multiple[phi->block.value]) edge_inputs[edge->value] = UseId{static_cast<std::uint32_t>(i)};
    }
  }
  std::pmr::vector<std::optional<std::size_t>> joint_values{&scratch}; if(!joints.empty())joint_values.resize(graph.values.size());
  for (std::size_t i=0;i<joints.size();++i) {
    const auto& joint=joints[i];
    auto& observation = value_uses[joint.value.value];
    observation.use = joint.keep;
    observation.multiple = false;
    joint_values[joint.value.value] = i;
    // The proved keep edge also identifies the containing selection. Its
    // exact downstream operand can consume a bare arm. Use the occurrence
    // in discovery and replay even when final placement changes the owner.
    if (!joint.snapshot) {
      if (const auto* result = std::get_if<ValueId>(&graph.uses[joint.keep.value].owner))
        value_uses[result->value].joint_result = true;
    }
  }
  std::vector<std::optional<OpId>> predicate_roots, candidate_roots;
  const bool staged_fields = evaluation.literals && !evaluation.literals->staged.empty();
  // A plain conditional may need neither ancestry index. Build each view
  // once, on its first query, using this discovery's immutable placements.
  const auto predicate_root = [&](OpId id) {
    if (predicate_roots.empty()) predicate_roots = IndexSelectionRoots(graph, evaluation);
    return predicate_roots[id.value];
  };
  const auto candidate_root = [&](OpId id) {
    if (candidate_roots.empty())
      candidate_roots = IndexSelectionRoots(graph, evaluation, PredicateCopies::kRetained,
          staged_fields ? SelectionRoots::kCandidateInitializer : SelectionRoots::kCandidateExpression, modules.peers);
    return candidate_roots[id.value];
  };
  const auto argument_prefix_in = [&](OpId operation, OpId branch) {
    return evaluation.argument_prefixes.Owns(operation) && candidate_root(operation) == branch;
  };
  const auto expression_root = [&](OpId operation) -> std::optional<OpId> {
    const auto root = candidate_root(operation);
    return root && !IsStagedLiteral(evaluation.literals ? &*evaluation.literals : nullptr, *root)
        ? root : std::nullopt;
  };
  struct CalleeOwners { std::optional<OpId> call; bool multiple = false; };
  std::pmr::vector<CalleeOwners> callee_owners{&scratch};
  std::pmr::vector<OpId> pending_references{&scratch};
  if (construction_mode == ConstructionArmDiscovery::kPendingReferences) {
    callee_owners.resize(graph.ops.size());
    pending_references.resize(graph.ops.size());
    pending_references.clear();
    for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
      const OpId call{i};
      const auto read = MemberProperty(graph, evaluation, call);
      if (!read) continue;
      auto& owner = callee_owners[read->value];
      if (owner.call) owner.multiple = true;
      else owner.call = call;
    }
  }
  const auto pending_callee = [&](OpId id) {
    if (callee_owners.empty()) return false;
    const auto& placement = evaluation.operations[id.value];
    if (placement.kind != EvaluationKind::kRoot ||
        placement.temporary != TemporaryReason::kCrossRegionValue) return false;
    const auto& owner = callee_owners[id.value];
    // Discover the containing decision while its nested Reference is open.
    // Published discovery still requires the exact callee to be inline.
    if (!owner.call || owner.multiple) return false;
    RequireTree(pending_references.size() < pending_references.capacity(), TreeStructureError::kOwnership);
    pending_references.push_back(*owner.call);
    return true;
  };
  const auto named_staged_field = [&](OpId field, OperandRole role) {
    return role == OperandRole::kStoredValue &&
        analysis::IsValueOperation<ValueOwnWrite>(graph.ops[field.value].operation) &&
        IsStagedLiteral(evaluation.literals ? &*evaluation.literals : nullptr, field);
  };
  // A downstream use can become a saved reference after discovery. Replay
  // the exact unique operand even when the candidate root has changed.
  // The domain verifier still checks every event and the original interval.
  const auto published_consumer = [&](ValueId value, OpId branch) {
    const auto& used = value_uses[value.value];
    const auto& placed = evaluation.operations[branch.value];
    return construction_mode == ConstructionArmDiscovery::kPublished &&
        !evaluation.logical_values.empty() && evaluation.logical_values[value.value] == branch &&
        used.use && !used.multiple && placed.kind == EvaluationKind::kLogicalValue &&
        placed.consumer == used.use;
  };
  // The sole branch consumer owns the selected value regardless of whether
  // the condition is a statement or an enclosing expression's predicate.
  // Regional-prefix and consumer proofs retain the original effect order;
  // an open member Reference is not a second use of this selected value.
  const auto expression_owned = [&](ValueId value, OpId branch) {
    const auto& used = value_uses[value.value];
    if (used.multiple || !used.use) return false;
    if (used.joint_result) return true;
    if (published_consumer(value, branch)) return true;
    const auto& sole = graph.uses[used.use->value];
    if (SelectedArrayInput(evaluation, *used.use) == value || references.Contains(sole)) return true;
    const auto* decider = std::get_if<OpId>(&sole.owner);
    if (!decider) return false;
    const auto& consumer = graph.ops[decider->value];
    // An initializer field consumes its value as an expression, including a
    // retained arm that reaches the join directly. The shared selection
    // planner still proves the two original values, all effects and placement.
    if (sole.role == OperandRole::kStoredValue && IsReceiverField(graph, consumer, evaluation.aliases))
      return true;
    // A staged construction can supply an expression slot on a bare arm.
    // Its selection is provisional until the aggregate owns the complete
    // key/value/definition interval and both original incoming edges.
    if (NativeStagedFieldOperand(graph, evaluation, *decider, sole.role)) return true;
    const bool named_field = named_staged_field(*decider, sole.role);
    // The same operand ownership can end at a predicate or at the value
    // produced by an enclosing arm, or feed a private initializer through
    // an eager expression. The enclosing domain proves the original effects
    // and edges. A base read does not own the field's computation.
    const auto root = named_field ? std::optional(*decider) : candidate_root(*decider);
    if (!named_field) {
      if (!root || !IsStagedLiteral(evaluation.literals ? &*evaluation.literals : nullptr, *root))
        return root.has_value();
      const auto shape = DescribeEvaluation(consumer.operation);
      if (*root == *decider || !shape || sole.role == OperandRole::kReceiver ||
          shape->NeedsSnapshot(evaluation, *decider, sole.role)) return false;
    }
    const auto& field = graph.ops[root->value];
    const auto& base = graph.uses[field.first_use.value];
    const auto operand = ResolveEvaluationOperand(evaluation, base.operand);
    const auto* allocation = std::get_if<ValueId>(&operand);
    const auto* origin = allocation ? std::get_if<OpResult>(&graph.values[allocation->value].origin) : nullptr;
    if (base.role != OperandRole::kBase || !origin || origin->commit) return false;
    if (named_field) {
      const auto& objects = evaluation.literals->objects;
      const auto object = std::ranges::lower_bound(objects, origin->op, {}, &ObjectInit::allocation);
      // Discover the field's operand before selecting the whole construction.
      // A child with ordinary named definitions can belong to a parent's
      // native initializer. The complete interval still proves that ownership.
      if (object == objects.end() || object->allocation != origin->op) return false;
    }
    const auto& storage = graph.ops[origin->op.value];
    const auto& at = graph.ops[branch.value];
    // A value selected before construction can retain its independent phi
    // declaration. An in-progress native field has no such statement owner.
    if (storage.block == at.block)
      return storage.exceptional != ExceptionalCompletion::kAlwaysThrow && storage.order < at.order;
    const auto& dominators = NormalSelectionDominators(graph, availability);
    return ValueAvailableAt(graph, dominators, *allocation, at.block, at.order);
  };
  const auto staged_field_result = [&](ValueId value, OpId branch) {
    if (!staged_fields) return false;
    const auto& used = value_uses[value.value];
    if (!used.use || used.multiple) return false;
    const auto& occurrence = graph.uses[used.use->value];
    const auto* field = std::get_if<OpId>(&occurrence.owner);
    return field && (NativeStagedFieldOperand(graph, evaluation, *field, occurrence.role) ||
        named_staged_field(*field, occurrence.role)) && expression_owned(value, branch);
  };
  // A retained operand can belong to a later arm result even before fusion.
  // Extend the existing roots only on demand, using the original unique uses.
  // The query proposes ownership; Domain still checks original effect order.
  enum class SuffixVisit : std::uint8_t { kUnseen, kActive, kDone };
  struct SuffixRoot { SuffixVisit visit{}; std::optional<OpId> root; };
  std::pmr::vector<SuffixRoot> suffix_roots{&scratch};
  auto& suffix_scratch = scratch;
  std::pmr::vector<OpId> suffix_path(&suffix_scratch);
  const auto eager_suffix_root = [&](OpId at) -> std::optional<OpId> {
    if (const auto root = expression_root(at)) return root;
    if (suffix_roots.empty()) suffix_roots.resize(graph.ops.size());
    std::optional<OpId> root;
    while (true) {
      if (const auto found = expression_root(at)) { root = found; break; }
      auto& suffix = suffix_roots[at.value];
      if (suffix.visit == SuffixVisit::kDone) { root = suffix.root; break; }
      if (suffix.visit == SuffixVisit::kActive) break;
      suffix.visit = SuffixVisit::kActive;
      suffix_path.push_back(at);
      const auto& op = graph.ops[at.value];
      const auto placement = BeforeLogicalFusion(graph, evaluation, at.value);
      if (!op.result || (placement.kind != EvaluationKind::kInline &&
          !(placement.kind == EvaluationKind::kRoot && placement.temporary == TemporaryReason::kCrossRegionValue))) break;
      // A checked receiver can feed both the property and the call. Its
      // verified inline occurrence identifies the actual expression parent.
      if (placement.kind == EvaluationKind::kInline && placement.consumer) {
        if (const auto* consumer = std::get_if<OpId>(&graph.uses[placement.consumer->value].owner)) {
          at = *consumer;
          continue;
        }
      }
      const auto value = ResolveEvaluationValue(evaluation, *op.result);
      const auto& uses = value_uses[value.value];
      if (!uses.use || uses.multiple) break;
      const auto* owner = std::get_if<OpId>(&graph.uses[uses.use->value].owner);
      if (!owner) break;
      at = *owner;
    }
    for (const auto op : suffix_path) { suffix_roots[op.value] = {SuffixVisit::kDone, root}; }
    suffix_path.clear();
    return root;
  };
  const auto retained = [&](std::optional<WorkBlockId> block, const ValueOperand& input) {
    const auto* value = std::get_if<ValueId>(&input);
    if (!value || !graph.values[value->value].domain.IsLanguage()) return false;
    const auto& origin = graph.values[value->value].origin;
    if (const auto* producer = std::get_if<OpResult>(&origin)) {
      if (graph.ops[producer->op.value].block == block) return false;
      // Rediscover the original keep arm after a complete construction has
      // moved into its logical test. SelectionTruth and the literal interval
      // still check the exact test, edge and lifetime before using this leaf.
      if (!evaluation.logical_objects.empty() && evaluation.logical_objects[producer->op.value] &&
          evaluation.operations[producer->op.value].kind == EvaluationKind::kLogicalLeft)
        return true;
    }
    return HasRetainedEvaluationValue(graph, evaluation, *value);
  };
  const auto logical_left = [&](OpId operation, OpId test) {
    return evaluation.operations[operation.value] ==
        OpEvaluation{EvaluationKind::kLogicalLeft, graph.ops[test.value].first_use, {}};
  };
  enum class ArmPart { kWhole, kContinuation };
  const auto closed = [&](std::optional<WorkBlockId> block, const ValueOperand& input,
                          std::optional<UseId> occurrence, EdgeId entry,
                          std::span<const SelectionCondition> shared, ArmPart part, bool keeps_logical_left = false) {
    const auto assignment = occurrence ? AssignmentProducer(evaluation, *occurrence) : std::nullopt;
    if (!assignment && (keeps_logical_left || retained(block, input))) {
      // The original input is already available on this edge. Forwarding
      // may neither hide an arm effect nor replay the tested producer.
      if (!block) return true;
      const auto& range = graph.blocks[block->value];
      for (std::uint32_t i = 0; i < range.op_count; ++i) {
        const auto& op = graph.ops[range.first_op.value + i];
        if (op.life == ValueLife::kLive &&
            (!analysis::IsValueOperation<ValueJump>(op.operation) || !Pure(op))) return false;
      }
      return true;
    }
    const auto* value = std::get_if<ValueId>(&input);
    const auto* producer = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    const auto selected = assignment ? assignment : producer ? std::optional{producer->op} : std::nullopt;
    // A phi producer may own literal definitions through its operand forest.
    // Prove the whole original arm, independently of block layout. PhiTails
    // separately proves the original result occurrence and exit.
    if (selected && part == ArmPart::kWhole && evaluation.operations[selected->value].kind == EvaluationKind::kPhiInput) {
      auto& coverage = expression_coverage();
      if (coverage.Covers(entry, *selected, shared)) return true;
    }
    if (!block || !selected || graph.ops[selected->value].block != *block ||
        evaluation.operations[selected->value].kind != EvaluationKind::kPhiInput) return false;
    const auto literal = literal_ends.empty() ? std::nullopt : literal_ends[selected->value];
    const auto& range = graph.blocks[block->value];
    bool covered = true;
    for (std::uint32_t i = 0; i < range.op_count; ++i) {
      const auto id = range.first_op.value + i; const auto& op = graph.ops[id];
      if (op.life != ValueLife::kLive || analysis::IsValueOperation<ValueJump>(op.operation)) continue;
      if (literal && id >= selected->value && id <= literal->value) continue;
      if (id != selected->value && evaluation.operations[id].kind != EvaluationKind::kInline &&
          !OwnedGuard(graph, evaluation, modules, id)) covered = false;
    }
    if (covered) return true;
    // The selected prefix already accounts for the incoming control edges.
    // Check its continuation with the same event ownership as a linear arm,
    // including the definitions and operands of any private literals.
    if (part == ArmPart::kContinuation) {
      auto& coverage = expression_coverage();
      if (coverage.CoversSuffix(entry, *block, *selected, shared)) return true;
    }
    if (!analysis::IsValueOperation<ValueConstruct>(graph.ops[selected->value].operation)) return false;
    // Pay for the view only after old coverage fails. Fresh tree/evaluation
    // verification reconstructs the same forest; no allocation exclusion is
    // removed and no successful placement is changed.
    if (!constructors) {
      try {
        constructors = BuildConstructorEventView(graph, evaluation);
        VerifyConstructorEventView(graph, evaluation, *constructors);
      } catch (ConstructorEventError) { throw EvaluationError::kOwnership; }
    }
    const auto output = constructors->outputs[selected->value];
    const auto* merged = output ? std::get_if<ValueId>(&graph.uses[output->value].owner) : nullptr;
    if (!merged) return false;
    const auto& use = value_uses[merged->value];
    if (use.multiple || !use.use || !references.Contains(graph.uses[use.use->value])) return false;
    // COMPLETE coverage, not permission to ignore just the offending define.
    // A foreign effect, early observation or a second arm's event cannot be
    // absorbed by the constructor merely because it occurs in this block.
    for (std::uint32_t i = 0; i < range.op_count; ++i) {
      const auto id = range.first_op.value + i; const auto& op = graph.ops[id];
      const auto kind = evaluation.operations[id].kind;
      if (op.life != ValueLife::kLive || kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure ||
          analysis::IsValueOperation<ValueJump>(op.operation) || analysis::IsValueOperation<ValueNop>(op.operation)) continue;
      if (!constructors->events[id] || constructors->events[id]->constructor != producer->op) return false;
    }
    return true;
  };
  // Children precede parents independent of block storage order. Traverse the
  // checked control forest iteratively; no per-branch whole-graph search.
  struct Frame { ControlId id; unsigned child = 0; };
  std::pmr::vector<Frame> stack{&scratch};
  std::pmr::vector<ControlId> order{&scratch};
  std::pmr::vector<std::uint8_t> visited{&scratch};
  std::pmr::vector<std::optional<std::size_t>> selected{&scratch};
  std::pmr::vector<std::size_t> leaf_counts{&scratch};
  stack.resize(control.nodes.size()); order.resize(control.nodes.size());
  visited.resize(control.nodes.size()); selected.resize(control.nodes.size());
  const auto decision_joins = IndexSharedDecisionJoins(control);
  std::pmr::vector<SelectionCondition> conditions{&scratch};
  std::pmr::vector<ControlId> condition_blocks{&scratch};
  std::pmr::vector<ControlId> prefix_regions{&scratch};
  std::size_t ordered = 0, branches = 0;
  for (std::size_t root = 0; root < control.nodes.size(); ++root) {
    if (visited[root]) continue;
    std::size_t depth = 1; stack[0] = {ControlId{static_cast<std::uint32_t>(root)}, 0}; visited[root] = 1;
    while (depth) {
      auto& frame = stack[depth - 1]; const auto& node = control.nodes[frame.id.value];
      if (frame.child == 4) {
        order[ordered++] = frame.id;
        if (node.arms) ++branches;
        --depth;
        continue;
      }
      const auto ordinal = frame.child++;
      const auto child = ordinal == 0 ? node.next : ordinal == 3 ?
          (node.decision ? std::optional{node.decision->evaluate} : std::nullopt) :
          !node.arms ? std::nullopt : ordinal == 1 ? node.arms->taken : node.arms->fallthrough;
      if (child && !visited[child->value]) {
        visited[child->value] = 1; stack[depth++] = {*child, 0};
      }
    }
  }
  // Empty single-entry continuations retain execution count and all original
  // phi identities. Memoize their terminal in control postorder so splitting
  // an edge does not add a new selection layout or a per-parent path walk.
  std::pmr::vector<ControlId> terminals{&scratch}; terminals.resize(control.nodes.size());
  for(const auto id:order) {
    terminals[id.value]=id; const auto& node=control.nodes[id.value];
    const auto& block=graph.blocks[node.block.value];
    if(node.arms || !node.next || block.edge_count!=1 || !std::holds_alternative<std::monostate>(node.synthetic))continue;
    const auto target=control.nodes[node.next->value].block;
    if(graph.edges[block.first_edge.value].target!=target || incoming[target.value]!=1)continue;
    bool empty=true;
    for(std::uint32_t j=0;j<block.op_count;++j) {
      const auto at=block.first_op.value+j; const auto& op=graph.ops[at];
      const auto kind=evaluation.operations[at].kind;
      if(op.life!=ValueLife::kLive || kind==EvaluationKind::kAlias || kind==EvaluationKind::kElidedPure)continue;
      const auto shape=DescribeEvaluation(op.operation);
      if(!Pure(op) || !shape || shape->control!=ControlEvaluation::kNormal || shape->Count()!=0)empty=false;
    }
    if(empty)terminals[id.value]=terminals[node.next->value];
  }
  std::pmr::vector<std::optional<OpId>> condition_owners{&scratch}; if(!joints.empty()) condition_owners.resize(graph.ops.size());
  const auto condition_owner=[&](OpId input)->std::optional<OpId> {
    if(condition_owners.empty() || !condition_owners[input.value])return {};
    auto root=input;
    while(condition_owners[root.value] && condition_owners[root.value]!=root) {root=*condition_owners[root.value];}
    if(!condition_owners[root.value])return {};
    auto at=input;
    while(at!=root) {const auto next=*condition_owners[at.value];condition_owners[at.value]=root;at=next;}
    return root;
  };
  std::pmr::vector<std::optional<std::size_t>> predicate_prefixes{&scratch};
  std::pmr::vector<std::size_t> chained_prefixes{&scratch};
  std::vector<ControlId> construction_tails;
  std::pmr::vector<std::uint8_t> construction_control{&scratch}, construction_literals{&scratch};
  const auto construction = [&](std::optional<ControlId> at, EdgeId entry,
                                std::span<const SelectionCondition> shared)
      -> std::optional<SelectionConstructionArm> {
    if (!at) return {};
    if (construction_tails.empty()) {
      construction_tails = ArmTails(control);
      construction_control.resize(control.nodes.size());
      construction_literals.resize(graph.ops.size());
      if (evaluation.literals) for (const auto& object : evaluation.literals->objects) {
        construction_literals[object.allocation.value] = 1;
      }
      // A native expression cannot absorb an unrepresented loop/transfer.
      // Event equality alone says nothing about divergence. The verified
      // control forest supplies containment; summarize every subtree once.
      for (const auto id : order) {
        const auto& part = control.nodes[id.value];
        bool covered = std::holds_alternative<std::monostate>(part.synthetic) ||
            std::holds_alternative<ControlForward>(part.synthetic);
        const auto include = [&](std::optional<ControlId> child) { if (child && !construction_control[child->value]) covered = false; };
        include(part.next);
        if (part.arms) { include(part.arms->taken); include(part.arms->fallthrough); }
        if (part.decision) include(part.decision->evaluate);
        construction_control[id.value] = covered;
      }
    }
    if (!construction_control[at->value]) return {};
    const auto& tail = control.nodes[construction_tails[at->value].value];
    const auto& block = graph.blocks[tail.block.value];
    if (tail.arms || tail.decision || !std::holds_alternative<std::monostate>(tail.synthetic) || block.edge_count != 1) return {};
    const auto exit = block.first_edge;
    if (!edge_inputs[exit.value]) return {};
    const auto input = *edge_inputs[exit.value];
    const auto operand = ResolveEvaluationOperand(evaluation, graph.uses[input.value].operand);
    const auto* value = std::get_if<ValueId>(&operand);
    const auto* origin = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    if (!origin || !graph.values[value->value].domain.IsLanguage()) return {};
    if (!construction_literals[origin->op.value]) {
      auto& coverage = expression_coverage();
      if (!coverage.Covers(entry, origin->op, shared)) {
        // The exact arm result can be a pending part of a member argument.
        // Its operand and control events must all become native before the
        // same construction readiness and publication check admits the arm.
        const auto& placement = evaluation.operations[origin->op.value];
        if (placement.kind != EvaluationKind::kPhiInput || placement.consumer != input ||
            !references.ArgumentCall(graph.uses[input.value])) return {};
      }
    }
    return SelectionConstructionArm{*at, origin->op, input, entry, exit};
  };
  struct PredicateKeep {
    std::optional<OpId> predicate;
    std::optional<UseId> keep;
    bool indexed = false;
  };
  std::pmr::vector<PredicateKeep> predicate_keeps{&scratch};
  const auto predicate_keep = [&](ValueId value) {
    if (predicate_keeps.empty()) predicate_keeps.resize(graph.values.size());
    auto& cached = predicate_keeps[value.value];
    if (cached.indexed) return cached;
    cached.indexed = true;
    PredicateKeep candidate;
    // Ownership of the final call may depend on finding this enclosing arm.
    // For discovery, record the original predicate uses and the exact keep
    // edge first. The subsequent truth and interval proofs decide placement.
    for (auto at = graph.values[value.value].first_use; at; at = graph.uses[at->value].next) {
      const auto& use = graph.uses[at->value];
      if (use.life != ValueLife::kLive) continue;
      if (const auto* owner = std::get_if<OpId>(&use.owner)) {
        const auto root = predicate_root(*owner);
        if (!root) return cached;
        if (candidate.predicate && candidate.predicate != root) {
          // Scalar tests of one retained value can be partitioned across
          // the branches of the same already discovered decision.
          const auto shared = condition_owner(*root);
          if (!shared || condition_owner(*candidate.predicate) != shared) return cached;
          candidate.predicate = shared;
        } else candidate.predicate = root;
      } else {
        if (candidate.keep || use.role != OperandRole::kPhiInput ||
            !use.incoming || !std::holds_alternative<EdgeId>(*use.incoming)) return cached;
        candidate.keep = *at;
      }
    }
    cached.predicate = candidate.predicate;
    cached.keep = candidate.keep;
    return cached;
  };
  struct ParallelSelection {
    std::optional<ValueId> value;
    bool ambiguous = false;
  };
  std::pmr::vector<ParallelSelection> parallel{&scratch};
  const bool replaying = construction_mode == ConstructionArmDiscovery::kPublished;
  if (evaluation.phis && (construction_mode == ConstructionArmDiscovery::kPendingReferences ||
      (replaying && !evaluation.logical_reference_routes.empty()))) {
    for (std::uint32_t i = 0; i < graph.values.size(); ++i) {
      const auto& value = graph.values[i];
      const auto* phi = std::get_if<PhiDefinition>(&value.origin);
      if (!phi || value.life != ValueLife::kLive || !multiple[phi->block.value] ||
          (replaying && (i >= evaluation.logical_values.size() || !evaluation.logical_values[i])) ||
          !predicate_keep(ValueId{i}).predicate) continue;
      if (parallel.empty()) parallel.resize(graph.blocks.size());
      auto& choice = parallel[phi->block.value];
      if (choice.value) choice.ambiguous = true;
      else choice.value = ValueId{i};
    }
    for (std::size_t b = 0; b < parallel.size(); ++b) {
      const auto& choice = parallel[b];
      if (!choice.value || choice.ambiguous) continue;
      phis[b] = choice.value;
      multiple[b] = 0;
    }
    const auto& copies = *evaluation.phis;
    if (!parallel.empty()) for (const auto& bundle : copies.bundles) {
      const auto* edge = std::get_if<EdgeId>(&bundle.incoming);
      if (!edge || graph.edges[edge->value].kind == FlowEdgeKind::kException) continue;
      const auto& choice = parallel[graph.edges[edge->value].target.value];
      if (!choice.value || choice.ambiguous) continue;
      for (std::size_t i = bundle.first; i < std::size_t(bundle.first) + bundle.count; ++i) {
        if (copies.projection[i] == PhiCopyUse::kRetained && copies.copies[i].destination == *choice.value) {
          edge_inputs[edge->value] = copies.inputs[i];
          break;
        }
      }
    }
  }
  struct PredicatePrefixRange {
    std::size_t region, first, count;
  };
  struct Path {
    std::optional<WorkBlockId> block;
    WorkBlockId join;
    std::optional<EdgeId> incoming;
    std::optional<std::size_t> child;
    bool suffix = false;
    EdgeId entry;
    std::optional<std::size_t> prefixes;
    std::optional<SelectionConstructionArm> construction;
    bool effect_path = false;
    std::optional<PredicatePrefixRange> predicate_prefix;
  };
  const auto selected_output = [&](OpId branch) -> std::optional<ValueId> {
    const auto& block = graph.blocks[graph.ops[branch.value].block.value];
    if (block.edge_count != kMaxNormalSuccessors) return {};
    const auto owner = control.edges[block.first_edge.value].owner;
    const auto selection = selected[owner.value];
    if (!selection || result[*selection].branch != branch) return {};
    return result[*selection].merged;
  };
  std::optional<bool> argument_paths;
  const auto has_member_arguments = [&] {
    if (!argument_paths) argument_paths = std::any_of(references.calls.begin(), references.calls.end(),
        [&](bool call) { return call; });
    return *argument_paths;
  };
  const auto selection_output = [&](const OperandUse& use) -> std::optional<ValueId> {
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (!owner) return {};
    const auto root = expression_root(*owner);
    if (!root) return {};
    const auto& placement = evaluation.operations[root->value];
    if (placement.kind == EvaluationKind::kPhiInput && placement.consumer) {
      // An eager suffix can feed the enclosing selection through its
      // original arm input, just as a predicate feeds its decision result.
      const auto& input = graph.uses[placement.consumer->value];
      if (const auto* value = std::get_if<ValueId>(&input.owner)) return *value;
      return {};
    }
    const auto join = SelectionDecisionJoin(graph, control, *root, decision_joins);
    // A branch owned by an enclosing arm may have no local continuation.
    // Reuse its already discovered Phi result to propose the argument scope.
    // The consuming interval still verifies the edges and effects.
    if (!join) return selected_output(*root);
    return !multiple[join->value] ? phis[join->value] : std::nullopt;
  };
  const auto argument_successor = [&](ValueId value, const OperandUse& use) -> std::optional<ValueId> {
    if (!joint_values.empty() && joint_values[value.value]) {
      const auto& joint = joints[*joint_values[value.value]];
      // The test and keep edge observe one selection. Follow the original
      // Phi input that the joint proposal already identified. The consuming
      // interval still has to prove the kept value, all tests, and effect order.
      if (!joint.snapshot) {
        if (const auto* merged = std::get_if<ValueId>(&use.owner)) return *merged;
      }
    }
    return selection_output(use);
  };
  // A predicate or an arm's eager suffix can reach a member argument through
  // its result phi. Reuse the original selection and its observations to
  // propose that scope. Only the complete interval may commit its effects.
  const auto nested_argument = [&](ValueId input) {
    if (!has_member_arguments()) return false;
    const auto observation = [&](ValueId value) -> const OperandUse* {
      const auto& row = value_uses[value.value];
      return !row.multiple && row.use ? &graph.uses[row.use->value] : nullptr;
    };
    auto value = input;
    while (value_uses[value.value].argument == ArgumentScope::kUnknown) {
      auto& scope = value_uses[value.value].argument;
      const auto* use = observation(value);
      if (use && references.ArgumentCall(*use)) {
        scope = ArgumentScope::kArgument;
        break;
      }
      const auto next = use ? argument_successor(value, *use) : std::nullopt;
      if (!next) {
        scope = ArgumentScope::kOutside;
        break;
      }
      scope = ArgumentScope::kVisiting;
      value = *next;
    }
    // Memoize both outcomes. A cycle or a predicate with no argument
    // observation contributes no candidate; each chain link is read twice.
    const bool reaches_argument = value_uses[value.value].argument == ArgumentScope::kArgument;
    for (value = input; value_uses[value.value].argument == ArgumentScope::kVisiting;) {
      value_uses[value.value].argument = reaches_argument ? ArgumentScope::kArgument : ArgumentScope::kOutside;
      value = *argument_successor(value, *observation(value));
    }
    return reaches_argument;
  };
  // Module guards execute at the checked read's occurrence in both a
  // literal operand and an eager argument. Never count a second expression.
  const auto expression_event = [&](OpId id) {
    return evaluation.operations[id.value].kind == EvaluationKind::kModuleGuard &&
        !modules.peers.empty() ? modules.peers[id.value] : std::optional{id};
  };
  const auto argument_literal_member = [&](OpId id, std::optional<ValueId> enclosing_value) {
    const auto member = expression_event(id);
    return member && LocalLiteralMember(graph, evaluation, *member) && enclosing_value && nested_argument(*enclosing_value);
  };
  const auto ordered_event = [&](OpId id) {
    const auto& op = graph.ops[id.value];
    const auto kind = evaluation.operations[id.value].kind;
    return kind != EvaluationKind::kAlias && kind != EvaluationKind::kElidedPure &&
        !(Pure(op) && (analysis::IsValueOperation<ValueJump>(op.operation) || analysis::IsValueOperation<ValueNop>(op.operation))) &&
        !(evaluation.cells && IsInitializedCellGuard(graph, *evaluation.cells, id)) && OrderedEvaluation(op);
  };
  const auto saved_predicate_input = [&](OpId id, const SelectionRegion& selection) {
    const auto& op = graph.ops[id.value];
    const auto& placement = evaluation.operations[id.value];
    if (!placement.temporary || !NormalExpressionRoot(op, placement) ||
        !HasRetainedEvaluationValue(graph, evaluation, *op.result)) return false;
    // A binary argument can be evaluated before the child test but read
    // only by a member call on one outcome. Retain the assignment on the
    // original entry path. The same interval proof below must cover every
    // event up to the predicate, including the binary's eager operands.
    if (placement.temporary == TemporaryReason::kCrossRegionValue &&
        analysis::IsValueOperation<ValueBinary>(op.operation)) {
      const auto& uses = value_uses[op.result->value];
      if (!uses.multiple && uses.use && references.ArgumentCall(graph.uses[uses.use->value])) return true;
    }
    const auto result = ResolveEvaluationValue(evaluation, *op.result);
    const auto keeps = [&](const SelectionOperand& operand, std::optional<EdgeId> edge) {
      const auto* snapshot = std::get_if<SelectionSnapshot>(&operand);
      if (!snapshot || !edge || !edge_inputs[edge->value] ||
          ResolveEvaluationValue(evaluation, snapshot->value) != result) return false;
      const auto& use = graph.uses[edge_inputs[edge->value]->value];
      return use.owner == decltype(use.owner){selection.merged} &&
          ResolveEvaluationOperand(evaluation, use.operand) == ValueOperand{result};
    };
    return keeps(selection.right, selection.evaluate_input) ||
        (selection.consequent && keeps(*selection.consequent, selection.keep_input));
  };
  std::vector<OpId> predicate_prefix_roots;
  const auto prove_predicate_prefix = [&](EdgeId entry, std::size_t child, std::span<const SelectionCondition> shared)
      -> std::optional<PredicatePrefixRange> {
    const auto& selection = result[child];
    const auto start = graph.edges[entry.value].target;
    if (!OwnsSelectionArmEntries(graph, entry, incoming[start.value], shared)) return {};
    const auto visit = [&](auto event) {
      auto at = start;
      for (std::size_t visited = 0; visited < graph.blocks.size(); ++visited) {
        if ((visited && incoming[at.value] != 1) || phis[at.value]) return false;
        const auto& block = graph.blocks[at.value];
        for (std::uint32_t i = 0; i < block.op_count; ++i) {
          const OpId id{block.first_op.value + i};
          if (id == selection.branch) return true;
          if (graph.ops[id.value].life == ValueLife::kLive && ordered_event(id) && !event(id)) return false;
        }
        if (block.edge_count != 1 || graph.edges[block.first_edge.value].kind == FlowEdgeKind::kException) return false;
        at = graph.edges[block.first_edge.value].target;
      }
      return false;
    };
    const auto first = predicate_prefix_roots.size();
    if (!visit([&](OpId id) {
          const auto& op = graph.ops[id.value];
          if (evaluation.argument_prefixes.Owns(id) ||
              (!NormalDiscardedExpression(op, evaluation.operations[id.value]) &&
               !saved_predicate_input(id, selection))) return true;
          if (!graph.values[op.result->value].domain.IsLanguage()) return false;
          const auto previous = predicate_prefix_roots.capacity();
          RequireTree(GrowSyntax(predicate_prefix_roots, 1), TreeStructureError::kResourceLimit);
          predicate_prefix_roots.push_back(id);
          return true;
        }) || predicate_prefix_roots.size() == first) return {};
    // The original linear entry may span several blocks. A comma prefix
    // can precede the predicate only if the complete operand forests run
    // in this order, with no other events in the interval.
    auto& coverage = expression_coverage();
    auto owner = first;
    if (!visit([&](OpId id) {
          while (owner < predicate_prefix_roots.size() && !coverage.Owns(predicate_prefix_roots[owner], id)) ++owner;
          return owner < predicate_prefix_roots.size() || coverage.Owns(selection.branch, id);
        })) return {};
    return PredicatePrefixRange{child, first, predicate_prefix_roots.size() - first};
  };
  const auto path = [&](std::optional<ControlId> at, EdgeId entry,
                        std::optional<ValueId> enclosing_value,
                        std::span<const SelectionCondition> shared) -> std::optional<Path> {
    const auto original_entry = entry;
    bool effect_path = false;
    if (!at) {
      // The branch edge enters the join directly (the arm's register move was
      // removed). It owns no block, so closed() admits only an already
      // available phi input; the caller still checks that both arms share the join.
      const auto target = graph.edges[entry.value].target;
      if (!phis[target.value] || multiple[target.value]) return {};
      return Path{std::nullopt, target, entry, {}, false, entry};
    }
    while (at) {
      const auto& node = control.nodes[at->value];
      if (!std::holds_alternative<std::monostate>(node.synthetic)) return {};
      const auto& block = graph.blocks[node.block.value];
      if (graph.edges[entry.value].target != node.block || phis[node.block.value]) return {};
      if (node.arms) {
        if (!selected[at->value]) return {};
        auto child = *selected[at->value];
        const auto first_child = child;
        const auto& first = result[child];
        const auto* current = &first;
        std::optional<std::size_t> prefixes;
        auto following=node.next;
        const auto operand_root = [&](ValueId value) -> std::optional<OpId> {
          const auto& uses = value_uses[value.value];
          const auto* owner = uses.use && !uses.multiple ? std::get_if<OpId>(&graph.uses[uses.use->value].owner) : nullptr;
          return owner ? eager_suffix_root(*owner) : std::nullopt;
        };
        const auto output_value = [&](OpId root) -> std::optional<ValueId> {
          const auto& placement = evaluation.operations[root.value];
          if (placement.kind != EvaluationKind::kPhiInput || !placement.consumer) return {};
          const auto* value = std::get_if<ValueId>(&graph.uses[placement.consumer->value].owner);
          if (!value || (enclosing_value && *enclosing_value != *value)) return {};
          return *value;
        };
        if(following && control.nodes[following->value].block!=current->join)return {};
        if(following && control.nodes[terminals[following->value].value].arms) following=terminals[following->value];
        // The continuation may evaluate eager operands or a predicate
        // snapshot. Every header event needs an occurrence in the following
        // predicate. Domain and snapshot verification still check original
        // order, single evaluation and the assignment's surviving reads.
        while(following && control.nodes[following->value].arms) {
          const auto& bridge=control.nodes[following->value];
          if (!selected[following->value] || !current->complete_phi || current->parent || current->prefix_parent ||
              !SelectionPrefixAvailable(evaluation, current->branch, construction_mode)) return {};
          const auto next=*selected[following->value];const auto& later=result[next];
          const auto& header=graph.blocks[bridge.block.value];
          const auto predicate_contains = [&](OpId id) {
            return predicate_root(id) == later.branch || candidate_root(id) == later.branch;
          };
          bool suffix_checked = false;
          std::optional<OpId> sibling_suffix;
          const auto shared_eager_suffix = [&]() -> std::optional<OpId> {
            if (suffix_checked) return sibling_suffix;
            suffix_checked = true;
            const auto root = operand_root(current->merged);
            if (!root || root != operand_root(later.merged)) return {};
            // Siblings can feed the same later test before its kept value
            // reaches the arm result. Domain still checks the whole interval,
            // including callee reads and argument order, before publication.
            if (analysis::IsValueOperation<ValueBranch>(graph.ops[root->value].operation)) {
              sibling_suffix = root;
              return sibling_suffix;
            }
            const auto merged = output_value(*root);
            if (!merged) return {};
            const auto& observation = value_uses[merged->value];
            if (!observation.use || observation.multiple) return {};
            // This completion is for a consumer with a pending eager operand
            // obligation. Existing statement-backed values remain available
            // at their verified storage and do not need another projection.
            if (SelectedArrayInput(evaluation, *observation.use) == *merged ||
                staged_field_result(*merged, first.branch)) sibling_suffix = root;
            return sibling_suffix;
          };
          for(std::uint32_t j=0;j<header.op_count;++j) {
            const OpId id{header.first_op.value+j};const auto& op=graph.ops[id.value];
            const auto kind=evaluation.operations[id.value].kind;
            if (op.life != ValueLife::kLive || id == later.branch || kind == EvaluationKind::kAlias ||
                kind == EvaluationKind::kElidedPure || argument_literal_member(id, enclosing_value)) continue;
            // The native lexical read keeps the TDZ check and its original
            // occurrence. Its encoded guard is not a separate prefix effect.
            if (kind == EvaluationKind::kCellGuard && evaluation.cells &&
                IsInitializedCellGuard(graph, *evaluation.cells, id)) continue;
            if (!predicate_contains(id)) {
              // An earlier eager operand can finish in the later header.
              // Retain it only for their identical original arm result.
              const auto suffix = shared_eager_suffix();
              const auto owner = expression_event(id);
              if (!suffix || !owner || eager_suffix_root(*owner) != suffix) return {};
            }
          }
          const auto use=value_uses[current->merged.value];
          const auto* owner=use.use?std::get_if<OpId>(&graph.uses[use.use->value].owner):nullptr;
          bool transferred = owner && !use.multiple && predicate_contains(*owner);
          if (!transferred && owner && !use.multiple) {
            const auto& next_use = value_uses[later.merged.value];
            const auto* next_owner = next_use.use && !next_use.multiple ?
                std::get_if<OpId>(&graph.uses[next_use.use->value].owner) : nullptr;
            // Consecutive selections can be eager siblings of the same
            // later expression. Their scoped interval still has to cover
            // both complete selections, in original operand order.
            const auto root = expression_root(*owner);
            if (next_owner && root && root == expression_root(*next_owner)) {
              // With an inherited follow, this arm has no local result row.
              // The already checked decision that consumes both siblings
              // names their candidate output, including a shared edge phi.
              // Its use only proposes ownership. The enclosing interval
              // still checks every arm, input and effect before publication.
              const auto output = enclosing_value ? enclosing_value : selected_output(*root);
              if (output) {
                const auto& enclosing_use = value_uses[output->value];
                transferred = enclosing_use.use && !enclosing_use.multiple &&
                    (references.Contains(graph.uses[enclosing_use.use->value]) || nested_argument(*output));
              }
            }
          }
          // A tested-and-kept phi is evaluated once despite its multiple SSA
          // reads. Discovery retains the original keep owner and every pure
          // test; scoped evaluation and truth verification must still seal it.
          if (!transferred && !joint_values.empty() && joint_values[current->merged.value]) {
            const auto& proof=joints[*joint_values[current->merged.value]];
            const auto* kept=std::get_if<ValueId>(&graph.uses[proof.keep.value].owner);
            transferred=!proof.snapshot && kept && *kept==later.merged;
            for (const auto predicate:proof.predicates) {
              const auto* reader=std::get_if<OpId>(&graph.uses[predicate.value].owner);
              const auto root=reader?predicate_root(*reader):std::nullopt;
              if(!root || condition_owner(*root)!=later.branch) transferred=false;
            }
          }
          if (!transferred && use.multiple) {
            const auto proof = predicate_keep(current->merged);
            if (proof.predicate == later.branch && proof.keep) {
              const auto& kept = graph.uses[proof.keep->value];
              const auto edge = std::get<EdgeId>(*kept.incoming);
              // A complete decision includes every input of this phi. A
              // partial one still has to name the actual selected edge.
              transferred = kept.owner == decltype(kept.owner){later.merged} &&
                  (later.complete_phi || later.keep_input == edge || later.evaluate_input == edge);
            }
          }
          if (!transferred && !shared_eager_suffix()) return {};
          if (predicate_prefixes.empty()) predicate_prefixes.resize(control.nodes.size());
          if(predicate_prefixes[next] && predicate_prefixes[next]!=child)return {};
          predicate_prefixes[next]=child;prefixes=child;child=next;current=&later;following=bridge.next;
          if(following && control.nodes[following->value].block!=current->join)return {};
          if(following && control.nodes[terminals[following->value].value].arms) following=terminals[following->value];
        }
        const auto& region=*current;
        if (region.parent || region.prefix_parent) return {};
        // An operand evaluated before the first child can also belong to
        // the arm result. Check its exact eager ancestry and defer placement
        // to the same full-interval proof used for the following siblings.
        std::optional<OpId> field_root;
        bool checked_field_root = false;
        bool needs_predicate_prefix = effect_path;
        effect_path = false;
        for (std::uint32_t i = 0; i < block.op_count; ++i) {
          const auto id = block.first_op.value + i; const auto& op = graph.ops[id];
          if (op.life != ValueLife::kLive || id == first.branch.value) continue;
          const auto& placement = evaluation.operations[id];
          // A nested selection can already name the complete result even
          // when this arm inherits its follow from an enclosing node.
          if (placement.kind == EvaluationKind::kInline ||
              placement.kind == EvaluationKind::kPredicateSnapshot ||
              argument_prefix_in(OpId{id}, first.branch) ||
              logical_left(OpId{id}, first.boolean) ||
              argument_literal_member(OpId{id}, enclosing_value) ||
              argument_literal_member(OpId{id}, region.merged) ||
              OwnedGuard(graph, evaluation, modules, id)) continue;
          if (NormalDiscardedExpression(op, placement) || saved_predicate_input(OpId{id}, first)) {
            // A saved value forwarded by the child still executes before
            // that child's test, on both outcomes of the inner decision.
            needs_predicate_prefix = true;
            continue;
          }
          // A saved operand may precede this selection, including the member
          // read of a call whose argument is selected here. Preserve its exact
          // occurrence. Domain still proves the full evaluation interval
          // before any operation can move into the enclosing expression.
          const auto* use = op.result && !value_uses[op.result->value].multiple &&
              value_uses[op.result->value].use ?
              &graph.uses[value_uses[op.result->value].use->value] : nullptr;
          if (placement.kind != EvaluationKind::kRoot ||
              placement.temporary != TemporaryReason::kCrossRegionValue ||
              !use) return {};
          const auto* consumer = std::get_if<OpId>(&use->owner);
          const bool callee = use->role == OperandRole::kCallee && consumer;
          if (!references.Contains(*use) && (!callee || MemberProperty(graph, evaluation, *consumer) != OpId{id})) {
            if (!checked_field_root && enclosing_value && staged_field_result(*enclosing_value, first.branch)) {
              const auto root = operand_root(first.merged);
              if (root && output_value(*root) == enclosing_value) field_root = root;
            }
            checked_field_root = true;
            if (!field_root || eager_suffix_root(OpId{id}) != field_root) return {};
            continue;
          }
          // The original arm owns a saved eager operand before the child
          // test. A suffix proof cannot place it at that earlier occurrence.
          // A member Reference can place the lookup but does not own saved
          // arguments. Require their interval proof in discovery and replay,
          // or the tree can fold a branch around still-independent statements.
          const auto* call = callee ? std::get_if<ValueInvoke>(&graph.ops[consumer->value].operation) : nullptr;
          const bool direct = call && call->receiver == InvokeReceiver::kUndefined;
          if (following && !evaluation.argument_prefixes.Owns(OpId{id}) &&
              (!callee || (direct && DiscoversCandidates(construction_mode))))
            effect_path = true;
        }
        std::optional<PredicatePrefixRange> predicate_prefix;
        if (needs_predicate_prefix) {
          if (!nested_argument(first.merged)) return {};
          predicate_prefix = prove_predicate_prefix(original_entry, first_child, shared);
          if (!predicate_prefix) return {};
        }
        if (!following) return Path{node.block, region.join, {}, child, false, original_entry,
            prefixes, {}, effect_path, predicate_prefix};
        // Distinct joins remain distinct in the CFG/SSA. Only an exclusively
        // consumed child phi and either pure forwarding or one independently
        // closed suffix can enter the parent expression. Each child is examined once.
        const auto& bridge = control.nodes[terminals[following->value].value];
        const auto& tail = graph.blocks[bridge.block.value];
        if (!region.complete_phi || bridge.next || bridge.arms ||
            !std::holds_alternative<std::monostate>(bridge.synthetic) || tail.edge_count != 1 ||
            value_uses[region.merged.value].multiple) return {};
        bool suffix = false;
        for (std::uint32_t i = 0; i < tail.op_count; ++i) {
          const auto& op = graph.ops[tail.first_op.value + i];
          if (op.life == ValueLife::kLive && (!analysis::IsValueOperation<ValueJump>(op.operation) || !Pure(op))) suffix = true;
        }
        if (suffix && !SelectionPrefixAvailable(evaluation, region.branch, construction_mode)) return {};
        return Path{bridge.block, graph.edges[tail.first_edge.value].target, tail.first_edge, child, suffix,
            original_entry, prefixes, {}, effect_path, predicate_prefix};
      }
      if (block.edge_count != 1) return {};
      if (!node.next) return Path{node.block, graph.edges[block.first_edge.value].target,
          block.first_edge, {}, false, original_entry, {}, {}, effect_path};
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        const auto& op = graph.ops[block.first_op.value + i];
        if (op.life != ValueLife::kLive || (analysis::IsValueOperation<ValueJump>(op.operation) && Pure(op))) continue;
        if (!has_member_arguments()) return {};
        effect_path = true;
      }
      entry = block.first_edge; at = node.next;
    }
    return {};
  };
  const auto condition_root = [&](OpId id) {
    const auto& op = graph.ops[id.value];
    // The scalar condition emits a retained root as an assignment before
    // its next effect. Arm coverage checks the complete original event order.
    return NormalExpressionRoot(op, evaluation.operations[id.value]) &&
        graph.values[op.result->value].domain.IsLanguage() && ordered_event(id);
  };
  const auto collect_effect = [&](OpId id, const auto& append) {
    const auto& placement = evaluation.operations[id.value];
    if (placement.kind != EvaluationKind::kRoot || !ordered_event(id) ||
        evaluation.argument_prefixes.Owns(id)) return true;
    const auto& op = graph.ops[id.value];
    const bool discarded = op.result ? NormalDiscardedExpression(op, placement) &&
        graph.values[op.result->value].domain.IsLanguage() :
        DiscardedArgumentEffect(op, placement) ||
        (placement == OpEvaluation{EvaluationKind::kRoot} &&
         analysis::IsValueOperation<ValueLexicalStore>(op.operation) && IsLexicalAssignment(evaluation, id));
    if (!discarded) return false;
    append(id);
    return true;
  };
  const auto linear_arm = [&](const Path& arm, std::span<const SelectionCondition> shared, const auto& visit,
                              std::optional<WorkBlockId> suffix = {}) {
    if ((!suffix && arm.child) || !arm.block || !arm.incoming) return false;
    const auto start_block = suffix.value_or(graph.edges[arm.entry.value].target);
    if (!suffix && !OwnsSelectionArmEntries(graph, arm.entry, incoming[start_block.value], shared)) return false;
    auto block = start_block;
    for (std::size_t steps = 0; steps < graph.blocks.size(); ++steps) {
      const auto& range = graph.blocks[block.value];
      for (std::uint32_t i = 0; i < range.op_count; ++i) {
        const OpId id{range.first_op.value + i};
        if (graph.ops[id.value].life == ValueLife::kLive && !visit(id)) return false;
      }
      if (range.edge_count != 1 || graph.edges[range.first_edge.value].kind == FlowEdgeKind::kException) return false;
      if (block == *arm.block) return range.first_edge == *arm.incoming;
      block = graph.edges[range.first_edge.value].target;
      if (incoming[block.value] != 1 || phis[block.value]) return false;
    }
    return false;
  };
  const auto arm_sequence = [&](const Path& arm, UseId input, bool& forwards,
                                std::span<const SelectionCondition> shared, std::pmr::vector<OpId>& roots) {
    const auto operand = ResolveEvaluationOperand(evaluation, graph.uses[input.value].operand);
    const auto* value = std::get_if<ValueId>(&operand);
    const auto* producer = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    const auto assignment = AssignmentProducer(evaluation, input);
    const auto source = assignment ? assignment : producer ? std::optional{producer->op} : std::nullopt;
    const auto placement = source ? evaluation.operations[source->value] : OpEvaluation{};
    // A value produced and retained within the arm can feed both an effect
    // there and the outgoing phi. Save it once in original order and read
    // that same value at the edge, even when the effect has no SSA result.
    const bool local_save = !forwards && !assignment && source && placement.temporary &&
        NormalExpressionRoot(graph.ops[source->value], placement) &&
        !evaluation.argument_prefixes.Owns(*source) &&
        HasRetainedEvaluationValue(graph, evaluation, *value);
    if (!forwards && !local_save && (!source || placement.kind != EvaluationKind::kPhiInput ||
        placement.consumer != input)) return false;
    const auto start = roots.size();
    const auto append = [&](OpId id) { roots.push_back(id); };
    bool saved = false;
    if (!linear_arm(arm, shared, [&](OpId id) {
          if (!local_save || id != *source) return collect_effect(id, append);
          saved = true;
          append(id);
          return true;
        }) || roots.size() == start || (local_save && !saved)) return false;
    // A phi-owned producer supplies the final expression. A saved value
    // supplies only a read there; its expression already appears above.
    const bool append_result = !forwards && !local_save;
    if (append_result) roots.push_back(*source);
    const auto sequence = std::span<const OpId>(roots).subspan(start);
    if (!expression_coverage().CoversLinearSequence(arm.entry, *arm.incoming, phis, shared, sequence))
      return false;
    if (append_result) roots.pop_back();
    forwards |= local_save;
    return true;
  };
  std::pmr::vector<OpId> copy_sources(&scratch);
  const auto copy_arm = [&](const Path& arm, ValueId merged, std::span<const SelectionCondition> shared,
                            std::pmr::vector<OpId>& roots) {
    if (!arm.incoming || (arm.child && !arm.suffix)) return false;
    std::optional<WorkBlockId> suffix;
    std::optional<OpId> child_consumer;
    if (arm.child) {
      // path() binds the nested selections to this arm and proves complete
      // Phi coverage. Its last result is used by the suffix before any of
      // the outgoing parallel writes. Check the whole suffix from that join.
      const auto& child = result[*arm.child];
      const auto entry = graph.edges[arm.entry.value].target;
      if (!OwnsSelectionArmEntries(graph, arm.entry, incoming[entry.value], shared)) return false;
      const auto& observation = value_uses[child.merged.value];
      if (!child.complete_phi || !observation.use || observation.multiple) return false;
      const auto* use = std::get_if<OpId>(&graph.uses[observation.use->value].owner);
      if (!use) return false;
      suffix = child.join;
      child_consumer = *use;
    }
    const auto& bundles = evaluation.phis->bundles;
    const auto bundle = std::lower_bound(bundles.begin(), bundles.end(), IncomingKey{*arm.incoming},
        [&](const auto& item, const auto& key) { return IncomingLess(item.incoming, key); });
    if (bundle == bundles.end() || !SameIncoming(bundle->incoming, IncomingKey{*arm.incoming})) return false;
    bool assigns_result = false;
    copy_sources.clear();
    for (const auto& step : bundle->schedule.steps) {
      assigns_result |= step.destination == CopyTarget{merged};
      const auto* source = std::get_if<ValueOperand>(&step.source);
      if (!source) continue;
      const auto resolved = ResolveEvaluationOperand(evaluation, *source);
      const auto* value = std::get_if<ValueId>(&resolved);
      const auto* origin = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
      if (origin) copy_sources.push_back(origin->op);
    }
    if (!assigns_result) return false;
    // A bare arm has no common block where several distinct edge bundles
    // could execute. Each such bundle would require its own syntax owner.
    if (!arm.block) return arm.entry == arm.incoming && shared.empty();
    const auto less = [&](OpId a, OpId b) { return a < b; };
    std::sort(copy_sources.begin(), copy_sources.end(), less);
    const auto copied = [&](OpId id) { return std::binary_search(copy_sources.begin(), copy_sources.end(), id, less); };
    const auto start = roots.size();
    bool observes_child = !child_consumer;
    if (!linear_arm(arm, shared, [&](OpId id) {
          observes_child |= id == child_consumer;
          if (!copied(id)) return true;
          const auto& placement = evaluation.operations[id.value];
          if (placement.kind == EvaluationKind::kPredicateSnapshot && placement.consumer) {
            // The source is saved as part of the other copied value's test.
            // Coverage below consumes the whole test before any edge write.
            const auto* test = std::get_if<OpId>(&graph.uses[placement.consumer->value].owner);
            return test && copied(*test) && evaluation.operations[test->value].kind == EvaluationKind::kRoot;
          }
          // A retained source must execute before any parallel write. A
          // primitive leaf in a copy RHS has no effects to reorder.
          if (!(placement.kind == EvaluationKind::kRoot && placement.temporary) &&
              !(placement.kind == EvaluationKind::kPhiInput && IsSelectionConstant(graph, id))) return false;
          roots.push_back(id);
          return true;
        }, suffix) || !observes_child) return false;
    const auto all = std::span(roots).subspan(start);
    auto& coverage = expression_coverage();
    if (!(suffix ? coverage.CoversLinearSequenceFrom(*suffix, *arm.incoming, phis, all,
                       graph.edges[arm.entry.value].target) :
                   coverage.CoversLinearSequence(arm.entry, *arm.incoming, phis, shared, all))) return false;
    auto keep = roots.begin() + static_cast<std::ptrdiff_t>(start);
    for (const auto root : all) {
      if (evaluation.operations[root.value].kind != EvaluationKind::kPhiInput) *keep++ = root;
    }
    roots.erase(keep, roots.end());
    return true;
  };
  std::pmr::vector<OpId> effect_roots{&scratch};
  const auto append_effect = [&](OpId id) {
    if (effect_roots.size() == effect_roots.capacity()) {
      const auto old = effect_roots.capacity();
      const auto size = old + old / 2 + 1;
      effect_roots.reserve(size);
    }
    effect_roots.push_back(id);
  };
  const auto effect_arm = [&](EdgeId entry, WorkBlockId join) -> std::optional<EdgeId> {
    auto block = graph.edges[entry.value].target;
    if (block == join) return entry;
    const auto first = effect_roots.size();
    for (std::size_t steps = 0; steps < graph.blocks.size(); ++steps) {
      const auto& row = graph.blocks[block.value];
      if (incoming[block.value] != 1 || phis[block.value] || row.edge_count != 1 ||
          graph.edges[row.first_edge.value].kind == FlowEdgeKind::kException) return {};
      for (std::uint32_t i = 0; i < row.op_count; ++i) {
        const OpId operation{row.first_op.value + i};
        if (graph.ops[operation.value].life == ValueLife::kLive && !collect_effect(operation, append_effect)) return {};
      }
      block = graph.edges[row.first_edge.value].target;
      if (block == join) {
        const auto roots = std::span<const OpId>(effect_roots).subspan(first);
        if (!expression_coverage().CoversLinearSequence(entry, row.first_edge, phis, {}, roots)) return {};
        return row.first_edge;
      }
    }
    return {};
  };
  for (const auto control_id : order) {
    const auto& node = control.nodes[control_id.value];
    if ((!decision_joins.empty() && decision_joins[control_id.value]) || !node.arms ||
        !std::holds_alternative<std::monostate>(node.synthetic)) continue;
    const auto& block = graph.blocks[node.block.value];
    if (block.edge_count != 2 || !block.op_count) continue;
    const OpId branch_id{block.first_op.value + block.op_count - 1};
    const auto& op = graph.ops[branch_id.value]; const auto* branch = std::get_if<ValueBranch>(&op.operation);
    if (!branch || op.life != ValueLife::kLive || op.use_count != 1 || !Pure(op)) continue;
    const bool positive = branch->predicate == UnaryOperator::kTrueOrNonzeroNumber;
    if (!positive && branch->predicate != UnaryOperator::kFalseOrZero) continue;
    const auto* predicate = std::get_if<ValueId>(&graph.uses[op.first_use.value].operand);
    const auto* producer = predicate ? std::get_if<OpResult>(&graph.values[predicate->value].origin) : nullptr;
    if (!producer || graph.ops[producer->op.value].block != node.block ||
        evaluation.operations[producer->op.value].kind != EvaluationKind::kInline ||
        evaluation.operations[producer->op.value].consumer != op.first_use) continue;
    // Numeric VM tests agree with source truthiness on Boolean results. The
    // common result proof owns this fact; an operator admission list cannot
    // define conditional syntax. Evaluation ownership still preserves all
    // getter/coercion/exception sites before entering the selected arm.
    if (!BooleanEvaluation(graph, graph.uses[op.first_use.value].operand)) continue;
    const auto* unary = std::get_if<ValueUnary>(&graph.ops[producer->op.value].operation);
    const auto continuation = node.next ? std::optional{control.nodes[node.next->value].block} : std::nullopt;
    if (discarded_selections && staged_fields && continuation && !phis[continuation->value] && !node.decision) {
      // An effect branch owns no sourced value. Both original paths must
      // reach the same continuation with all effects retained in their arm.
      effect_roots.clear();
      const auto taken = effect_arm(block.first_edge, *continuation);
      const auto boundary = effect_roots.size();
      const EdgeId fallthrough_edge{block.first_edge.value + 1};
      const auto fallthrough = taken ? effect_arm(fallthrough_edge, *continuation) : std::nullopt;
      if (fallthrough && !effect_roots.empty()) {
        DiscardedSelection effect{branch_id, *continuation,
            {DiscardedSelectionArm{block.first_edge, *taken}, DiscardedSelectionArm{fallthrough_edge, *fallthrough}}};
        const auto roots = std::span<const OpId>(effect_roots);
        for (const auto& [arm, slice] : {std::pair{&effect.arms[0], roots.first(boundary)},
                                       std::pair{&effect.arms[1], roots.subspan(boundary)}}) {
          arm->roots.resize(slice.size());
          std::copy(slice.begin(), slice.end(), arm->roots.begin());
        }
        if (discarded_selections->size() == discarded_selections->capacity()) {
          const auto old = discarded_selections->capacity();
          const auto size = old + old / 2 + 1;
          discarded_selections->reserve(size);
        }
        discarded_selections->push_back(std::move(effect));
      }
    }
    // Nested decisions can inherit their enclosing arm's follow. The
    // checked decision still identifies the result observed by the caller.
    const auto result_join = continuation ? continuation :
        node.decision ? SelectionDecisionJoin(graph, control, branch_id, decision_joins) : std::nullopt;
    const auto enclosing_value = result_join && !multiple[result_join->value]
        ? phis[result_join->value] : std::nullopt;
    // A late array operand can own the same short-circuit prefix as a
    // member argument. The array domain still has to replay its full span.
    const bool array_operand = enclosing_value && !value_uses[enclosing_value->value].multiple &&
        value_uses[enclosing_value->value].use &&
        SelectedArrayInput(evaluation, *value_uses[enclosing_value->value].use) == enclosing_value;
    PhaseArena sequence_scratch;
    std::pmr::vector<ConditionPrefix> condition_prefixes(&sequence_scratch);
    std::size_t condition_count = 0, condition_block_count = 0, prefix_count = 0;
    pending_references.clear();
    const auto* tail = &node;
    bool shared_taken = node.arms->taken.has_value();
    bool decision_closed = true;
    if (node.decision) {
      if (conditions.empty()) {
        conditions.resize(control.nodes.size());
        condition_blocks.resize(control.nodes.size());
        prefix_regions.resize(control.nodes.size());
      }
      // Only the maximal decision owns its path. Control verification already
      // establishes single entry/shared arm; require a closed local expression
      // forest at every conditional RHS, without retained roots or phi copies.
      conditions[condition_count++] = {branch_id, shared_taken};
      while (tail->decision && decision_closed) {
        const auto& decision = *tail->decision;
        auto next = decision.evaluate;
        const auto terminal = decision.predicate.value_or(next);
        const auto& test_block = graph.blocks[control.nodes[terminal.value].block.value];
        const auto test_root = test_block.op_count
            ? std::optional{OpId{test_block.first_op.value + test_block.op_count - 1}} : std::nullopt;
        const auto first_prefix = condition_prefixes.size();
        std::optional<ValueId> prefix_value;
        while (true) {
          const auto& part = control.nodes[next.value];
          if ((phis[part.block.value] && phis[part.block.value] != prefix_value) ||
              multiple[part.block.value] || !std::holds_alternative<std::monostate>(part.synthetic)) { decision_closed = false; break; }
          const auto& source = graph.blocks[part.block.value];
          const bool predicate = next == terminal;
          if (!predicate && part.arms && decision.prefix == DecisionPrefix::kRegion) {
            if (!part.next || !selected[next.value]) { decision_closed = false; break; }
            const auto& prefix = result[*selected[next.value]];
            if (!prefix.complete_phi || prefix.parent || prefix.prefix_parent ||
                !SelectionPrefixAvailable(evaluation, prefix.branch, construction_mode) ||
                prefix.join != control.nodes[part.next->value].block) { decision_closed = false; break; }
            for (std::uint32_t j = 0; j < source.op_count; ++j) {
              const auto id = source.first_op.value + j; const auto& operation = graph.ops[id];
              if (operation.life != ValueLife::kLive || id == prefix.branch.value) continue;
              const auto kind = evaluation.operations[id].kind;
              if (kind != EvaluationKind::kInline && kind != EvaluationKind::kPredicateSnapshot &&
                  kind != EvaluationKind::kAlias && kind != EvaluationKind::kElidedPure &&
                  !argument_literal_member(OpId{id}, enclosing_value) &&
                  !logical_left(OpId{id}, prefix.boolean) &&
                  !OwnedGuard(graph, evaluation, modules, id) && !pending_callee(OpId{id})) decision_closed = false;
            }
            if (!decision_closed) break;
            prefix_regions[prefix_count++] = next; prefix_value = prefix.merged;
            next = *part.next; continue;
          }
          if ((predicate && (!part.arms || source.edge_count != 2 || !source.op_count)) ||
              (!predicate && (part.arms || part.decision || !part.next || source.edge_count != 1))) { decision_closed = false; break; }
          for (std::uint32_t j = 0; j < source.op_count; ++j) {
            const auto id = source.first_op.value + j; const auto& operation = graph.ops[id];
            if (operation.life != ValueLife::kLive || (predicate && j + 1 == source.op_count) ||
                analysis::IsValueOperation<ValueJump>(operation.operation)) continue;
            const auto kind = evaluation.operations[id].kind;
            const auto argument_prefix = [&](OpId operation) {
              return test_root && argument_prefix_in(operation, *test_root);
            };
            // The module index proves that only copies separate the read
            // and guard. Count both original events under the read's prefix
            // when this scalar test already owns that exact read.
            const auto read = kind == EvaluationKind::kModuleGuard && !modules.peers.empty()
                ? modules.peers[id] : std::nullopt;
            const bool paired_prefix = read && (argument_prefix(*read) ||
                (condition_prefixes.size() != first_prefix && condition_prefixes.back().operation == *read));
            if (kind == EvaluationKind::kInline || kind == EvaluationKind::kAlias ||
                kind == EvaluationKind::kElidedPure || OwnedGuard(graph, evaluation, modules, id) ||
                argument_literal_member(OpId{id}, enclosing_value) || argument_prefix(OpId{id}) ||
                paired_prefix || pending_callee(OpId{id})) continue;
            if (!test_root || evaluation.argument_prefixes.Owns(OpId{id}) || !condition_root(OpId{id}) ||
                (!array_operand && !has_member_arguments())) {
              decision_closed = false;
              break;
            }
            condition_prefixes.push_back({OpId{id}, *test_root});
          }
          if (!decision_closed) break;
          condition_blocks[condition_block_count++] = next;
          if (predicate) {
            const OpId at{source.first_op.value + source.op_count - 1};
            const auto& last = graph.ops[at.value];
            const auto* test = std::get_if<ValueBranch>(&last.operation);
            if (!test || last.life != ValueLife::kLive || !Pure(last) || last.use_count != 1 ||
                (test->predicate != UnaryOperator::kTrueOrNonzeroNumber && test->predicate != UnaryOperator::kFalseOrZero)) { decision_closed = false; break; }
            if (condition_prefixes.size() != first_prefix && prefix_value) { decision_closed = false; break; }
            conditions[condition_count++] = {at, decision.shared_on_taken};
            shared_taken = decision.shared_on_taken; tail = &part; break;
          }
          next = *part.next;
        }
      }
      if (!decision_closed) continue;
    }
    const auto& last = graph.blocks[tail->block.value];
    predicate_prefix_roots.clear();
    // Replay a recorded arm before ordinary discovery can change its owner.
    // An unrecorded construction remains a proposal until full coverage and
    // movement have been proved by evaluation planning.
    const auto* replay = published.empty() ? nullptr : published[branch_id.value];
    const auto shared_conditions = std::span<const SelectionCondition>(conditions).first(condition_count);
    const auto select_arm = [&](std::optional<ControlId> at, EdgeId entry,
                                std::span<const SelectionCondition> shared = {}) -> std::optional<Path> {
      std::optional<UseId> expected;
      if (replay)
        for (const auto& arm : replay->arms)
          if (const auto* input = ConstructionInput(arm); input && input->entry == entry) expected = input->input;
      std::optional<Path> ordinary;
      bool needs_interval = false;
      if (!expected) {
        ordinary = path(at, entry, enclosing_value, shared);
        needs_interval = ordinary && ordinary->child && ordinary->effect_path;
        if ((ordinary && !ordinary->effect_path) || !DiscoversCandidates(construction_mode))
          return needs_interval ? std::nullopt : ordinary;
      }
      const auto candidate = construction(at, entry, shared);
      if (expected)
        RequireTree(candidate && candidate->input == *expected, TreeStructureError::kOwnership);
      if (!candidate) return needs_interval ? std::nullopt : ordinary;
      // A pending construction can name the arm result without owning an
      // independent effect. Keep a linear alternative only for the same
      // exit. The sequence must prove every original event before it wins.
      if (ordinary && !ordinary->child && ordinary->incoming == candidate->exit) {
        ordinary->construction = candidate;
        return ordinary;
      }
      const auto& edge = graph.edges[candidate->exit.value];
      return Path{edge.source, edge.target, candidate->exit, {}, false, entry, {}, candidate};
    };
    const auto taken = select_arm(
        node.decision && !node.arms->taken ? node.arms->fallthrough : node.arms->taken,
        {block.first_edge.value + (node.decision && !node.arms->taken ? 1U : 0U)}, shared_conditions);
    const auto other = select_arm(
        node.decision && !shared_taken ? tail->arms->taken : tail->arms->fallthrough,
        {last.first_edge.value + (node.decision ? (shared_taken ? 1U : 0U) : 1U)});
    if (!taken || !other) continue;
    const auto shared_entries = [&](EdgeId edge) {
      return edge == taken->entry ? shared_conditions : std::span<const SelectionCondition>{};
    };
    const auto join = taken->join;
    if (other->join != join || !phis[join.value] || multiple[join.value]) continue;
    if (node.next && (control.nodes[node.next->value].block != join ||
        !SelectionContinuation(control, control.nodes[node.next->value]))) continue;
    const auto merged = *phis[join.value];
    const bool copy_arms = join.value < parallel.size() && parallel[join.value].value == merged;
    if (inputs[merged.value] < 2 || !graph.values[merged.value].domain.IsLanguage()) continue;
    if (!taken->block || !other->block) {
      // A bare arm has no block for a retained assignment statement. Admit it
      // only where one expression owns the selected value's single use: an
      // member argument, a field initializer, a predicate, or an enclosing arm.
      if ((joint_values.empty() || !joint_values[merged.value]) && !expression_owned(merged, branch_id)) continue;
    }
    auto yes = (node.decision || positive) ? *taken : *other, no = (node.decision || positive) ? *other : *taken;
    std::pmr::vector<OpId> arm_effects(&sequence_scratch);
    const auto argument = value_uses[merged.value].use;
    const bool published_region = !evaluation.logical_values.empty() &&
        evaluation.logical_values[merged.value] == branch_id;
    // A published joint observation can save the preceding selection at
    // this decision while its result still uses the original phi copies.
    // Reconstruct the receiving decision named by that keep edge so replay
    // can check its tests and effects without fusing the receiving value.
    const bool proposed = DiscoversCandidates(construction_mode) ||
        (replaying && value_uses[merged.value].joint_result) ||
        (!evaluation.logical_values.empty() && evaluation.logical_values[merged.value]);
    // A joint value can have found its original arm through a surrounding
    // Reference that has since been placed. Replay its exact published region
    // and still check every original prefix event and its consuming interval.
    const bool joint_replay = published_region &&
        evaluation.operations[branch_id.value].logical_observations == LogicalObservations::kJoint &&
        !joint_values.empty() && joint_values[merged.value].has_value();
    const bool replaying_consumer = published_consumer(merged, branch_id);
    if (!condition_prefixes.empty()) {
      if (!proposed || !argument || (!array_operand && !joint_replay && !replaying_consumer &&
          !references.ArgumentCall(graph.uses[argument->value]) && !nested_argument(merged))) continue;
      // A comma prefix precedes the complete scalar test. Reuse the arm
      // ownership census on the existing condition blocks when an eager
      // operand needs this selection. Never reorder a test operand.
      auto& coverage = expression_coverage();
      std::size_t block_at = 0, prefix_at = 0;
      for (std::size_t i = 1; i < condition_count && decision_closed; ++i) {
        const auto test = conditions[i].branch;
        auto owner = prefix_at;
        while (prefix_at < condition_prefixes.size() && condition_prefixes[prefix_at].branch == test) {
          ++prefix_at;
        }
        const bool has_prefix = owner != prefix_at;
        while (block_at < condition_block_count) {
          const auto block = control.nodes[condition_blocks[block_at++].value].block;
          if (has_prefix) {
            const auto& range = graph.blocks[block.value];
            for (std::uint32_t j = 0; j < range.op_count; ++j) {
              const OpId event{range.first_op.value + j};
              if (event == test || graph.ops[event.value].life != ValueLife::kLive || !ordered_event(event)) continue;
              while (owner < prefix_at && !coverage.Owns(condition_prefixes[owner].operation, event)) ++owner;
              if (owner == prefix_at && !coverage.Owns(test, event)) { decision_closed = false; break; }
            }
          }
          if (!decision_closed || block == graph.ops[test.value].block) break;
        }
      }
      if (!decision_closed || prefix_at != condition_prefixes.size()) continue;
    }
    const auto operand = [&](Path& arm) -> std::optional<SelectionOperand> {
      if (copy_arms && arm.incoming) {
        const auto input = edge_inputs[arm.incoming->value];
        if (!input || !copy_arm(arm, merged, shared_entries(arm.entry), arm_effects)) return {};
        return SelectionLeaf(graph.uses[input->value].operand);
      }
      const auto construction_operand = [&]() -> std::optional<SelectionOperand> {
        if (!arm.construction) return {};
        return SelectionLeaf(ResolveEvaluationOperand(evaluation, graph.uses[arm.construction->input.value].operand));
      };
      if (arm.construction && !arm.effect_path) return construction_operand();
      if (arm.child) {
        const auto& nested = result[*arm.child];
        if (nested.merged != merged) {
          if (arm.suffix) {
            if (!arm.incoming || !edge_inputs[arm.incoming->value] ||
                !value_uses[nested.merged.value].use || value_uses[nested.merged.value].multiple) return {};
            const auto& use = graph.uses[value_uses[nested.merged.value].use->value];
            const auto* owner = std::get_if<OpId>(&use.owner);
            const auto& value = graph.uses[edge_inputs[arm.incoming->value]->value].operand;
            if (!owner || graph.ops[owner->value].block != arm.block ||
                !closed(arm.block, value, {}, arm.entry, shared_entries(arm.entry), ArmPart::kContinuation)) return {};
            return SelectionLeaf(value);
          }
          if (!arm.incoming || !edge_inputs[arm.incoming->value] ||
              value_uses[nested.merged.value].use != edge_inputs[arm.incoming->value] ||
              value_uses[nested.merged.value].multiple ||
              !SameValue(graph.uses[edge_inputs[arm.incoming->value]->value].operand, nested.merged)) return {};
        } else if (arm.incoming) return {};
        return SelectionChild{nested.branch};
      }
      if (!arm.incoming || !edge_inputs[arm.incoming->value]) return {};
      const auto& value = graph.uses[edge_inputs[arm.incoming->value]->value].operand;
      const auto input = *edge_inputs[arm.incoming->value];
      // A short-circuit prefix can own the producer at its test instead of
      // storing it in a temporary. Its keep edge still forwards that value.
      const auto* kept = std::get_if<ValueId>(&value);
      const auto* left = kept ? std::get_if<OpResult>(&graph.values[kept->value].origin) : nullptr;
      const auto& test = graph.ops[producer->op.value];
      const bool keeps_logical_left = left && test.use_count == 1 &&
          SameValue(graph.uses[test.first_use.value].operand, *kept) && logical_left(left->op, producer->op);
      const auto assignment = AssignmentProducer(evaluation, input);
      bool forwards = !assignment &&
          (keeps_logical_left || retained(arm.block, value));
      if (arm.effect_path || !closed(arm.block, value, input, arm.entry, shared_entries(arm.entry), ArmPart::kWhole, keeps_logical_left)) {
        // Preserve existing statement ownership unless the eager reference
        // route can consume this value, directly or through another region.
        const auto first_effect = arm_effects.size();
        if (!proposed || !argument || (!joint_replay && !replaying_consumer &&
            !references.Contains(graph.uses[argument->value]) && !nested_argument(merged)) ||
            !arm_sequence(arm, input, forwards, shared_entries(arm.entry), arm_effects)) {
          arm_effects.resize(first_effect);
          return construction_operand();
        }
        arm.construction.reset();
      }
      if (assignment) return SelectionAssignment{input};
      if (forwards) return SelectionSnapshot{*kept};
      return SelectionLeaf(value);
    };
    const auto consequent = operand(yes);
    const auto consequent_effects = arm_effects.size();
    const auto alternate = consequent ? operand(no) : std::nullopt;
    if (!consequent || !alternate) continue;
    if (unary && unary->op == UnaryOperator::kToBoolean) {
      const auto& boolean = graph.ops[producer->op.value];
      const auto* kept = std::get_if<SelectionSnapshot>(&*consequent);
      if (!kept) kept = std::get_if<SelectionSnapshot>(&*alternate);
      // The legacy logical owner requires an arm-local RHS expression. A
      // retained fallback has no such producer. For an unmet Reference only,
      // keep the conditional and the predicate's existing snapshot. The old
      // two-snapshot path stays unchanged; an evaluated arm requires its own
      // complete event-forest proof below. The interval/tree/flow checkers own
      // movement, truth/phi correspondence and single evaluation. This does
      // not widen the deferred joint predicate/keep-edge consumer admission.
      if (kept && boolean.use_count == 1 &&
          SameValue(graph.uses[boolean.first_use.value].operand, kept->value)) {
        if ((joint_values.empty() || !joint_values[merged.value]) && !expression_owned(merged, branch_id)) continue;
        const auto& used = value_uses[merged.value];
        if (used.multiple || !used.use) continue;
        const auto self_proved = [](const SelectionOperand& value) {
          // A nested selection arm carries its own region proof.
          return std::holds_alternative<SelectionSnapshot>(value) || std::holds_alternative<SelectionChild>(value);
        };
        // A statement's condition reads the value once, and operand() proved
        // each arm closed; a Reference argument also needs full event coverage.
        if ((!self_proved(*consequent) || !self_proved(*alternate)) && references.Contains(graph.uses[used.use->value])) {
          // The saved member read, not the argument allocation, is the unmet
          // Reference. Preserve the predicate snapshot and BOTH original phi
          // edges. Each non-retained arm must own its entire expression forest;
          // the normal interval proof then composes the saved callee, this
          // conditional event and the invocation. No joint keep-edge admission.
          const auto proven = [&](const Path& arm, const SelectionOperand& value, bool complete_sequence) {
            // operand() already checked every original event and the exit
            // of an arm with a recorded prefix. Its final result alone does
            // not own the earlier statements in that sequence.
            if (self_proved(value) || complete_sequence) return true;
            // A native construction arm can require tentative placement of
            // its literal and operand selections before it has a closed
            // expression forest. Carry its checked entry and result into the
            // pending Reference trial. Published arms replay that same input.
            if (arm.construction && references.ArgumentCall(graph.uses[used.use->value]) &&
                (construction_mode == ConstructionArmDiscovery::kPendingReferences || replay)) return true;
            if (!arm.incoming || !edge_inputs[arm.incoming->value]) return false;
            const auto input = *edge_inputs[arm.incoming->value];
            if (evaluation.literals && !literal_arms) {
              try { literal_arms.emplace(graph, evaluation); }
              catch (LiteralEventError) { throw EvaluationError::kOwnership; }
            }
            if (literal_arms && std::holds_alternative<LiteralArmView>(literal_arms->Prove(arm.entry, input))) return true;
            // The ordinary operand forest is indexed once, independently of
            // discovery order. Candidate child selections retain their own
            // proofs above; this census never invents an unsealed phi owner.
            auto& coverage = expression_coverage();
            const auto operand = ResolveEvaluationOperand(evaluation, graph.uses[input.value].operand);
            const auto* id = std::get_if<ValueId>(&operand);
            const auto* origin = id ? std::get_if<OpResult>(&graph.values[id->value].origin) : nullptr;
            const auto assignment = AssignmentProducer(evaluation, input);
            if (!assignment && !origin) return false;
            const auto root = assignment.value_or(origin ? origin->op : OpId{});
            // path() has already bound the selected prefix and the exact
            // phi occurrence read by this suffix. Its own operand forest
            // must cover the continuation, not the earlier selection.
            return arm.suffix && arm.block ? coverage.CoversSuffix(arm.entry, *arm.block, root, shared_entries(arm.entry))
                : coverage.Covers(arm.entry, root, shared_entries(arm.entry));
          };
          if (!proven(yes, *consequent, consequent_effects != 0) ||
              !proven(no, *alternate, arm_effects.size() != consequent_effects)) continue;
        }
      }
    }
    // A complete child forwarding its own phi needs a sealed expression.
    // Discovery can propose that fusion, but after rollback the child still
    // owns ordinary edge copies. Keep the enclosing decision as a statement.
    const auto can_forward = [&](const auto& arm) {
      return !arm.child || arm.suffix || !arm.incoming || evaluation.logical_values.empty() ||
          SelectionPrefixAvailable(evaluation, result[*arm.child].branch, construction_mode);
    };
    if (!can_forward(yes) || !can_forward(no)) continue;
    const auto leaves = (yes.child && !yes.incoming ? leaf_counts[*yes.child] : 1) +
        (no.child && !no.incoming ? leaf_counts[*no.child] : 1);
    auto dependency = branch_id;
    for (const auto effect : arm_effects) { dependency = std::max(dependency, effect); }
    for (const auto& arm : {yes, no}) {
      if (arm.construction) {
        const auto& tail = graph.blocks[graph.edges[arm.construction->exit.value].source.value];
        if (tail.op_count) dependency = std::max(dependency, OpId{tail.first_op.value + tail.op_count - 1});
        continue;
      }
      if (arm.child) dependency = std::max(dependency, *result[*arm.child].last_dependency);
      if (!arm.child || arm.suffix) {
        const auto value = std::get<ValueId>(graph.uses[edge_inputs[arm.incoming->value]->value].operand);
        const auto assignment = AssignmentProducer(evaluation, *edge_inputs[arm.incoming->value]);
        if (!assignment && retained(arm.block,value)) continue;
        const auto source = assignment ? *assignment : std::get<OpResult>(graph.values[value.value].origin).op;
        if (!IsSelectionConstant(graph, source)) {
          const auto literal = literal_ends.empty() ? std::nullopt : literal_ends[source.value];
          dependency = std::max(dependency, literal.value_or(source));
        }
      }
    }
    // At most one conditional per branching node in the checked postorder.
    // Keep the result unallocated until the first successful match.
    if (result.empty()) {
      result.reserve(branches);
      leaf_counts.reserve(branches);
    }
    selected[control_id.value] = result.size(); leaf_counts.push_back(leaves);
    for (const auto& arm : {yes, no}) if (arm.child) {
      if (const auto range = arm.predicate_prefix) {
        auto& prefix = result[range->region].original_prefix;
        RequireTree(!prefix, TreeStructureError::kOwnership);
        (prefix.emplace()).resize(range->count);
        std::copy_n(predicate_prefix_roots.begin() + range->first, range->count, prefix->begin());
      }
      auto& nested = result[*arm.child];
      if (arm.suffix) nested.prefix_parent = branch_id;
      else {
        nested.parent = branch_id;
        if (arm.incoming) nested.forwarded = edge_inputs[arm.incoming->value];
      }
    }
    // An enclosing control node can own the continuation statement. The
    // selection still covers its phi when the checked decision joins there
    // and its arms account for every input.
    const bool reaches_join = node.next || (node.decision && SelectionDecisionJoin(graph, control, branch_id) == join);
    result.push_back({TreeLogical::kOr, producer->op, branch_id, merged, *predicate, *alternate,
        node.block, yes.block, no.block, join, yes.incoming, no.incoming, *consequent,
        node.decision ? (node.arms->taken ? node.arms->taken : node.arms->fallthrough) : positive ? node.arms->taken : node.arms->fallthrough,
        node.decision ? (shared_taken ? tail->arms->fallthrough : tail->arms->taken) : positive ? node.arms->fallthrough : node.arms->taken,
        leaves == inputs[merged.value] && reaches_join, {}, dependency});
    result.back().copy_arms = copy_arms;
    if (!arm_effects.empty()) {
      auto& region = result.back();
      region.arm_effects.resize(arm_effects.size());
      std::copy(arm_effects.begin(), arm_effects.end(), region.arm_effects.begin());
      region.consequent_effects = consequent_effects;
    }
    const auto construction_count = static_cast<std::size_t>(yes.construction.has_value()) +
        static_cast<std::size_t>(no.construction.has_value());
    if (construction_count) {
      result.back().constructions.resize(construction_count);
      std::size_t at = 0;
      for (const auto& arm : {yes, no}) if (arm.construction) result.back().constructions[at++] = *arm.construction;
    }
    const auto shared_phi_child = [&](const Path& arm) {
      return arm.child && !arm.suffix && result[*arm.child].merged == merged;
    };
    if (condition_owners.empty() && (condition_count || shared_phi_child(yes) || shared_phi_child(no)) &&
        has_member_arguments()) condition_owners.resize(graph.ops.size());
    if(!condition_owners.empty()) {
      condition_owners[branch_id.value]=branch_id;
      for(std::size_t c=0;c<condition_count;++c) {condition_owners[conditions[c].branch.value]=branch_id;}
      // A shared phi may be partitioned by nested tests as well as a flat
      // decision. Link its actual containment forest; truth projection still
      // proves the kept domain and every original edge independently.
      for(const auto& arm:{yes,no}) if(shared_phi_child(arm))
        condition_owners[result[*arm.child].branch.value]=branch_id;
    }
    std::size_t chained_count=0;
    for(const auto& arm:{yes,no}) for(auto prefix=arm.prefixes;prefix;prefix=predicate_prefixes[*prefix]) {
      if (chained_prefixes.empty()) chained_prefixes.resize(control.nodes.size());
      RequireTree(chained_count<chained_prefixes.size(),TreeStructureError::kOwnership);
      chained_prefixes[chained_count++]=*prefix;
    }
    const auto arm_prefix_count = static_cast<std::size_t>(yes.suffix) + static_cast<std::size_t>(no.suffix)+chained_count;
    if (arm_prefix_count) {
      auto& prefixes = result.back().arm_prefixes; prefixes.resize(arm_prefix_count);
      std::size_t at = 0;
      for (const auto& arm : {yes, no}) if (arm.suffix) prefixes[at++] = result[*arm.child].branch;
      for(std::size_t i=0;i<chained_count;++i) {
        auto& prefix=result[chained_prefixes[i]];
        RequireTree(!prefix.parent && !prefix.prefix_parent,TreeStructureError::kOwnership);
        prefix.prefix_parent=branch_id;prefixes[at++]=prefix.branch;
      }
    }
    if (node.decision) {
      auto& region = result.back();
      region.conditions.resize(condition_count);
      region.condition_blocks.resize(condition_block_count);
      region.prefix_regions.resize(prefix_count);
      region.pending_references.resize(pending_references.size());
      region.original_condition_prefixes.resize(condition_prefixes.size());
      std::copy_n(conditions.begin(), condition_count, region.conditions.begin());
      std::copy_n(condition_blocks.begin(), condition_block_count, region.condition_blocks.begin());
      std::copy_n(prefix_regions.begin(), prefix_count, region.prefix_regions.begin());
      std::ranges::copy(pending_references, region.pending_references.begin());
      std::ranges::copy(condition_prefixes, region.original_condition_prefixes.begin());
      for (const auto prefix : region.prefix_regions) {
        result[*selected[prefix.value]].prefix_parent = branch_id;
      }
      region.last_dependency = std::max(*region.last_dependency, conditions[condition_count - 1].branch);
    }
  }
  return result;
}
std::vector<SelectionRegion> FindNormalSelectionExpressions(const ValueProgram& graph,
    const ControlPlan& control, const EvaluationPlan& evaluation, std::span<const JointSelectionUse> joints, bool committed_joints,
    ConstructionArmDiscovery constructions, std::vector<DiscardedSelection>* discarded) {
  // One peer index for all selected arms, reusing the common exact census,
  // adjacency, operand and effect checker. No per-branch module search.
  const auto indexed = IndexModuleEvaluations(graph, evaluation.modules);
  const auto* modules = std::get_if<ModuleEvaluationIndex>(&indexed);
  if (!modules) {
    const auto error = std::get<EvaluationFailure>(indexed);
    if (error == EvaluationError::kResourceLimit) throw TreeStructureError::kResourceLimit;
    if (error == EvaluationError::kWorkLimit) throw TreeStructureError::kWorkLimit;
    return {};
  }
  if (joints.empty() && committed_joints) joints = evaluation.joint_selection_uses;
  std::optional<MethodOrder> availability;
  const bool verify_constructions =
      constructions == ConstructionArmDiscovery::kPublished && !evaluation.construction_selections.empty();
  auto conditional = FindConditionalExpressions(graph, control, evaluation, *modules, joints,
      constructions, availability, discarded);
  // Discovery publishes selections and may have computed the availability
  // proof. All of its path, argument and coverage indexes have expired.
  if (!verify_constructions) availability.reset();
  auto regions = FindLogicalRegions(graph, control);
  PhaseArena scratch;
  std::pmr::vector<std::optional<std::size_t>> selected{&scratch};
  std::pmr::vector<OpId> prefix_branches{&scratch};
  if (!regions.empty()) {
    selected.resize(graph.ops.size());
    for (std::size_t i = 0; i < conditional.size(); ++i) {
      selected[conditional[i].branch.value] = i;
    }
  }
  std::size_t count = 0;
  for (auto& region : regions) {
    // One owner per branch: a conditional expression already owning it
    // (e.g. an ISFALSE-tested selection) keeps it.
    if (selected[region.branch.value]) continue;
    const auto& boolean = evaluation.operations[region.boolean.value];
    if (boolean.kind != EvaluationKind::kInline ||
        boolean.consumer != graph.ops[region.branch.value].first_use) continue;
    const auto* right = std::get_if<ValueId>(&region.right);
    const auto* producer = right ? std::get_if<OpResult>(&graph.values[right->value].origin) : nullptr;
    if (!producer || !region.evaluate || graph.ops[producer->op.value].block != *region.evaluate ||
        evaluation.operations[producer->op.value].kind != EvaluationKind::kPhiInput) continue;
    const auto& block = graph.blocks[region.evaluate->value];
    bool closed = true;
    prefix_branches.clear();
    auto prefix = region.evaluate_path;
    while (prefix && control.nodes[prefix->value].block != *region.evaluate) {
      const auto& node = control.nodes[prefix->value];
      const auto& range = graph.blocks[node.block.value];
      if (!node.next || !std::holds_alternative<std::monostate>(node.synthetic)) { closed = false; break; }
      std::optional<OpId> branch;
      if (node.arms && range.op_count) {
        branch = OpId{range.first_op.value + range.op_count - 1};
        if (!selected[branch->value]) { closed = false; break; }
        const auto& child = conditional[*selected[branch->value]];
        if (!child.complete_phi || child.parent || child.prefix_parent ||
            child.join != control.nodes[node.next->value].block) { closed = false; break; }
        if (!SelectionPrefixAvailable(evaluation, *branch, constructions)) {
          closed = false;
          break;
        }
        prefix_branches.push_back(*branch);
      }
      for (std::uint32_t i = 0; i < range.op_count; ++i) {
        const OpId id{range.first_op.value + i}; const auto& op = graph.ops[id.value];
        if (op.life != ValueLife::kLive || id == branch || analysis::IsValueOperation<ValueJump>(op.operation)) continue;
        const auto kind = evaluation.operations[id.value].kind;
        if (kind != EvaluationKind::kInline && kind != EvaluationKind::kPredicateSnapshot &&
            kind != EvaluationKind::kAlias && kind != EvaluationKind::kElidedPure &&
            !OwnedGuard(graph, evaluation, *modules, id.value)) closed = false;
      }
      if (!closed) break;
      prefix = node.next;
    }
    for (std::uint32_t j = 0; j < block.op_count; ++j) {
      const auto id = block.first_op.value + j; const auto& op = graph.ops[id];
      if (op.life != ValueLife::kLive || analysis::IsValueOperation<ValueJump>(op.operation)) continue;
      if (evaluation.operations[id].kind != EvaluationKind::kInline && id != producer->op.value &&
          !OwnedGuard(graph, evaluation, *modules, id)) closed = false;
    }
    if (region.keep) {
      const auto& keep = graph.blocks[region.keep->value];
      for (std::uint32_t j = 0; j < keep.op_count; ++j) {
        const auto& op = graph.ops[keep.first_op.value + j];
        if (op.life == ValueLife::kLive && !analysis::IsValueOperation<ValueJump>(op.operation)) closed = false;
      }
    }
    if (closed) {
      region.arm_prefixes.assign(prefix_branches.begin(), prefix_branches.end());
      for (const auto branch : region.arm_prefixes) {
        conditional[*selected[branch.value]].prefix_parent = region.branch;
      }
      if (count != static_cast<std::size_t>(&region - regions.data())) regions[count] = std::move(region);
      ++count;
    }
  }
  if (!count) {
    regions = std::move(conditional);
  } else {
    regions.resize(count);
    regions.insert(regions.end(), std::make_move_iterator(conditional.begin()), std::make_move_iterator(conditional.end()));
  }
  ProjectSelectionLogicals(graph, control, evaluation, regions, joints);
  BindConstructionPrefixes(graph, control, regions);
  if (verify_constructions) {
    const SelectionArmCoverage coverage(graph, evaluation, regions, *modules, availability);
    const auto owned = IndexOwnedSelectionBranches(evaluation, regions);
    std::size_t found = 0, arms = 0;
    for (const auto& region : regions) {
      if (region.constructions.empty()) continue;
      ++found;
      arms += region.constructions.size();
      RequireTree(owned[region.branch.value] == region.merged, TreeStructureError::kOwnership);
      for (const auto& arm : region.constructions) {
        RequireTree(coverage.Covers(arm.entry, arm.producer, region.conditions), TreeStructureError::kOwnership);
      }
    }
    std::size_t expected_arms = 0;
    for (const auto& selection : evaluation.construction_selections) {
      expected_arms += 1 + (ConstructionInput(selection.arms.back()) != nullptr);
    }
    RequireTree(found == evaluation.construction_selections.size() && arms == expected_arms,
                TreeStructureError::kOwnership);
  }
  return regions;
}
}  // namespace
std::vector<std::optional<analysis::WorkBlockId>> IndexSharedDecisionJoins(
    const ControlPlan& control) {
  std::vector<std::optional<analysis::WorkBlockId>> joins;
  for (const auto& node : control.nodes) {
    if (!node.decision || node.decision->join.value >= control.nodes.size()) continue;
    if (joins.empty()) joins.resize(control.nodes.size());
    const auto& decision = *node.decision;
    joins[decision.predicate.value_or(decision.evaluate).value] = control.nodes[decision.join.value].block;
  }
  return joins;
}

std::optional<analysis::WorkBlockId> SelectionDecisionJoin(const analysis::ValueProgram& graph,
    const ControlPlan& control, analysis::OpId predicate,
    std::span<const std::optional<analysis::WorkBlockId>> shared_joins) {
  const auto source = graph.ops[predicate.value].block;
  const auto& block = graph.blocks[source.value];
  if (block.edge_count != analysis::kMaxNormalSuccessors || block.first_edge.value >= control.edges.size()) return {};
  const auto& edge = control.edges[block.first_edge.value];
  if (edge.edge != block.first_edge || edge.owner.value >= control.nodes.size()) return {};
  const auto& branch = control.nodes[edge.owner.value];
  if (branch.block != source || !branch.arms) return {};
  auto join = branch.next;
  if (!join && branch.decision) join = branch.decision->join;
  std::optional<analysis::WorkBlockId> result;
  if (join && join->value < control.nodes.size()) result = control.nodes[join->value].block;
  else if (!join && edge.owner.value < shared_joins.size()) result = shared_joins[edge.owner.value];
  // A shared continuation can enter this predicate at its own merge. The
  // entry phis already exist when the predicate runs and cannot be its result.
  return result == source ? std::nullopt : result;
}

std::vector<SelectionRegion> FindSelectionExpressions(const ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, const ExceptionTreeInput* exceptions,
    std::span<const JointSelectionUse> joints, bool committed_joints, ConstructionArmDiscovery constructions,
    std::vector<DiscardedSelection>* discarded) {
  if (!graph.phases.empty() && control.view == ControlViewKind::kProjection &&
      evaluation.flow == EvaluationFlow::kPhased && control.revision == graph.revision &&
      control.cfg_revision == graph.cfg_revision && evaluation.revision == graph.revision &&
      evaluation.cfg_revision == graph.cfg_revision && evaluation.operations.size() == graph.ops.size()) {
    auto regions = FindPhasedSelections(graph, control, evaluation, exceptions);
    ProjectSelectionLogicals(graph, control, evaluation, regions);
    // Bound regions keep their own paths and truth equations.
    return regions;
  }
  if (!graph.phases.empty() || control.view != ControlViewKind::kNormal ||
      control.revision != graph.revision || control.cfg_revision != graph.cfg_revision ||
      evaluation.flow != EvaluationFlow::kNormal || evaluation.operations.size() != graph.ops.size() ||
      evaluation.revision != graph.revision || evaluation.cfg_revision != graph.cfg_revision) return {};
  RequireTree(!discarded || discarded->empty(), TreeStructureError::kOwnership);
  auto regions = FindNormalSelectionExpressions(graph, control, evaluation, joints, committed_joints, constructions, discarded);
  if (discarded) std::sort(discarded->begin(), discarded->end(), [&](const auto& a, const auto& b) {
    return a.branch < b.branch;
  });
  // Region discovery owns its worklists, CFG indexes and alternate proposals.
  // The caller keeps only the selected regions and their nested storage.
  return regions;
}
std::vector<std::optional<UseId>> FindLogicalLeftInputs(const ValueProgram& graph,
    const EvaluationPlan& evaluation) {
  std::vector<std::optional<UseId>> inputs;
  if (evaluation.flow != EvaluationFlow::kNormal || !evaluation.phis) return inputs;
  // Most phi-bearing methods have no duplicated logical producer. Avoid
  // constructing another control plan when no local ToBoolean can own one.
  bool candidate = false;
  for (const auto& op : graph.ops) {
    const auto* unary = std::get_if<ValueUnary>(&op.operation);
    if (op.life != ValueLife::kLive || !unary || unary->op != UnaryOperator::kToBoolean || op.use_count != 1) continue;
    const auto* value = std::get_if<ValueId>(&graph.uses[op.first_use.value].operand);
    const auto* result = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    if (!result || graph.ops[result->op.value].block != op.block) continue;
    const auto kind = BeforeLogicalFusion(graph, evaluation, result->op.value).kind;
    if (kind == EvaluationKind::kRoot || kind == EvaluationKind::kLogicalLeft) { candidate = true; break; }
  }
  if (!candidate) return inputs;
  auto built = BuildControlPlan(graph);
  const auto* control = std::get_if<ControlPlan>(&built);
  if (!control) {
    const auto error = ControlResultError(built);
    if (error == ControlError::kResourceLimit) throw TreeStructureError::kResourceLimit;
    if (error == ControlError::kWorkLimit) throw TreeStructureError::kWorkLimit;
    return inputs;
  }
  const auto regions = FindSelectionExpressions(graph, *control, evaluation);
  if (regions.empty()) return inputs;
  inputs.resize(graph.ops.size());
  for (const auto& region : regions) {
    const auto* projected = region.consequent && region.logical ? &*region.logical : nullptr;
    if (region.consequent && (!projected || projected->shared_owner || projected->shared_right)) continue;
    const auto& value = graph.values[projected ? projected->value.value : region.left.value];
    const auto* result = std::get_if<OpResult>(&value.origin);
    if (!result) continue;
    const auto& op = graph.ops[result->op.value];
    const auto placement = BeforeLogicalFusion(graph, evaluation, result->op.value);
    if (op.block != region.header || op.order >= graph.ops[region.boolean.value].order ||
        (placement.kind != EvaluationKind::kRoot && placement.kind != EvaluationKind::kLogicalLeft)) continue;
    // The surrounding decision may expose the old logical LHS through a
    // projected conditional. Recheck its exact test and keep occurrences.
    if (projected && placement.kind != EvaluationKind::kLogicalLeft) continue;
    const auto predicate = projected ? projected->input : graph.ops[region.boolean.value].first_use;
    const auto keep = !projected || projected->keep_consequent ? region.keep_input : region.evaluate_input;
    bool saw_predicate = false, saw_keep = false, exclusive = true;
    // Eligible producers belong to distinct headers. Their use chains and
    // trailing header intervals are disjoint; no per-region graph search.
    for (auto id = value.first_use; id; id = graph.uses[id->value].next) {
      const auto& use = graph.uses[id->value];
      if (use.life != ValueLife::kLive) continue;
      if (*id == predicate) { saw_predicate = true; continue; }
      const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
      if (use.owner == decltype(use.owner){region.merged} && edge && *edge == keep &&
          use.role == OperandRole::kPhiInput && use.purpose == ReadPurpose::kOperand && !saw_keep)
        saw_keep = true;
      else exclusive = false;
    }
    if (!exclusive || !saw_predicate || !saw_keep) continue;
    bool clear = true;
    for (auto i = result->op.value + 1; i < region.boolean.value; ++i) {
      const auto& between = graph.ops[i];
      if (between.life != ValueLife::kLive ||
          evaluation.operations[i].kind == EvaluationKind::kCellGuard) continue;
      if (OrderedEvaluation(between) || IsEnvironmentState(between.operation)) clear = false;
    }
    if (clear) inputs[result->op.value] = predicate;
  }
  return inputs;
}
}  // namespace abcd::source
