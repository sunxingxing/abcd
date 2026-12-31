// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include <algorithm>
#include <array>
#include <map>

#include "../analysis/value_edits.h"
#include "assignment_values.h"
#include "checked_read_event.h"
#include "derived_native_protocol.h"
#include "evaluation_disposition.h"
#include "evaluation_liveness.h"
#include "evaluation_plan.h"
#include "exception_result_stages.h"
#include "exception_tree.h"
#include "for_in_evaluation.h"
#include "for_of_evaluation.h"
#include "literal_event_view.h"
#include "literal_field_forest.h"
#include "logical_evaluation.h"
#include "logical_regions.h"
#include "phase_corridor.h"
#include "phase_predicate_prefix.h"
#include "phi_copy_checks.h"
#include <bit>
#include <type_traits>
#include "phased_selection_paths.h"
#include "recovery_scratch.h"
#include "reference_arguments.h"
#include "selection_scope.h"
#include "tree_checks.h"

namespace abcd::source {
namespace {
enum class DiscardedEvent { kOther, kOperand, kRoot, kInterleaved };
// A comma prefix executes only complete eager forests before the first
// ordered event of the selected value or predicate. The ordinary phased
// schedule has already checked each forest's inputs. The selection proof
// still checks the original catch dispatch at the new source owner.
struct DiscardedPhaseOrder {
  std::optional<analysis::OpId> open;
  bool value_started = false;

  DiscardedEvent Observe(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
      analysis::OpId id, analysis::OpId root, const auto& scalar_prefix, bool retained_copy_source = false) {
    const auto& parent = graph.ops[root.value];
    const auto placement = BeforeLogicalFusion(graph, plan, root.value);
    const bool ordered = HasOrderedEffect(graph.ops[id.value]);
    const bool discarded = placement.kind == EvaluationKind::kRoot &&
        !plan.argument_prefixes.Owns(root) && NormalDiscardedExpression(parent, placement) &&
        graph.values[parent.result->value].domain.IsLanguage();
    if (!discarded && !retained_copy_source) {
      if (!ordered) return DiscardedEvent::kOther;
      if (open) return DiscardedEvent::kInterleaved;
      // A retained scalar input is already a candidate for its test's
      // ordered prefix. A discarded forest can follow it in the same
      // prefix; the complete test will still verify both original effects.
      value_started |= !scalar_prefix();
      return DiscardedEvent::kOther;
    }
    if (!ordered && id != root) return DiscardedEvent::kOperand;
    if (value_started || (open && open != root) ||
        (EvaluationMayThrow(graph, plan, id) && !EvaluationMayThrow(graph, plan, root)))
      return DiscardedEvent::kInterleaved;
    if (id != root) {
      open = root;
      return DiscardedEvent::kOperand;
    }
    open.reset();
    return DiscardedEvent::kRoot;
  }
};
// An array operand, staged field or enclosing argument can consume a value through
// a phi even when its other uses are tests of that selection. Demand
// follows original inputs and the decisions that choose between them.
// Discovery proposes operands; scheduling and verification still prove
// ownership, effects and exceptional exits.
enum SelectionDependency : std::uint8_t { kArgumentOrField = 1, kRetainedArgument = 2, kArrayOperand = 4 };
class SelectionDependencies {
 public:
  SelectionDependencies(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
      const ReferenceArguments& arguments, std::span<const SelectionRegion> regions)
      : graph_(graph), plan_(plan), indexed_regions_(regions.size()) {
    using namespace analysis;
    seen_.resize(graph.values.size());
    first_.resize(graph.values.size());
    queue_.resize(graph.values.size());
    for (const auto& region : regions) IndexConditions(region);

    bool has_retained_arguments = false;
    for (std::size_t i = 0; i < graph.uses.size(); ++i) {
      const auto& use = graph.uses[i];
      if (use.life != ValueLife::kLive) continue;
      if (use.role == OperandRole::kPhiInput) {
        if (const auto* owner = std::get_if<ValueId>(&use.owner))
          Link(*owner, UseId{static_cast<std::uint32_t>(i)});
      } else if (use.role == OperandRole::kArgument) {
        const auto operand = ResolveEvaluationOperand(plan, use.operand);
        const auto* value = std::get_if<ValueId>(&operand);
        // An eligible first argument can save a phi with later reads.
        if (value && !arguments.value_roots[value->value] &&
            std::holds_alternative<PhiDefinition>(graph.values[value->value].origin) &&
            arguments.NeedsMemberArgument(graph, plan, use)) {
          seen_[value->value] |= kRetainedArgument;
          has_retained_arguments = true;
        }
      }
    }
    for (std::uint32_t i = 0; i < graph.values.size(); ++i) {
      if (arguments.value_roots[i] && std::holds_alternative<PhiDefinition>(graph.values[i].origin))
        Mark(ValueId{i}, kArgumentOrField);
    }
    if (plan.literals) for (const auto& object : plan.literals->objects) {
      if (object.form != LiteralForm::kStatements) continue;
      for (const auto field : std::span(plan.literals->definitions).subspan(object.first, object.count)) {
        const auto& op = graph.ops[field.value];
        for (const auto& use : std::span(graph.uses).subspan(op.first_use.value, op.use_count)) {
          if (use.role == OperandRole::kStoredValue) MarkUse(use, kArgumentOrField);
        }
      }
    }
    Propagate(kArgumentOrField);
    if (const auto* arrays = ArrayInitializations(plan)) {
      for (const auto input : arrays->selection_order) {
        if (const auto value = SelectedArrayInput(plan, input)) Mark(*value, kArrayOperand);
      }
      Propagate(kArrayOperand);
    }
    if (has_retained_arguments) {
      for (std::uint32_t i = 0; i < seen_.size(); ++i) {
        if (seen_[i] & kRetainedArgument) queue_[queued_++] = ValueId{i};
      }
      Propagate(kRetainedArgument);
    }
  }

  bool Contains(analysis::ValueId value, SelectionDependency domain, std::span<const SelectionRegion> regions) {
    // Discovery only appends certificates here. Link each newly proved
    // decision once and resume demand from the additions whose result is
    // already needed. Previously propagated values need no second walk.
    if (indexed_regions_ != regions.size()) {
      const auto added = regions.subspan(indexed_regions_);
      for (const auto& region : added) IndexConditions(region);
      for (const auto kind : {kArgumentOrField, kRetainedArgument, kArrayOperand}) {
        if (kind == kArrayOperand && !HasArraySelections(plan_)) continue;
        for (const auto& region : added) {
          if (!region.complete_phi || !(seen_[region.merged.value] & kind)) continue;
          for (const auto& condition : region.conditions) {
            MarkUse(graph_.uses[graph_.ops[condition.branch.value].first_use.value], kind);
          }
        }
        Propagate(kind);
      }
      indexed_regions_ = regions.size();
    }
    return (seen_[value.value] & domain) != 0;
  }

  std::size_t RetainedBytes() const {
    return seen_.capacity() * sizeof(seen_.front()) + first_.capacity() * sizeof(first_.front()) +
        queue_.capacity() * sizeof(queue_.front()) + inputs_.capacity() * sizeof(inputs_.front());
  }

 private:
  struct Input { analysis::UseId use; std::uint32_t next; };
  void Link(analysis::ValueId value, analysis::UseId use) {
    if (inputs_.size() == inputs_.capacity()) {
      const auto previous = inputs_.capacity();
      RequireTree(GrowSyntax(inputs_, 1), TreeStructureError::kResourceLimit);
    }
    auto& head = first_[value.value];
    inputs_.push_back({use, head});
    head = static_cast<std::uint32_t>(inputs_.size());
  }

  void IndexConditions(const SelectionRegion& region) {
    if (!region.complete_phi) return;
    for (const auto& condition : region.conditions) {
      Link(region.merged, graph_.ops[condition.branch.value].first_use);
    }
  }

  void Mark(analysis::ValueId value, SelectionDependency domain) {
    auto& seen = seen_[value.value];
    if (seen & domain) return;
    seen |= domain;
    queue_[queued_++] = value;
  }

  void MarkUse(const analysis::OperandUse& use, SelectionDependency domain) {
    const auto operand = ResolveEvaluationOperand(plan_, use.operand);
    if (const auto* value = std::get_if<analysis::ValueId>(&operand)) Mark(*value, domain);
  }

  void Propagate(SelectionDependency domain) {
    for (std::size_t i = 0; i < queued_; ++i) {
      const auto value = queue_[i];
      const auto& definition = graph_.values[value.value];
      if (const auto* result = std::get_if<analysis::OpResult>(&definition.origin)) {
        const auto& op = graph_.ops[result->op.value];
        if (definition.domain.IsLanguage() && PhaseCorridors::ConsumesOperands(op.operation)) {
          for (const auto& use : std::span(graph_.uses).subspan(op.first_use.value, op.use_count)) {
            if (use.life == analysis::ValueLife::kLive && use.purpose == analysis::ReadPurpose::kOperand)
              MarkUse(use, domain);
          }
        }
      }
      for (auto input = first_[value.value]; input; input = inputs_[input - 1].next) {
        MarkUse(graph_.uses[inputs_[input - 1].use.value], domain);
      }
    }
    queued_ = 0;
  }

  const analysis::ValueProgram& graph_;
  const EvaluationPlan& plan_;
  std::size_t indexed_regions_, queued_ = 0;
  std::vector<std::uint8_t> seen_;
  std::vector<std::uint32_t> first_;  // Input index + 1. Zero marks the end.
  std::vector<Input> inputs_;
  std::vector<analysis::ValueId> queue_;
};
}  // namespace
static std::vector<SelectionRegion> DiscoverPhasedPhiSelections(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, std::optional<ReferenceArguments>* arguments, std::vector<std::uint8_t>* repeated_immediates,
    std::vector<analysis::OpId>* literal_roots) {
  using namespace analysis;
  std::vector<SelectionRegion> result;
  if (!evaluation.phis || evaluation.phis->flow != PhiFlow::kPhased) return result;
  const bool expanded_prefix = evaluation.phase_prefix_domain == PhasePrefixDomain::kSelection;
  PhaseArena arm_scratch;
  std::pmr::vector<std::optional<UseId>> inputs{&arm_scratch};
  std::pmr::vector<std::uint32_t> copies{&arm_scratch}, uses{&arm_scratch}, incoming{&arm_scratch};
  std::optional<ReferenceArguments> reference_inputs;
  const auto references = [&]() -> const ReferenceArguments& {
    if (!reference_inputs) reference_inputs.emplace(graph, evaluation, std::span<const std::uint8_t>{},
        ReferenceArgumentCalls::kAllMembers);
    return *reference_inputs;
  };
  const bool native_arms = !evaluation.literal_arm_inputs.empty() || ArrayInitializations(evaluation);
  const auto staged_phi_arm = [&](OpId id) {
    return !evaluation.logical_objects.empty() && evaluation.logical_objects[id.value] &&
        evaluation.operations[id.value].kind == EvaluationKind::kPhiInput;
  };
  const bool borrow_literals = evaluation.literals && !evaluation.literals->objects.empty() &&
      (!native_arms || (!evaluation.logical_objects.empty() &&
        std::any_of(evaluation.literals->objects.begin(), evaluation.literals->objects.end(),
            [&](const auto& object) { return staged_phi_arm(object.allocation); })));
  auto roots = borrow_literals ? IndexPhaseInlineRootsWithLiteralFields(graph, evaluation) :
      IndexPhaseInlineRoots(graph, evaluation);
  inputs.resize(graph.edges.size()); copies.resize(graph.edges.size());
  uses.resize(graph.values.size()); incoming.resize(graph.blocks.size());
  for (const auto& edge : graph.edges) {
    if (edge.kind != FlowEdgeKind::kException) ++incoming[edge.target.value];
  }
  const auto by_value = [&](ValueId left, ValueId right) { return left < right; };
  std::pmr::map<ValueId, bool, decltype(by_value)> exception_consumers(by_value, &arm_scratch);
  const auto exception_only = [&](ValueId value) {
    const auto [memo, fresh] = exception_consumers.try_emplace(value, false);
    if (!fresh) return memo->second;
    bool seen = false;
    for (auto at = graph.values[value.value].first_use; at; at = graph.uses[at->value].next) {
      const auto& use = graph.uses[at->value];
      if (use.life != ValueLife::kLive) continue;
      const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
      if (use.role != OperandRole::kPhiInput || !edge ||
          graph.edges[edge->value].kind != FlowEdgeKind::kException) return false;
      seen = true;
    }
    memo->second = seen;
    return seen;
  };
  std::pmr::map<ValueId, bool, decltype(by_value)> predicate_consumers(by_value, &arm_scratch);
  const auto reads_predicate = [&](ValueId value) {
    const auto [memo, fresh] = predicate_consumers.try_emplace(value, false);
    if (!fresh) return memo->second;
    std::optional<OpId> test;
    for (auto at = graph.values[value.value].first_use; at; at = graph.uses[at->value].next) {
      const auto& use = graph.uses[at->value];
      if (use.life != ValueLife::kLive) continue;
      const auto* owner = std::get_if<OpId>(&use.owner);
      if (!owner) {
        const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
        if (use.role != OperandRole::kPhiInput || !edge ||
            graph.edges[edge->value].kind == FlowEdgeKind::kException) return false;
        continue;
      }
      const auto root = roots[owner->value];
      if (!std::holds_alternative<ValueBranch>(graph.ops[root.value].operation) || (test && *test != root))
        return false;
      test = root;
    }
    memo->second = test.has_value();
    return memo->second;
  };
  for (const auto& bundle : evaluation.phis->bundles) {
    const auto* edge = std::get_if<EdgeId>(&bundle.incoming);
    if (!edge) continue;
    copies[edge->value] = static_cast<std::uint32_t>(bundle.schedule.steps.size());
    if (bundle.expression_input && bundle.schedule.steps.size() == 1 && !bundle.schedule.temporaries) {
      inputs[edge->value] = bundle.expression_input;
      continue;
    }
    if (evaluation.phase_prefix_domain != PhasePrefixDomain::kSelection ||
        copies[edge->value] < 2 || graph.edges[edge->value].kind == FlowEdgeKind::kException) continue;
    const auto& ancestry = references();
    // A leaf carries the complete original bundle. If two destinations lead
    // to member arguments, a value exclusively read on exception ports is an
    // auxiliary copy of this leaf. It stays in the same schedule.
    const auto choose = [&](bool normal_only) -> std::pair<std::optional<UseId>, bool> {
      std::optional<UseId> selected;
      for (std::size_t i = bundle.first; i < std::size_t(bundle.first) + bundle.count; ++i) {
        if (evaluation.phis->projection[i] != PhiCopyUse::kRetained) continue;
        const auto value = evaluation.phis->copies[i].destination;
        if (!ancestry.value_roots[value.value] || (normal_only && exception_only(value))) continue;
        if (selected) return {{}, true};
        selected = evaluation.phis->inputs[i];
      }
      return {selected, false};
    };
    const auto [selected, conflict] = choose(false);
    inputs[edge->value] = conflict ? choose(true).first : selected;
    if (!selected && !conflict) {
      // The immediate consumer can be a predicate in a later field or call
      // expression. Keep every sibling in the same original copy schedule.
      std::optional<UseId> predicate;
      for (std::size_t i = bundle.first; i < std::size_t(bundle.first) + bundle.count; ++i) {
        if (evaluation.phis->projection[i] != PhiCopyUse::kRetained ||
            !reads_predicate(evaluation.phis->copies[i].destination)) continue;
        if (predicate) { predicate.reset(); break; }
        predicate = evaluation.phis->inputs[i];
      }
      inputs[edge->value] = predicate;
    }
    if (inputs[edge->value]) {
      const auto value = std::get<ValueId>(graph.uses[inputs[edge->value]->value].owner);
      const auto writes = std::any_of(bundle.schedule.steps.begin(), bundle.schedule.steps.end(),
          [&](const CopyStep& step) { return step.destination == CopyTarget{value}; });
      if (!writes) inputs[edge->value].reset();
    }
  }
  for (const auto& use : graph.uses) {
    if (use.life == ValueLife::kLive)
      if (const auto* value = std::get_if<ValueId>(&use.owner)) ++uses[value->value];
  }
  std::pmr::vector<std::uint8_t> staged{&arm_scratch};
  staged.resize(graph.ops.size());
  if (evaluation.exceptions && evaluation.exception_stage_domain == ExceptionStageDomain::kOriginal) for (std::size_t i = 0; i < evaluation.exceptions->placements.size(); ++i) {
    const auto* stage = std::get_if<ThrowCopies>(&evaluation.exceptions->placements[i]);
    if (!stage) continue;
    if (StagedCopyCount(*evaluation.exceptions, *evaluation.phis, i)) staged[stage->operation.value] = 1;
  }
  const auto discharged_receiver = [&](OpId id, EvaluationKind kind) {
    return !staged[id.value] && kind == EvaluationKind::kReceiverGuard &&
        InitializedReceiverCheckInput(graph, id).has_value();
  };
  std::optional<LiteralEventView> literal_events;
  if (native_arms) literal_events = BuildLiteralEventView(graph, evaluation);
  // tail is absent for a bare arm: the branch edge enters the join directly.
  struct Arm { std::optional<WorkBlockId> tail; EdgeId edge; SelectionOperand value; ValueId merged;
               std::optional<std::size_t> child = {}; std::size_t leaves = 1; bool pure = true;
               std::optional<UseId> transfer = {}; bool retained_copy = false; };
  const auto Undefined = [&](const SelectionOperand& value) {
    auto operand = std::visit([](const auto& v) -> std::optional<ValueOperand> {
      if constexpr (std::is_same_v<std::decay_t<decltype(v)>, ValueId> || std::is_same_v<std::decay_t<decltype(v)>, SpecialValue>)
        return ValueOperand{v};
      else return std::nullopt;
    }, value);
    if (!operand) return false;
    if (const auto* id = std::get_if<ValueId>(&*operand))
      if (const auto* load = std::get_if<OpResult>(&graph.values[id->value].origin); load && IsSelectionConstant(graph, load->op))
        operand = graph.uses[graph.ops[load->op.value].first_use.value].operand;
    const auto* special = std::get_if<SpecialValue>(&*operand);
    return special && *special == SpecialValue::kUndefined;
  };
  // `a?.b?.c`: an arm may end in an already found selection sharing this join.
  std::pmr::vector<std::uint32_t> header_regions{&arm_scratch};  // region index + 1, only when chains are possible
  std::span<const std::optional<OpId>> prefix_owner;
  std::pmr::vector<std::size_t> region_leaves{&arm_scratch};
  std::pmr::vector<OpId> pending{&arm_scratch};
  std::optional<SelectionDependencies> selection_dependencies;
  std::vector<std::optional<OpId>> predicate_roots;
  std::pmr::vector<std::size_t> prefix_visits{&arm_scratch};
  std::size_t prefix_epoch = 0;
  // Both scalar tests and nested regions over the same phi can belong to one
  // decision that consumes a retained prefix value.
  struct ConditionScope {
    std::optional<SelectionScopeClaim> scalar;
    std::optional<OpId> outer;
  };
  const auto by_branch = [&](OpId left, OpId right) { return left < right; };
  std::optional<std::pmr::map<OpId, ConditionScope, decltype(by_branch)>> condition_owners;
  const auto index_conditions = [&](const SelectionRegion& region) {
    for (const auto& condition : region.conditions) {
      if (condition.branch == region.branch) continue;
      auto& claim = (*condition_owners)[condition.branch].scalar;
      if (!claim) claim.emplace();
      claim->Include(region.branch);
    }
  };
  const auto branch_commit = [&](OpId branch) -> std::optional<WorkBlockId> {
    const auto& before = graph.blocks[graph.ops[branch.value].block.value];
    if (!before.edge_count) return {};
    const auto& edge = graph.edges[before.first_edge.value];
    const auto& commit = graph.phases[edge.target.value];
    if (edge.kind != FlowEdgeKind::kFallthrough || commit.phase != ExceptionPhase::kCommit ||
        commit.operation != branch) return {};
    return edge.target;
  };
  const auto branch_region = [&](OpId branch) -> const SelectionRegion* {
    if (header_regions.empty()) return nullptr;
    const auto commit = branch_commit(branch);
    if (!commit || !header_regions[commit->value]) return nullptr;
    return &result[header_regions[commit->value] - 1];
  };
  const auto enclosing = [&](OpId branch) -> std::optional<OpId> {
    const auto cached = condition_owners->find(branch);
    if (cached != condition_owners->end() && cached->second.outer) return cached->second.outer;
    const auto* child = branch_region(branch);
    if (!child || !child->parent) return {};
    const auto* parent = branch_region(*child->parent);
    return parent && parent->merged == child->merged ? child->parent : std::nullopt;
  };
  const auto condition_owner = [&](OpId branch) -> std::optional<OpId> {
    if (!condition_owners) {
      condition_owners.emplace(by_branch, &arm_scratch);
      for (const auto& region : result) { index_conditions(region); }
    }
    const auto owner = condition_owners->find(branch);
    if (owner != condition_owners->end() && owner->second.scalar) {
      // A scalar claim can compete with a distinct selection at that header.
      const auto commit = branch_commit(branch);
      if (!commit || header_regions.empty() || header_regions[commit->value]) return {};
      const auto scalar = owner->second.scalar->Owner();
      if (!scalar) return {};
      branch = *scalar;
    }
    // A parent can subsequently become an arm of a larger decision. Compress
    // only confirmed same-phi parent links; the stored root can keep growing.
    auto root = branch;
    while (const auto parent = enclosing(root)) root = *parent;
    for (auto cursor = branch; cursor != root;) {
      const auto next = enclosing(cursor);
      RequireTree(next.has_value(), TreeStructureError::kOwnership);
      (*condition_owners)[cursor].outer = root;
      cursor = *next;
    }
    return root;
  };
  const auto predicate_branch = [&](OpId consumer) -> std::optional<OpId> {
    if (!predicate_roots.empty() && predicate_roots[consumer.value])
      return predicate_roots[consumer.value];
    const auto root = roots[consumer.value];
    if (std::holds_alternative<ValueBranch>(graph.ops[root.value].operation)) return root;
    return prefix_owner.empty() ? std::nullopt : prefix_owner[root.value];
  };
  const auto is_forwarded_input = [&](UseId at) {
    const auto& use = graph.uses[at.value];
    const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
    return use.role == OperandRole::kPhiInput && edge &&
        graph.edges[edge->value].kind != FlowEdgeKind::kException && inputs[edge->value] == at;
  };
  const auto copy_input = [&](UseId output) -> std::optional<UseId> {
    // The original observation still owns this edge. Removed register
    // aliases can precede it without changing the scheduled copy's result.
    const auto operand = ResolveEvaluationOperand(evaluation, graph.uses[output.value].operand);
    const auto* value = std::get_if<ValueId>(&operand);
    const auto* result = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    if (!result) return {};
    const auto& copy = graph.ops[result->op.value];
    if (copy.life != ValueLife::kLive || !std::holds_alternative<ValueCopy>(copy.operation) ||
        !CanErasePureOp(copy) || copy.result != *value || copy.use_count != 1) return {};
    const auto placement = BeforeLogicalFusion(graph, evaluation, result->op.value);
    if ((placement.kind != EvaluationKind::kInline && placement.kind != EvaluationKind::kPhiInput) ||
        placement.consumer != output) return {};
    return copy.first_use;
  };
  const auto by_use = [&](UseId left, UseId right) { return left < right; };
  std::pmr::map<UseId, UseId, decltype(by_use)> copied_forwarding(by_use, &arm_scratch);
  const auto forwarding_origin = [&](UseId leaf) {
    auto input = copy_input(leaf);
    if (!input) return leaf;
    // The exact consumer is part of each hop, so distinct leaves cannot
    // traverse the same copy. Repeated candidates borrow the same terminal
    // proof while this graph and its placements remain fixed.
    const auto [entry, fresh] = copied_forwarding.try_emplace(leaf, leaf);
    if (fresh) {
      for (std::size_t n = 0; input && n < graph.ops.size(); ++n) {
        const auto next = copy_input(*input);
        if (!next) entry->second = *input;
        input = next;
      }
    }
    return entry->second;
  };
  const auto copied_forwarded_input = [&](UseId first, OpId copy) {
    const auto placement = BeforeLogicalFusion(graph, evaluation, roots[copy.value].value);
    return placement.kind == EvaluationKind::kPhiInput && placement.consumer &&
        is_forwarded_input(*placement.consumer) && forwarding_origin(*placement.consumer) == first;
  };
  struct PredicateConsumer {
    OpId branch;
    std::size_t forwarded;
    std::optional<OpId> consumer;
  };
  enum class PredicateObservations : std::uint8_t { kSingle, kForwarded, kArm };
  std::optional<CanonicalUses> canonical_uses;
  const auto source_uses = [&]() -> const CanonicalUses& {
    if (!canonical_uses) canonical_uses.emplace(graph, evaluation);
    return *canonical_uses;
  };
  const auto argument_call = [&](ValueId value) -> std::optional<OpId> {
    const auto& visible = source_uses();
    const auto input = visible.heads[value.value];
    if (!input || visible.next[input->value]) return {};
    return references().ArgumentCall(graph.uses[input->value]);
  };
  const auto arm_input = [&](OpId reader) -> std::optional<UseId> {
    const auto placement = BeforeLogicalFusion(graph, evaluation, roots[reader.value].value);
    return placement.kind == EvaluationKind::kPhiInput ? placement.consumer : std::nullopt;
  };
  // Find the original test. A retained arm can also forward its tested
  // value or read it while producing an incoming operand. Both observations
  // must belong to the same known decision. The operand interval and scope
  // proofs still check evaluation order, exceptions and the retained reads.
  const auto predicate_consumer = [&](ValueId value, PredicateObservations domain, const CanonicalUses* canonical = nullptr)
      -> std::optional<PredicateConsumer> {
    const auto first = canonical ? canonical->heads[value.value] : graph.values[value.value].first_use;
    const auto next_use = [&](UseId input) {
      return canonical ? canonical->next[input.value] : graph.uses[input.value].next;
    };
    const bool permit_forwarding = domain != PredicateObservations::kSingle;
    std::optional<OpId> consumer, first_branch, shared_owner;
    std::size_t forwarded = 0;
    bool reads_in_arm = false;
    for (auto at = first; at; at = next_use(*at)) {
      const auto& use = graph.uses[at->value];
      if (use.life != ValueLife::kLive) continue;
      if (const auto* owner = std::get_if<OpId>(&use.owner)) {
        // A copy owned by a phi observation preserves that same original
        // edge. It is not a competing predicate reading the saved value.
        if (permit_forwarding && std::holds_alternative<ValueCopy>(graph.ops[owner->value].operation) &&
            copied_forwarded_input(*at, *owner)) {
          ++forwarded;
          continue;
        }
        if (domain == PredicateObservations::kArm && arm_input(*owner) && !predicate_branch(*owner)) {
          reads_in_arm = true;
          continue;
        }
        if (!consumer) {
          consumer = *owner;
          continue;
        }
        if (!permit_forwarding) return {};
        if (!first_branch) first_branch = predicate_branch(*consumer);
        const auto next = predicate_branch(*owner);
        if (!first_branch || !next) return {};
        if (*next == *first_branch) continue;
        if (!shared_owner) shared_owner = condition_owner(*first_branch);
        if (!shared_owner || condition_owner(*next) != shared_owner) return {};
        continue;
      }
      if (!permit_forwarding || !is_forwarded_input(*at)) return {};
      ++forwarded;
    }
    if (reads_in_arm) {
      if (!consumer || header_regions.empty()) return {};
      const auto test = first_branch ? first_branch : predicate_branch(*consumer);
      const auto owner = shared_owner ? shared_owner : test ? condition_owner(*test) : std::nullopt;
      const auto commit = owner ? branch_commit(*owner) : std::nullopt;
      if (!commit || !header_regions[commit->value]) return {};
      const auto& region = result[header_regions[commit->value] - 1];
      const auto owns_input = [&](std::optional<EdgeId> edge, UseId input) {
        return edge && inputs[edge->value] == input;
      };
      // A second pass runs only when an arm reads the value. Check original
      // incoming occurrences individually. A different arm that shares the
      // same Phi does not supply evidence for this decision.
      for (auto at = first; at; at = next_use(*at)) {
        const auto& use = graph.uses[at->value];
        const auto* reader = std::get_if<OpId>(&use.owner);
        if (use.life != ValueLife::kLive || !reader || predicate_branch(*reader)) continue;
        const auto input = arm_input(*reader);
        if (!input || (std::holds_alternative<ValueCopy>(graph.ops[reader->value].operation) &&
                       copied_forwarded_input(*at, *reader))) continue;
        if (!owns_input(region.keep_input, *input) && !owns_input(region.evaluate_input, *input)) return {};
      }
      return PredicateConsumer{*owner, forwarded, {}};
    }
    if (shared_owner) return PredicateConsumer{*shared_owner, forwarded, {}};
    if (consumer && !first_branch)
      if (const auto branch = predicate_branch(*consumer)) return PredicateConsumer{*branch, forwarded, consumer};
    return {};
  };
  // A raw phi use can be a discarded pure copy alongside the real test.
  // Both arm and condition discovery must see the same checked occurrences.
  // Keep the edge-specific proof first, then consult the shared alias index.
  const auto prefix_predicate = [&](ValueId value, PredicateObservations domain) {
    auto target = predicate_consumer(value, domain);
    if (!target && expanded_prefix) target = predicate_consumer(value, domain, &source_uses());
    return target;
  };
  struct PredicateTransport { PredicateConsumer consumer; ValueId saved; OpId copy; };
  const auto transported_predicate = [&](ValueId value, PredicateObservations domain)
      -> std::optional<PredicateTransport> {
    const auto& visible = source_uses();
    std::optional<OpId> decision, carrier;
    for (auto at = visible.heads[value.value]; at; at = visible.next[at->value]) {
      const auto* reader = std::get_if<OpId>(&graph.uses[at->value].owner);
      if (!reader) return {};
      if (const auto branch = predicate_branch(*reader)) {
        const auto scope = condition_owner(*branch);
        if (!scope || (decision && decision != scope)) return {};
        decision = scope;
        continue;
      }
      const auto& copy = graph.ops[reader->value];
      if (carrier || !copy.result || copy.use_count != 1 ||
          !std::holds_alternative<ValueCopy>(copy.operation) || !CanErasePureOp(copy)) return {};
      carrier = *reader;
    }
    if (!carrier) return {};
    const auto saved = *graph.ops[carrier->value].result;
    auto test = predicate_consumer(saved, domain, &visible);
    if (!test || (decision && condition_owner(test->branch) != decision)) return {};
    if (decision) test->branch = *decision;
    return PredicateTransport{*test, saved, *carrier};
  };
  const auto assignment_predicate = [&](const SelectionRegion& region) -> std::optional<PredicateConsumer> {
    if (evaluation.assignment_values.empty() || evaluation.phase_selections.empty()) return {};
    const auto* selected = FindPhaseSelectionOperand(graph, evaluation, region.branch);
    if (!selected || !selected->input || selected->value != region.merged) return {};
    const auto* store = std::get_if<OpId>(&selected->owner);
    if (!store || graph.uses[selected->input->value].role != OperandRole::kStoredValue) return {};
    // The sealed selection supplies the store. Its checked assignment use,
    // rather than the copy into the store, supplies the predicate.
    const auto input = evaluation.operations[store->value].consumer;
    if (!input || AssignmentProducer(evaluation, *input) != *store) return {};
    const auto* owner = std::get_if<OpId>(&graph.uses[input->value].owner);
    const auto branch = owner ? predicate_branch(*owner) : std::nullopt;
    return branch ? std::optional{PredicateConsumer{*branch, 0, *owner}} : std::nullopt;
  };
  const auto by_edge = [&](EdgeId left, EdgeId right) { return left < right; };
  std::optional<std::pmr::map<EdgeId, SelectionScopeClaim, decltype(by_edge)>> arm_owners;
  const auto index_arms = [&](const SelectionRegion& region) {
    const auto include = [&](std::optional<EdgeId> edge) {
      if (edge) (*arm_owners)[*edge].Include(region.branch);
    };
    include(region.keep_input); include(region.evaluate_input);
    for (const auto& condition : region.conditions) { include(condition.shared_input); }
  };
  const auto owns_forwarding = [&](const SelectionRegion& test, ValueId value, std::size_t expected) {
    const auto observed = ResolveEvaluationValue(evaluation, value);
    const auto exact_input = [&](std::optional<EdgeId> edge) {
      if (!edge || !inputs[edge->value]) return false;
      const auto origin = forwarding_origin(*inputs[edge->value]);
      const auto* source = std::get_if<ValueId>(&graph.uses[origin.value].operand);
      // The original edge remains the observer even when its operand is a
      // different register spelling of the same checked retained value.
      return source && ResolveEvaluationValue(evaluation, *source) == observed;
    };
    std::size_t count = exact_input(test.keep_input) + exact_input(test.evaluate_input);
    for (const auto& condition : test.conditions) {
      count += exact_input(condition.shared_input);
    }
    if (count == expected) return true;
    const bool nested = std::holds_alternative<SelectionChild>(test.right) ||
        (test.consequent && std::holds_alternative<SelectionChild>(*test.consequent));
    if (count > expected || !nested) return false;
    // A nested arm can own the keep edge. Index existing edge claims once,
    // then follow only this value's forwarding uses. Rewalking a subtree for
    // each tested value would revisit unrelated arms of a large decision.
    if (!arm_owners) {
      arm_owners.emplace(by_edge, &arm_scratch);
      for (const auto& region : result) { index_arms(region); }
    }
    const auto& visible = source_uses();
    count = 0;
    for (auto at = visible.heads[observed.value]; at; at = visible.next[at->value]) {
      const auto& use = graph.uses[at->value];
      const auto* reader = std::get_if<OpId>(&use.owner);
      const auto input = reader && std::holds_alternative<ValueCopy>(graph.ops[reader->value].operation) ?
          arm_input(*reader) : at;
      if (!input || !is_forwarded_input(*input) || forwarding_origin(*input) != *at) continue;
      const auto edge = std::get<EdgeId>(*graph.uses[input->value].incoming);
      const auto claim = arm_owners->find(edge);
      const auto branch = claim == arm_owners->end() ? std::nullopt : claim->second.Owner();
      if (branch && condition_owner(*branch) == test.branch) ++count;
    }
    return count == expected;
  };
  std::vector<OpId> eager_roots;
  std::pmr::vector<std::optional<UseId>> observations{&arm_scratch};
  struct UniqueArmOwner {
    std::optional<OpId> allocation;
    bool shared = false;
    void Observe(OpId array) {
      shared |= allocation.has_value();
      allocation = array;
    }
    std::optional<OpId> Unique() const { return shared ? std::nullopt : allocation; }
  };
  std::pmr::vector<UniqueArmOwner> array_phi_roots{&arm_scratch}, array_transports{&arm_scratch};
  if (expanded_prefix && HasArraySelections(evaluation) && !evaluation.literal_arm_inputs.empty()) {
    const auto& arrays = *ArrayInitializations(evaluation);
    for (const auto& array : arrays.arrays) {
      const auto phi = evaluation.literal_arm_inputs[array.allocation.value];
      const auto& placement = evaluation.operations[array.allocation.value];
      if (!phi || placement.kind != EvaluationKind::kPhiInput || placement.consumer != phi || !array.selected_inputs) continue;
      if (array_phi_roots.empty()) array_phi_roots.resize(graph.values.size());
      for (const auto input : arrays.Selections(array)) {
        const auto value = *SelectedArrayInput(evaluation, input);
        array_phi_roots[value.value].Observe(array.allocation);
        // A selected array input can observe a retained register copy. The
        // array plan names the exact consuming occurrence; the selection
        // verifier still checks the copy and all of its original uses.
        const auto copy = EvaluationProducer(graph, evaluation, input);
        if (!copy) continue;
        const auto& op = graph.ops[copy->value];
        if (!std::holds_alternative<ValueCopy>(op.operation) || op.use_count != 1 || !CanErasePureOp(op) ||
            ResolveEvaluationOperand(evaluation, graph.uses[op.first_use.value].operand) != ValueOperand{value}) continue;
        if (array_transports.empty()) array_transports.resize(graph.ops.size());
        array_transports[copy->value].Observe(array.allocation);
      }
    }
  }
  const auto phi_producer = [&](ValueId value) -> std::optional<OpId> {
    // A member call consumes the selected base through a lookup and its VM
    // receiver. Follow pure copies to prove they form one source reference.
    if (HasArraySelections(evaluation)) {
      const auto first = graph.values[value.value].first_use;
      const auto second = first ? graph.uses[first->value].next : std::nullopt;
      if (second && !graph.uses[second->value].next) {
        for (auto id : {*first, *second}) {
          const auto& use = graph.uses[id.value];
          if (use.role != OperandRole::kReceiver || !IsMemberReceiver(graph, evaluation, use, true)) continue;
          const auto call = std::get<OpId>(use.owner);
          const auto member = MemberProperty(graph, evaluation, call);
          if (member &&
              BeforeLogicalFusion(graph, evaluation, call.value).kind == EvaluationKind::kPhiInput)
            return call;
        }
      }
    }
    if (!array_phi_roots.empty()) {
      if (const auto array = array_phi_roots[value.value].Unique()) return array;
    }
    if (eager_roots.empty()) {
      observations.resize(graph.values.size());
      eager_roots = ScopedExpressionRoots(graph, evaluation, observations, expanded_prefix ? &source_uses() : nullptr);
    }
    const auto use = observations[value.value];
    const auto* owner = use ? std::get_if<OpId>(&graph.uses[use->value].owner) : nullptr;
    if (!owner) return {};
    const auto projected = roots[owner->value];
    if (staged_phi_arm(projected)) return projected;
    const auto root = eager_roots[owner->value];
    if (BeforeLogicalFusion(graph, evaluation, root.value).kind == EvaluationKind::kPhiInput) return root;
    // A sealed literal can supply an argument of the Phi input producer.
    // Its field's scoped root stops at the definition, while the literal
    // projection retains the exact path through the allocation and call.
    return BeforeLogicalFusion(graph, evaluation, projected.value).kind == EvaluationKind::kPhiInput
        ? std::optional{projected} : std::nullopt;
  };
  const auto eager_callee = [&](OpId producer) -> std::optional<OpId> {
    if (const auto property = MemberProperty(graph, evaluation, producer)) return property;
    const auto& op = graph.ops[producer.value];
    const auto* invoke = std::get_if<ValueInvoke>(&op.operation);
    if (!invoke || invoke->receiver == InvokeReceiver::kExplicit) return {};
    // A direct import call has no member reference, but its binding read
    // still precedes the arguments in the eager operand.
    const auto read = EvaluationProducer(graph, evaluation, op.first_use);
    return read && std::holds_alternative<ValueModuleRead>(graph.ops[read->value].operation)
        ? read : std::nullopt;
  };
  // Group internal literal writes and checked reads with the producing
  // expression before counting external consumers. Discovery only proposes
  // ownership. Operand replay still proves ordering, coverage and exceptions.
  const auto prefix_root = [&](OpId id) {
    const auto root = roots[id.value];
    if (literal_events) {
      const auto& event = literal_events->events[root.value];
      if (event) return roots[event->allocation.value];
    }
    return root;
  };
  std::pmr::vector<UniqueArmOwner> prefix_consumers{&arm_scratch};
  const auto prefix_consumer = [&](OpId id) -> std::optional<OpId> {
    if (prefix_consumers.empty()) {
      prefix_consumers.resize(graph.ops.size());
      const auto& visible = source_uses();
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        const auto& op = graph.ops[i];
        if (!op.result || roots[i].value != i || BeforeLogicalFusion(graph, evaluation, i).kind != EvaluationKind::kRoot) continue;
        const auto value = ResolveEvaluationValue(evaluation, *op.result);
        if (value != *op.result) continue;
        for (auto at = visible.heads[value.value]; at; at = visible.next[at->value]) {
          const auto* owner = std::get_if<OpId>(&graph.uses[at->value].owner);
          if (!owner) { prefix_consumers[i].shared = true; break; }
          if (prefix_root(*owner).value == i ||
              BeforeLogicalFusion(graph, evaluation, owner->value).kind == EvaluationKind::kModuleGuard) continue;
          prefix_consumers[i].Observe(eager_roots[owner->value]);
        }
      }
    }
    return prefix_consumers[prefix_root(id).value].Unique();
  };
  const auto belongs_to_operand = [&](OpId id, OpId producer, std::optional<OpId> callee) {
    if ((!eager_roots.empty() && eager_roots[id.value] == producer) ||
        (staged_phi_arm(producer) && roots[id.value] == producer) || roots[id.value] == callee ||
        (!array_transports.empty() && array_transports[id.value].Unique() == producer)) return true;
    if (!eager_roots.empty() && expanded_prefix && prefix_consumer(id) == producer) return true;
    if (array_phi_roots.empty() || !evaluation.literal_arm_inputs[producer.value]) return false;
    const auto& event = literal_events->events[id.value];
    return event && event->allocation == producer;
  };
  const auto blocked_argument = [&](ValueId value) {
    const auto& ancestry = references();
    for (auto at = graph.values[value.value].first_use; at; at = graph.uses[at->value].next) {
      const auto& use = graph.uses[at->value];
      if (use.life == ValueLife::kLive && ancestry.NeedsMemberArgument(graph, evaluation, use)) return true;
    }
    return false;
  };
  const auto selection_dependency = [&](ValueId value, SelectionDependency demand) {
    if (!selection_dependencies)
      selection_dependencies.emplace(graph, evaluation, references(), result);
    return selection_dependencies->Contains(value, demand, result);
  };
  const auto array_dependency = [&](ValueId value) {
    return HasArraySelections(evaluation) && selection_dependency(value, kArrayOperand);
  };
  // An assignment result can carry this selection to a later predicate.
  // Operand placement still has to tie the RHS and the result read to the
  // same verified store and close the enclosing reference interval.
  const auto assigned_observation = [&](ValueId value) {
    if (evaluation.assignment_values.empty()) return false;
    for (auto input = graph.values[value.value].first_use; input; input = graph.uses[input->value].next) {
      if (evaluation.assignment_values[input->value]) return true;
    }
    return false;
  };
  // An arm can forward an original available binding or immediate. Resolve
  // verified copy aliases once and keep the exact phi and exception edges.
  const auto forwarded = [&](std::optional<WorkBlockId> tail, EdgeId edge,
                             bool pure = true) -> std::optional<Arm> {
    if (!inputs[edge.value]) return {};
    const auto& use = graph.uses[inputs[edge.value]->value];
    const auto* merged = std::get_if<ValueId>(&use.owner);
    const auto resolved = ResolveEvaluationOperand(evaluation, use.operand);
    const auto* retained = std::get_if<ValueId>(&resolved);
    if (!merged || !retained) return {};
    if (HasForwardableSelectionValue(graph, evaluation, *retained))
      return Arm{tail, edge, SelectionSnapshot{*retained}, *merged, {}, 1, pure};
    if (const auto* result = std::get_if<OpResult>(&graph.values[retained->value].origin)) {
      const auto& carrier = graph.ops[result->op.value];
      const auto placement = BeforeLogicalFusion(graph, evaluation, result->op.value);
      if (placement.kind == EvaluationKind::kPhiInput && placement.consumer == inputs[edge.value] &&
          std::holds_alternative<ValueCopy>(carrier.operation) && CanErasePureOp(carrier))
        return Arm{tail, edge, *retained, *merged, {}, 1, pure};
    }
    return {};
  };
  std::pmr::vector<OpId> phi_roots{&arm_scratch};
  std::pmr::vector<OpId> arm_effects(&arm_scratch);
  std::pmr::vector<OpId> copy_sources(&arm_scratch);
  const auto copy_arm_effects = [&](EdgeId edge, std::size_t first) {
    if (first == arm_effects.size()) return true;
    const auto& bundles = evaluation.phis->bundles;
    const auto bundle = std::lower_bound(bundles.begin(), bundles.end(), IncomingKey{edge},
        [&](const PhiBundle& item, const IncomingKey& key) {
          return IncomingLess(item.incoming, key);
        });
    RequireTree(bundle != bundles.end() && SameIncoming(bundle->incoming, IncomingKey{edge}),
        TreeStructureError::kOwnership);
    copy_sources.clear();
    for (const auto& step : bundle->schedule.steps) {
      const auto* operand = std::get_if<ValueOperand>(&step.source);
      if (!operand) continue;
      const auto canonical = ResolveEvaluationOperand(evaluation, *operand);
      const auto* value = std::get_if<ValueId>(&canonical);
      const auto* result = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
      if (result) copy_sources.push_back(result->op);
    }
    const auto less = [&](OpId a, OpId b) { return a < b; };
    std::sort(copy_sources.begin(), copy_sources.end(), less);
    // Bind every retained root to an actual scheduled source. Discarded
    // forests already own their exact interval and contribute only effects.
    // Both kinds execute before a copy can overwrite a live destination.
    for (const auto root : std::span{arm_effects}.subspan(first)) {
      if (NormalDiscardedExpression(graph.ops[root.value], evaluation.operations[root.value])) continue;
      if (!evaluation.operations[root.value].temporary ||
          !std::binary_search(copy_sources.begin(), copy_sources.end(), root, less)) return false;
    }
    return true;
  };
  std::pmr::map<ValueId, std::optional<UseId>, decltype(by_value)> child_transfers(by_value, &arm_scratch);
  const auto child_transfer = [&](const SelectionRegion& inner) -> std::optional<UseId> {
    if (!inner.complete_phi || inner.copy_arms) return {};
    const auto [cached, fresh] = child_transfers.try_emplace(inner.merged);
    if (!fresh) return cached->second;
    std::optional<UseId> input;
    for (auto at = graph.values[inner.merged.value].first_use; at; at = graph.uses[at->value].next) {
      const auto& use = graph.uses[at->value];
      if (use.life != ValueLife::kLive) continue;
      if (input || !is_forwarded_input(*at) || !std::holds_alternative<ValueId>(use.owner)) return {};
      input = *at;
    }
    if (!input) return {};
    const auto outgoing = std::get<EdgeId>(*graph.uses[input->value].incoming);
    if (copies[outgoing.value] != 1) return {};
    // The distinct child phi only forwards to the enclosing phi. Between
    // them, the original join must reach the copy once through inert phases.
    // Reject a second entry so different joins cannot rescan a common tail.
    for (auto at = inner.join;;) {
      const auto& block = graph.blocks[at.value];
      if (block.edge_count != 1 || graph.phases[at.value].phase == ExceptionPhase::kCatch)
        return {};
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        const OpId id{block.first_op.value + i};
        const auto& op = graph.ops[id.value];
        if (op.life != ValueLife::kLive) continue;
        const auto placement = BeforeLogicalFusion(graph, evaluation, id.value).kind;
        if (staged[id.value] || HasOrderedEffect(op) ||
            (placement != EvaluationKind::kAlias && placement != EvaluationKind::kElidedPure &&
             !std::holds_alternative<ValueJump>(op.operation) &&
             !std::holds_alternative<ValueNop>(op.operation))) return {};
      }
      const auto edge = block.first_edge;
      const auto& link = graph.edges[edge.value];
      if (link.kind == FlowEdgeKind::kException) return {};
      if (edge == outgoing) return cached->second = input;
      if (copies[edge.value] || link.target == inner.join || incoming[link.target.value] != 1) return {};
      at = link.target;
    }
  };
  bool missing_arm_prefix = false;
  const auto arm = [&](EdgeId entry, std::size_t first_incoming, bool nest,
                       std::vector<std::size_t>& prefixes, bool& requires_consumer) -> std::optional<Arm> {
    auto at = graph.edges[entry.value].target;
    std::optional<OpId> producer;
    std::optional<OpId> expected_predicate, expected_producer;
    std::optional<OpId> expected_transport;
    std::optional<std::pair<ValueId, std::size_t>> expected_forwarding;
    bool from_join = false;
    bool pure = true;
    const auto first_effect = arm_effects.size();
    const bool retained_copies = !nest && expanded_prefix;
    bool retained_effect = false;
    bool borrowed_literal = false;
    DiscardedPhaseOrder discard_order;
    pending.clear();
    phi_roots.clear();
    // Optimized code may leave an arm as only the branch edge into the join
    // (its register move was removed); it can forward an available value only.
    if (copies[entry.value]) return forwarded(std::nullopt, entry);
    // Follow original normal edges only for candidate discovery, while
    // retaining every exception edge in the authoritative graph. Single-entry
    // tails stop at the first phi edge, merge, nested branch or catch entry;
    // different candidate arms cannot rescan a shared suffix.
    for (std::size_t visited = 0; visited < graph.blocks.size(); ++visited) {
      const auto& block = graph.blocks[at.value];
      if ((!from_join && incoming[at.value] != (visited == 0 ? first_incoming : 1)) ||
          graph.phases[at.value].phase == ExceptionPhase::kCatch) return {};
      from_join = false;
      if (nest && header_regions[at.value]) {
        if (discard_order.open || arm_effects.size() != first_effect) return {};
        // An arm may start evaluating the enclosing predicate before this
        // selection supplies an operand of it.
        const auto index = header_regions[at.value] - 1; const auto& inner = result[index];
        const auto into = inner.evaluate_input ? inner.evaluate_input : inner.keep_input;
        if (inner.parent || inner.prefix_parent || !into || expected_transport) return {};
        if (expected_forwarding) {
          if (inner.branch != expected_predicate ||
              !owns_forwarding(inner, expected_forwarding->first, expected_forwarding->second)) return {};
          requires_consumer = true;
        }
        // The operand and Reference proofs still own evaluation and the
        // saved value's availability at every original occurrence.
        const bool complete_prefix = inner.complete_phi && expanded_prefix;
        auto predicate = complete_prefix ? prefix_predicate(inner.merged, PredicateObservations::kArm) : std::nullopt;
        auto observed = inner.merged;
        std::optional<OpId> transport;
        if (complete_prefix && !predicate) {
          // A register save can carry the remaining tests and kept edge,
          // while another observation belongs directly to the same decision.
          // Account for all original reads. The arm still has to visit the
          // exact save, tests and kept edge at their original sites.
          if (const auto carried = transported_predicate(inner.merged, PredicateObservations::kArm)) {
            predicate = carried->consumer;
            observed = carried->saved;
            transport = carried->copy;
          }
        }
        if (complete_prefix && !predicate) predicate = assignment_predicate(inner);
        const auto consumer = predicate ? std::optional{predicate->branch} : std::nullopt;
        const auto eager = !consumer && inner.complete_phi && evaluation.phase_prefix_domain == PhasePrefixDomain::kSelection
            ? phi_producer(inner.merged) : std::nullopt;
        // Earlier operands may already identify the arm's producer before an
        // intermediate predicate. Keep that obligation until its actual
        // consumer is reached. It cannot terminate at a different Phi.
        if (producer && !consumer && producer != eager) return {};
        // The callee of this same eager producer can already have been read
        // when an argument still owes a predicate of its own. The next
        // complete selection identifies that producer through its exact use.
        auto prefix_producer = eager;
        if (!prefix_producer && consumer && *consumer != inner.branch && !pending.empty()) {
          const auto* test = branch_region(*consumer);
          if (test && test->complete_phi) prefix_producer = phi_producer(test->merged);
        }
        const auto callee = prefix_producer ? eager_callee(*prefix_producer) : std::nullopt;
        const auto* continuation = consumer && !pending.empty()
            ? FindPhaseSelectionOperand(graph, evaluation, *consumer) : nullptr;
        const PhaseSelectionOperand* argument = nullptr;
        if ((eager || (predicate && predicate->consumer)) && !pending.empty() && !evaluation.phase_selections.empty()) {
          const auto* selected = FindPhaseSelectionOperand(graph, evaluation, inner.branch);
          const auto* reference = selected ? std::get_if<PhaseCallReference>(&selected->owner) : nullptr;
          // The selected call can supply the next test or the eager Phi
          // input. Its sealed arguments own their earlier effects in either
          // case, including literal operands whose local roots stop short of
          // the call. The enclosing arm still proves its original edge.
          if (reference && selected->value == inner.merged &&
              (reference->call == eager || (predicate && predicate->consumer &&
                  (reference->call == predicate->consumer || selected->transport == predicate->consumer))))
            argument = selected;
        }
        // Before the inner argument has a sealed Reference, its single
        // canonical observation can still identify the call driving this test.
        // The original argument forest follows register transports. Propose
        // only that call's lookup here; the operand verifier must still prove
        // the Reference and its enclosing selection together.
        std::optional<OpId> argument_lookup;
        if (!argument && expanded_prefix && consumer && complete_prefix && !pending.empty()) {
          const auto call = argument_call(inner.merged);
          if (call && predicate_branch(*call) == consumer) {
            const auto lookup = MemberProperty(graph, evaluation, *call);
            if (lookup && !PhasedMemberReferencePlaced(graph, evaluation, *call, *lookup))
              argument_lookup = lookup;
          }
        }
        const auto reference_prefix = [&](const PhaseSelectionOperand* owner, OpId id) {
          const auto* reference = owner ? std::get_if<PhaseCallReference>(&owner->owner) : nullptr;
          if (!reference) return false;
          if (evaluation.phase_prefixes[id.value] == owner->branch) return true;
          if (const auto input = evaluation.phase_references[id.value]) {
            const auto& use = graph.uses[input->value];
            const auto* call = std::get_if<OpId>(&use.owner);
            // A checked invocation in the test prefix owns its local callee
            // read, even when the original placement index sees a saved root.
            if (!call) return false;
            if (*call == reference->call) return true;
            if (use.role == OperandRole::kCallee && evaluation.phase_prefixes[call->value] == owner->branch) {
              requires_consumer = true;
              return true;
            }
          }
          return false;
        };
        const auto decides = [&](OpId id) {
          if (id == inner.branch) return true;
          for (const auto& condition : inner.conditions) { if (id == condition.branch) return true; }
          return false;
        };
        for (const auto id : pending) {
          // A predicate snapshot already executes at its original first
          // observation. The child predicate owns that assignment along
          // with the test. Replaying it as a separate prefix would read the
          // member again for an optional invocation.
          const auto decision = PhasePredicateExecutionRoot(graph, evaluation, roots, id);
          if (decides(decision)) continue;
          if (argument_lookup && roots[id.value] == argument_lookup) {
            requires_consumer = true;
            continue;
          }
          if (prefix_producer && (!expected_producer || expected_producer == prefix_producer) &&
              belongs_to_operand(id, *prefix_producer, callee)) {
            // Scoped roots include provisional single-use saves. Only an
            // enclosing operand proof can move a retained root into this arm.
            if (evaluation.operations[id.value].kind == EvaluationKind::kRoot &&
                !evaluation.argument_prefixes.Owns(id) &&
                !(id.value < evaluation.phase_prefixes.size() && evaluation.phase_prefixes[id.value]))
              requires_consumer = true;
            if (!eager) {
              expected_producer = prefix_producer;
              requires_consumer = true;
            }
            continue;
          }
          // The tested value (`a.b`) is retained: only the selection-domain
          // proof may own it, and every use is the inner tests or its arm.
          // The operand proof's own prefix index must place it before the
          // inner predicate, or it would stay a separate statement.
          // Consume the same execution root as predicate indexing. A checked
          // load and its throwing guard have separate events but one source
          // owner, just as literal fields share the allocation's owner.
          const auto owner = roots[id.value];
          if (prefix_owner.empty()) return {};
          const auto owns_prefix = [&](OpId branch) {
            return prefix_owner[id.value] == branch || prefix_owner[owner.value] == branch;
          };
          // A sealed call already owns its earlier callee and operand reads.
          // Borrow those exact uses to cross its predicate, leaving the
          // call's evaluation and exception order to its independent proof.
          if (!owns_prefix(inner.branch) && !(consumer && owns_prefix(*consumer)) &&
              !reference_prefix(continuation, id) && !reference_prefix(continuation, roots[id.value]) &&
              !reference_prefix(argument, id) && !reference_prefix(argument, roots[id.value])) {
            missing_arm_prefix = true;
            return {};
          }
        }
        const bool reached_predicate = !expected_predicate || expected_predicate == inner.branch;
        if ((consumer && *consumer != inner.branch &&
            (reached_predicate || expected_predicate == consumer)) ||
            (eager && reached_predicate && (!expected_producer || expected_producer == eager))) {
          if (prefix_visits.empty()) prefix_visits.resize(result.capacity());
          if (prefix_visits[index] == prefix_epoch) return {};
          prefix_visits[index] = prefix_epoch;
          if (prefixes.size() == prefixes.capacity()) {
            const auto previous = prefixes.capacity();
            const auto next = previous ? previous + std::min(previous, result.size() - previous) : 1;
            prefixes.reserve(next);
          }
          prefixes.push_back(index);
          expected_predicate = consumer;
          expected_transport = transport;
          expected_forwarding = predicate && predicate->forwarded
              ? std::optional{std::pair{observed, predicate->forwarded}} : std::nullopt;
          // A test within a later argument can need its own selection chain.
          // Keep the earlier operands' exact producer until the arm reaches
          // it and verifies the outgoing phi observation.
          if (eager) expected_producer = eager;
          pending.clear(); at = inner.join; from_join = true; continue;
        }
        if (producer || expected_producer || !reached_predicate) return {};
        if (const auto transfer = child_transfer(inner)) {
          const auto& use = graph.uses[transfer->value];
          return Arm{at, std::get<EdgeId>(*use.incoming), SelectionChild{inner.branch},
              std::get<ValueId>(use.owner), index, 1, true, transfer};
        }
        return Arm{at, *into, SelectionChild{inner.branch}, inner.merged, index, region_leaves[index]};
      }
      std::optional<EdgeId> normal;
      for (std::uint32_t e = 0; e < block.edge_count; ++e) {
        const EdgeId edge{block.first_edge.value + e};
        if (graph.edges[edge.value].kind == FlowEdgeKind::kException) continue;
        if (normal) return {};
        normal = edge;
      }
      if (!normal) return {};
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        const OpId id{block.first_op.value + i}; const auto& op = graph.ops[id.value];
        if (op.life != ValueLife::kLive) continue;
        if (staged[id.value]) return {};
        if (expected_transport == id) { expected_transport.reset(); continue; }
        // A checked copy can feed the next decision's kept arm while that
        // decision tests the same saved value. Its exact incoming use is
        // checked by owns_forwarding at that decision.
        if (expected_forwarding && std::holds_alternative<ValueCopy>(op.operation) && op.use_count == 1 &&
            copied_forwarded_input(op.first_use, id) &&
            ResolveEvaluationOperand(evaluation, graph.uses[op.first_use.value].operand) ==
                ValueOperand{ResolveEvaluationValue(evaluation, expected_forwarding->first)}) continue;
        const auto kind = evaluation.operations[id.value].kind;
        const auto root = roots[id.value];
        const auto value = graph.ops[root.value].result;
        const bool retain = retained_copies && value &&
            evaluation.operations[root.value].kind == EvaluationKind::kRoot &&
            !evaluation.argument_prefixes.Owns(root) &&
            HasRetainedEvaluationValue(graph, evaluation, *value);
        pure &= retain || (op.normal == LanguageEffect::kNone && op.before_throw == LanguageEffect::kNone &&
            op.exceptional == ExceptionalCompletion::kImpossible);
        // The initialized-receiver proof has already discharged the guard.
        // Its source anchor does not interrupt a child predicate's prefix.
        if (discharged_receiver(id, kind)) continue;
        // The shared cell proof discharges only this guard, not the ordered
        // lexical read. Staged catch copies above still forbid moving it.
        if (kind == EvaluationKind::kCellGuard && evaluation.cells &&
            IsInitializedCellGuard(graph, *evaluation.cells, id)) continue;
        if (IsForOfTransport(graph, evaluation, id) || IsForInTransport(graph, evaluation, id)) continue;
        if (kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure ||
            std::holds_alternative<ValueJump>(op.operation) || std::holds_alternative<ValueNop>(op.operation)) {
          if (op.normal != LanguageEffect::kNone || op.before_throw != LanguageEffect::kNone ||
              op.exceptional != ExceptionalCompletion::kImpossible) return {};
          continue;
        }
        if (expanded_prefix) {
          switch (discard_order.Observe(graph, evaluation, id, root, [] { return false; }, retain)) {
            case DiscardedEvent::kOther: break;
            case DiscardedEvent::kInterleaved: return {};
            case DiscardedEvent::kRoot:
              if (!pending.empty() || expected_predicate || expected_producer) return {};
              arm_effects.push_back(root);
              retained_effect |= retain;
              continue;
            case DiscardedEvent::kOperand: continue;
          }
        }
        if (literal_events && literal_events->events[id.value]) {
          const auto root = roots[literal_events->events[id.value]->allocation.value];
          if (evaluation.operations[root.value].kind == EvaluationKind::kPhiInput) {
            if (producer && *producer != root) return {};
            producer = root;
            continue;
          }
        }
        if (borrow_literals && (kind == EvaluationKind::kNestedLiteral || kind == EvaluationKind::kInitializer) &&
            root != id && evaluation.operations[root.value].kind == EvaluationKind::kPhiInput) {
          if (producer && *producer != root) return {};
          producer = root;
          borrowed_literal = true;
          continue;
        }
        if (evaluation.argument_prefixes.Owns(id) &&
            evaluation.operations[root.value].kind == EvaluationKind::kPhiInput) continue;
        const auto guarded_read = kind == EvaluationKind::kGuardedCellRead && !GuardedInput(evaluation, id)
            ? GuardedPeer(evaluation, id) : std::nullopt;
        const bool guarded = guarded_read &&
            (evaluation.operations[guarded_read->value].kind == EvaluationKind::kInline ||
             evaluation.operations[guarded_read->value].kind == EvaluationKind::kPhiInput);
        if (kind != EvaluationKind::kPhiInput && kind != EvaluationKind::kInline &&
            kind != EvaluationKind::kModuleGuard && !guarded) {
          if (!nest || pending.size() >= graph.ops.size()) return {};
          pending.push_back(id); continue;
        }
        if (nest && evaluation.operations[root.value].kind != EvaluationKind::kPhiInput) {
          if (pending.size() >= graph.ops.size()) return {};
          pending.push_back(root); continue;
        }
        const auto& root_placement = evaluation.operations[root.value];
        if (root_placement.kind != EvaluationKind::kPhiInput ||
            (!graph.ops[root.value].result && (!root_placement.consumer ||
             AssignmentProducer(evaluation, *root_placement.consumer) != root))) return {};
        if (producer && *producer != root && !reference_inputs) return {};
        if (reference_inputs && (!producer || *producer != root)) {
          if (phi_roots.size() == phi_roots.capacity()) {
            const auto old = phi_roots.capacity();
            const auto next = old ? old + std::min(old, graph.ops.size() - old) : 1;
            phi_roots.reserve(next);

          }
          phi_roots.push_back(root);
        }
        producer = root;
      }
      const auto edge = *normal;
      if (graph.edges[edge.value].kind == FlowEdgeKind::kException) return {};
      if (copies[edge.value]) {
        if (!inputs[edge.value] || discard_order.open || expected_predicate ||
            (expected_producer && producer != expected_producer)) return {};
        if (expected_producer) {
          const auto callee = eager_callee(*expected_producer);
          for (const auto op : pending) {
            if (!belongs_to_operand(op, *expected_producer, callee)) return {};
          }
        }
        const auto input = *inputs[edge.value]; const auto& use = graph.uses[input.value];
        const auto* value = std::get_if<ValueId>(&use.operand);
        const auto* merged = std::get_if<ValueId>(&use.owner);
        if (!value || !merged) return {};
        // The original placement still has priority for a closed expression.
        // Borrow the literal's proved operand ownership when a retained
        // Reference or staged field demands the result. The matching phi
        // occurrence and later replay still prove where each operand runs.
        // A sealed selection continues to consume these same incoming uses
        // after the member call adopts its argument. Replay the original arm
        // even when this publication has resolved the retained Reference.
        const bool sealed = merged->value < evaluation.logical_values.size() &&
            evaluation.logical_values[merged->value].has_value();
        if (borrowed_literal && !sealed && !blocked_argument(*merged) &&
            !(expanded_prefix && selection_dependency(*merged, kArgumentOrField))) return {};
        if (copies[edge.value] > 1 || retained_effect) {
          // The retained source's writes keep their original edge even
          // when it supplies the only copy. Check any discarded effects in
          // the same interval before publishing that schedule.
          if ((!pure && !retained_effect) || !pending.empty()) return {};
          if (retained_effect && !evaluation.retained_copy_arms && !reads_predicate(*merged)) return {};
          if (arm_effects.size() != first_effect && (!retained_effect || !copy_arm_effects(edge, first_effect)))
            return {};
          // Every operation from this path has a placement in the existing
          // copy schedule. Other phi destinations can be live in any caller.
          for (const auto root : phi_roots) {
            const auto owned = evaluation.operations[root.value].consumer;
            if (!owned) return {};
            const auto& use = graph.uses[owned->value];
            const auto* incoming = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
            if (!incoming || *incoming != edge) return {};
          }
          const auto actual = ResolveEvaluationOperand(evaluation, use.operand);
          const auto* result = std::get_if<ValueId>(&actual);
          const auto* origin = result ? std::get_if<OpResult>(&graph.values[result->value].origin) : nullptr;
          if (origin && evaluation.operations[origin->op.value].kind == EvaluationKind::kPhiInput &&
              evaluation.operations[origin->op.value].consumer == input)
            return Arm{at, edge, *result, *merged};
          auto snapshot = forwarded(at, edge);
          if (snapshot) snapshot->retained_copy = retained_effect;
          return snapshot;
        }
        const bool discarded_effects = arm_effects.size() != first_effect;
        if (phi_roots.size() > 1 || (!producer && discarded_effects && !pending.empty())) return {};
        if (producer) {
          if (evaluation.operations[producer->value].consumer != input) return {};
          // An assignment can own this incoming occurrence even though its
          // VM store has no SSA result. The original value is the stored RHS.
          if (AssignmentProducer(evaluation, input) == producer)
            return Arm{at, edge, SelectionAssignment{input}, *merged, {}, 1, pure};
          // Phased graphs keep register copies; a verified alias of the
          // producer's result is the same value on this edge.
          const auto actual = ResolveEvaluationOperand(evaluation, use.operand);
          const auto* final = std::get_if<ValueId>(&actual);
          if (!final || graph.ops[producer->value].result != *final) return {};
          return Arm{at, edge, *final, *merged, {}, 1, pure};
        }
        // Discarded effects already own their ordered intervals. They do not
        // need to produce the retained value that this edge forwards.
        return forwarded(at, edge, !discarded_effects || pure);
      }
      at = graph.edges[edge.value].target;
    }
    return {};
  };
  struct ConditionLink {
    ConditionLink(WorkBlockId next, std::pmr::memory_resource* memory)
        : next(next), path(memory), prefixes(memory) {}
    WorkBlockId next;
    bool shared_on_taken = false, next_shared_on_taken = false;
    std::pmr::vector<WorkBlockId> path;
    std::pmr::vector<std::size_t> prefixes;
    std::uint32_t first_effect = 0, effect_count = 0;
  };
  // Only proved condition chains publish links. Raw block IDs remain the
  // lookup keys, with no dormant path/prefix vectors in other phase blocks.
  std::pmr::vector<std::uint32_t> link_slots{&arm_scratch};
  std::pmr::vector<ConditionLink> links(&arm_scratch);
  const auto link_at = [&](std::size_t block) -> const ConditionLink* {
    if (link_slots.empty() || !link_slots[block]) return nullptr;
    return &links[link_slots[block] - 1];
  };
  const auto add_link = [&](std::size_t block, ConditionLink link) {
    if (link_slots.empty()) link_slots.resize(graph.blocks.size());
    RequireTree(!link_slots[block], TreeStructureError::kOwnership);
    RequireTree(links.size() < UINT32_MAX, TreeStructureError::kResourceLimit);
    links.push_back(std::move(link));
    link_slots[block] = static_cast<std::uint32_t>(links.size());
  };
  std::pmr::vector<std::uint8_t> parent{&arm_scratch};
  std::pmr::vector<WorkBlockId> scratch{&arm_scratch};
  parent.resize(graph.blocks.size());
  scratch.resize(graph.blocks.size());
  std::pmr::vector<std::optional<OpId>> scalar_owners{&arm_scratch}, enclosure_owners{&arm_scratch};
  const auto scalar_prefixes = [&]() -> std::span<const std::optional<OpId>> {
    if (scalar_owners.empty()) {
      scalar_owners.resize(graph.ops.size());
      IndexPhasePredicateOwners(graph, evaluation, roots, scalar_owners);
    }
    return scalar_owners;
  };
  const bool use_enclosures = UsesPhasePredicateEnclosures(evaluation);
  std::size_t indexed_regions = 0;
  const auto predicate_prefixes = [&]()
      -> std::span<const std::optional<OpId>> {
    if (!use_enclosures || result.empty()) return scalar_prefixes();
    // Discovery only appends to this family before nested selection replay.
    // A new member can change ownership. Reuse the index until one is added.
    if (indexed_regions == result.size()) return enclosure_owners;
    if (enclosure_owners.empty()) enclosure_owners.resize(graph.ops.size());
    else {
      std::fill(enclosure_owners.begin(), enclosure_owners.end(), std::nullopt);
    }
    IndexPhasePredicateOwners(graph, evaluation, roots, enclosure_owners, result);
    indexed_regions = result.size();
    return enclosure_owners;
  };
  const auto owns_condition = [&](OpId root, OpId branch) {
    return scalar_prefixes()[root.value] == branch;
  };
  const auto lookup_predicate = [&](OpId lookup) -> std::optional<OpId> {
    const auto& op = graph.ops[lookup.value];
    if (!op.result || (!std::holds_alternative<ValueNamedRead>(op.operation) &&
                      !std::holds_alternative<ValuePropertyRead>(op.operation))) return {};
    const auto& visible = source_uses();
    const auto input = visible.heads[op.result->value];
    if (!input || visible.next[input->value]) return {};
    const auto& use = graph.uses[input->value];
    const auto* call = std::get_if<OpId>(&use.owner);
    if (use.role != OperandRole::kCallee || !call || MemberProperty(graph, evaluation, *call) != lookup) return {};
    return predicate_branch(*call);
  };
  std::vector<std::size_t> pending_prefixes;
  std::pmr::vector<OpId> pending_immediates{&arm_scratch};
  std::pmr::vector<ConditionPrefix> pending_effects(&arm_scratch);
  std::pmr::vector<ConditionPrefix> condition_effects(&arm_scratch);
  const auto record_effects = [&](ConditionLink& link) {
    if (pending_effects.empty()) return;
    RequireTree(condition_effects.size() + pending_effects.size() <= UINT32_MAX, TreeStructureError::kResourceLimit);
    link.first_effect = static_cast<std::uint32_t>(condition_effects.size());
    link.effect_count = static_cast<std::uint32_t>(pending_effects.size());
    condition_effects.insert(condition_effects.end(), pending_effects.begin(), pending_effects.end());
  };
  std::size_t immediate_count = 0;
  const auto next_condition = [&](EdgeId entry, std::optional<WorkBlockId>* waiting = nullptr)
      -> std::optional<ConditionLink> {
    const bool composed = waiting != nullptr;
    immediate_count = 0;
    if (copies[entry.value]) return {};
    auto at = graph.edges[entry.value].target; std::size_t count = 0, checked = 0;
    pending_prefixes.clear();
    pending_effects.clear();
    if (composed) ++prefix_epoch;
    bool joined = false;
    std::optional<OpId> expected;
    std::optional<std::pair<ValueId, std::size_t>> expected_forwarding;
    std::optional<OpId> transport;
    std::optional<OpId> reference_test;
    const auto owned = [&](OpId branch, std::optional<OpId> continuation = {},
                           std::optional<OpId> continuation_callee = {}) {
      DiscardedPhaseOrder discard_order;
      for (; checked < count; ++checked) {
        const auto& path = graph.blocks[scratch[checked].value];
        for (std::uint32_t i = 0; i < path.op_count; ++i) {
          const OpId id{path.first_op.value + i}; const auto& op = graph.ops[id.value];
          if (op.life != ValueLife::kLive) continue;
          if (staged[id.value]) return false;
          if (id == transport) { transport.reset(); continue; }
          const auto placement = BeforeLogicalFusion(graph, evaluation, id.value);
          const auto kind = placement.kind;
          if (discharged_receiver(id, kind)) continue;
          if (kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure ||
              IsForOfTransport(graph, evaluation, id) || IsForInTransport(graph, evaluation, id) ||
              std::holds_alternative<ValueJump>(op.operation) || std::holds_alternative<ValueNop>(op.operation)) continue;
          auto root = roots[id.value];
          if (kind == EvaluationKind::kCellGuard && evaluation.cells) {
            if (const auto input = InitializedCellGuardInput(graph, *evaluation.cells, id)) {
              const auto& read = std::get<OpResult>(graph.values[input->value].origin);
              root = roots[read.op.value];
            }
          }
          const bool test_value = root == branch || (composed && predicate_roots[id.value] == branch);
          const auto scalar_prefix = [&] { return !test_value && owns_condition(root, branch); };
          if (expanded_prefix) {
            switch (discard_order.Observe(graph, evaluation, id, root, scalar_prefix)) {
              case DiscardedEvent::kOther: break;
              case DiscardedEvent::kInterleaved: return false;
              case DiscardedEvent::kRoot:
                pending_effects.push_back({root, branch});
                continue;
              case DiscardedEvent::kOperand: continue;
            }
          }
          const auto prefix = composed && !prefix_owner.empty() ? prefix_owner[root.value] : std::nullopt;
          // An eager continuation can start before its selected input. The
          // callee read, for example, belongs to the invocation producing the
          // outer test, while the argument's predicate owns its own reads.
          if (test_value || scalar_prefix() || prefix == branch || root == continuation_callee ||
              (continuation && prefix == continuation)) continue;
          if (composed && expanded_prefix && continuation) {
            // A callee lookup can precede several selected arguments or a
            // selected argument's fallback. Keep its exact terminal test
            // pending while checking each intermediate selection and edge.
            // The operand proof still checks the invocation's Reference.
            if (const auto test = lookup_predicate(root); test && (!reference_test || reference_test == test)) {
              reference_test = test;
              continue;
            }
          }
          if (!composed || !repeated_immediates || kind != EvaluationKind::kRoot ||
              placement.temporary != TemporaryReason::kMultipleUses || !ImmediateCopyOperand(graph, id)) return false;
          // A shared immediate can appear in this predicate and an arm. Its
          // value can be spelled at each use without moving either consumer.
          // Keep the proposal only if this link closes a complete selection.
          if (pending_immediates.empty()) pending_immediates.resize(graph.ops.size());
          pending_immediates[immediate_count++] = id;
        }
      }
      return !discard_order.open;
    };
    for (; count < graph.blocks.size();) {
      if ((!joined && incoming[at.value] != 1) || graph.phases[at.value].phase == ExceptionPhase::kCatch) return {};
      joined = false;
      scratch[count++] = at;
      const auto& block = graph.blocks[at.value]; const auto& phase = graph.phases[at.value];
      if (phase.phase == ExceptionPhase::kCommit && phase.operation && block.edge_count == 2 &&
          std::holds_alternative<ValueBranch>(graph.ops[phase.operation->value].operation)) {
        const auto candidate = composed && header_regions[at.value]
            ? std::optional<std::size_t>{header_regions[at.value] - 1} : std::nullopt;
        // The consumer of a proved prefix can be the last test in this
        // decision. Its partial selection lacks the earlier test's direct
        // phi edge. Let the complete decision verify that edge and the test.
        const bool terminal_test = candidate && expected == phase.operation &&
            !result[*candidate].complete_phi && !result[*candidate].parent && !result[*candidate].prefix_parent;
        if (candidate && !terminal_test) {
          const auto index = *candidate;
          // A source expression cannot execute the same original selection
          // twice. Reject cyclic prefix walks before revisiting their summaries.
          if (prefix_visits[index] == prefix_epoch) return {};
          prefix_visits[index] = prefix_epoch;
          const auto& inner = result[index];
          if (!inner.complete_phi || inner.parent || inner.prefix_parent) return {};
          // An operand of the next test can still be a retained snapshot.
          // The same ownership check below proves its original interval.
          if (expected_forwarding &&
              !owns_forwarding(inner, expected_forwarding->first, expected_forwarding->second)) return {};
          const auto observations = expanded_prefix ? PredicateObservations::kForwarded : PredicateObservations::kSingle;
          auto target = prefix_predicate(inner.merged, observations);
          const auto carried = !target && expanded_prefix ? transported_predicate(inner.merged, observations) : std::nullopt;
          if (carried) target = carried->consumer;
          const auto observed = carried ? carried->saved : inner.merged;
          std::optional<OpId> callee;
          // The exact Reference lookup can precede the selected argument
          // of the next test. Discovery retains its original owner and
          // leaves publication to the operand interval and dependency proofs.
          if (target && target->consumer) callee = MemberProperty(graph, evaluation, *target->consumer);
          if (target && !callee && expanded_prefix) {
            const auto call = argument_call(observed);
            if (call && predicate_branch(*call) == target->branch)
              callee = MemberProperty(graph, evaluation, *call);
          }
          if (!target || target->branch == inner.branch || (expected && expected != inner.branch) ||
              !owned(inner.branch, target->branch, callee) || transport || !pending_effects.empty()) return {};
          expected_forwarding = target->forwarded
              ? std::optional{std::pair{observed, target->forwarded}} : std::nullopt;
          if (carried) transport = carried->copy;
          expected = target->branch; pending_prefixes.push_back(index);
          at = inner.join; joined = true; continue;
        }
        if (expected_forwarding || (expected && expected != phase.operation) ||
            (reference_test && reference_test != phase.operation)) return {};
        if (!owned(*phase.operation) || transport) {
          if (waiting && !candidate) *waiting = at;
          return {};
        }
        ConditionLink link{at, &arm_scratch};
        link.path.assign(scratch.begin(), scratch.begin() + count);
        link.prefixes.assign(pending_prefixes.begin(), pending_prefixes.end());
        return link;
      }
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        const OpId id{block.first_op.value + i}; const auto& op = graph.ops[id.value];
        if (op.life != ValueLife::kLive) continue;
        if (staged[id.value]) return {};
      }
      std::optional<EdgeId> normal;
      for (std::uint32_t e = 0; e < block.edge_count; ++e) {
        const EdgeId edge{block.first_edge.value + e};
        if (graph.edges[edge.value].kind == FlowEdgeKind::kException) continue;
        if (normal || copies[edge.value]) return {};
        normal = edge;
      }
      if (!normal) return {};
      at = graph.edges[normal->value].target;
    }
    return {};
  };
  // Index adjacent scalar tests once. Mark chain children so a long shared-arm
  // decision is visited only from its maximal root, never once per suffix.
  const auto branch_header = [&](std::size_t b) {
    const auto& phase = graph.phases[b];
    return phase.phase == ExceptionPhase::kCommit && phase.operation && graph.blocks[b].edge_count == 2 &&
        std::holds_alternative<ValueBranch>(graph.ops[phase.operation->value].operation);
  };
  std::size_t candidate_bound = 0;
  for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
    if (!branch_header(b)) continue;
    const auto& block = graph.blocks[b];
    ++candidate_bound;
    for (std::uint32_t side = 0; side != 2; ++side) {
      const auto shared = graph.edges[block.first_edge.value + side].target;
      if (incoming[shared.value] < 2) continue;
      auto link = next_condition(EdgeId{block.first_edge.value + (1 - side)});
      if (!link) continue;
      const auto& next = graph.blocks[link->next.value];
      const bool taken = graph.edges[next.first_edge.value].target == shared;
      const bool other = graph.edges[next.first_edge.value + 1].target == shared;
      if (taken == other || parent[link->next.value]) continue;
      link->shared_on_taken = side == 0; link->next_shared_on_taken = taken;
      record_effects(*link);
      parent[link->next.value] = 1; add_link(b, std::move(*link)); break;
    }
  }
  // At most one region owns each original branch Commit. Before/throw/copy
  // phase blocks cannot create extra candidates; reserving by all phases
  // needlessly multiplies retained capacity for copied/split expressions.
  result.reserve(candidate_bound);
  std::vector<std::size_t> arm_prefixes;
  bool incomplete_copy_arm = false;
  bool incomplete_linked_arm = false;
  const auto consider = [&](std::size_t b, bool nest, bool with_immediates = false) {
    const WorkBlockId header_id{static_cast<std::uint32_t>(b)};
    const auto& phase = graph.phases[b];
    if (parent[b] || phase.phase != ExceptionPhase::kCommit || !phase.operation) return;
    const auto branch = *phase.operation; const auto& op = graph.ops[branch.value];
    if (!std::holds_alternative<ValueBranch>(op.operation) || op.use_count != 1) return;
    const auto* condition = std::get_if<ValueId>(&graph.uses[op.first_use.value].operand);
    const auto* predicate = condition ? std::get_if<OpResult>(&graph.values[condition->value].origin) : nullptr;
    if (!predicate) return;
    const auto& header = graph.blocks[b];
    if (header.edge_count != 2) return;
    std::vector<SelectionCondition> conditions;
    std::vector<WorkBlockId> phases;
    std::size_t condition_count = 1, phase_count = 0, effect_count = 0;
    auto last = header_id;
    for (std::size_t visited = 0; visited < graph.blocks.size(); ++visited) {
      const auto* link = link_at(last.value);
      if (!link) break;
      ++condition_count; phase_count += link->path.size(); effect_count += link->effect_count; last = link->next;
    }
    if (condition_count > graph.blocks.size()) return;
    conditions.resize(condition_count); phases.resize(phase_count);
    const auto* first_link = link_at(b);
    conditions[0] = {branch, first_link ? first_link->shared_on_taken : true};
    std::size_t condition_at = 1, phase_at = 0; auto cursor = header_id;
    while (const auto* link = link_at(cursor.value)) {
      conditions[condition_at++] = {*graph.phases[link->next.value].operation, link->next_shared_on_taken};
      for (const auto block : link->path) { phases[phase_at++] = block; }
      cursor = link->next;
    }
    const EdgeId shared{header.first_edge.value + (conditions.front().shared_on_taken ? 0U : 1U)};
    const EdgeId fallback{graph.blocks[last.value].first_edge.value + (conditions.back().shared_on_taken ? 1U : 0U)};
    arm_prefixes.clear();
    arm_effects.clear();
    if (nest) ++prefix_epoch;
    bool requires_consumer = false;
    const auto yes = arm(shared, condition_count, nest, arm_prefixes, requires_consumer);
    const auto consequent_prefixes = arm_prefixes.size();
    const auto consequent_effects = arm_effects.size();
    const auto no = arm(fallback, 1, nest, arm_prefixes, requires_consumer);
    if (!yes || !no) {
      incomplete_linked_arm |= first_link != nullptr;
      return;
    }
    if (yes->edge == no->edge || yes->merged != no->merged ||
        (nest && !yes->child && !no->child && arm_prefixes.empty())) return;
    // A forwarded value or a borrowed callee proof can feed a later
    // predicate. Discover that prefix only for a pending operand whose
    // placement still verifies the original copies, order and scope.
    if (requires_consumer && !blocked_argument(yes->merged) &&
        !selection_dependency(yes->merged, kArgumentOrField) && !array_dependency(yes->merged)) return;
    std::size_t yes_leaves = yes->leaves;
    if (condition_count > 1 && !yes->tail && copies[shared.value] == 1 &&
        evaluation.phase_prefix_domain == PhasePrefixDomain::kSelection) {
      // A short-circuit test can transfer directly into the phi join. Each
      // such outcome owns its own copy. Share the consequent expression only
      // when all of those copies observe exactly the same retained value.
      const auto* snapshot = std::get_if<SelectionSnapshot>(&yes->value);
      auto test = header_id;
      std::size_t proved = 1;
      for (; snapshot && proved < conditions.size(); ++proved) {
        test = link_at(test.value)->next;
        auto& condition = conditions[proved];
        const EdgeId edge{graph.blocks[test.value].first_edge.value + (condition.shared_on_taken ? 0U : 1U)};
        if (copies[edge.value] != 1 || graph.edges[edge.value].target != graph.edges[shared.value].target) break;
        const auto part = forwarded(std::nullopt, edge);
        const auto* value = part ? std::get_if<SelectionSnapshot>(&part->value) : nullptr;
        if (!value || part->merged != yes->merged || value->value != snapshot->value) break;
        condition.shared_input = edge;
      }
      if (proved == conditions.size() && blocked_argument(yes->merged)) yes_leaves += proved - 1;
      else for (std::size_t i = 1; i < proved; ++i) { conditions[i].shared_input.reset(); }
    }
    const auto leaves = yes_leaves + no->leaves;
    if (uses[yes->merged.value] < leaves) return;
    if (with_immediates && (uses[yes->merged.value] != leaves || !blocked_argument(yes->merged))) return;
    if (nest && arm_prefixes.empty() && !(yes->child ? Undefined(no->value) : Undefined(yes->value))) {
      if (evaluation.phase_prefix_domain != PhasePrefixDomain::kSelection) return;
      const auto& ancestry = references();
      if (!ancestry.value_roots[yes->merged.value] && !selection_dependency(yes->merged, kArgumentOrField) &&
          !array_dependency(yes->merged)) {
        // An enclosing condition cannot expose its argument or field demand
        // until its own predicate prefix exists. A complete phi with one
        // original predicate use can supply that candidate prefix. The
        // enclosing walk still proves its exact placement and effects.
        if (uses[yes->merged.value] != leaves) return;
        const auto consumer = predicate_consumer(yes->merged, PredicateObservations::kSingle);
        if (!consumer || consumer->branch == branch) return;
      }
    }
    const auto join = graph.edges[yes->edge.value].target;
    const auto* merged = std::get_if<PhiDefinition>(&graph.values[yes->merged.value].origin);
    if (!merged || merged->block != join || graph.edges[no->edge.value].target != join) return;
    SelectionRegion region{TreeLogical::kOr, predicate->op, branch, yes->merged, *condition,
        no->value, header_id, yes->tail, no->tail, join, yes->edge, no->edge};
    region.consequent = yes->value;
    const auto copies_arm = [&](const Arm& side) {
      return side.child ? result[*side.child].copy_arms : side.retained_copy || copies[side.edge.value] > 1;
    };
    region.copy_arms = copies_arm(*yes) || copies_arm(*no);
    if (region.copy_arms && (!yes->pure || !no->pure || yes_leaves != yes->leaves)) return;
    // An argument dependency, assignment result or predicate observation can
    // propose the original arm effects. Publication checks the exact consuming
    // occurrence, evaluation order and exceptional dispatch.
    if ((!arm_effects.empty() || effect_count) &&
        ((region.copy_arms && effect_count) || uses[yes->merged.value] != leaves ||
         (!blocked_argument(region.merged) && !selection_dependency(region.merged, kRetainedArgument) &&
          !array_dependency(region.merged) && !assigned_observation(region.merged) &&
          !(region.copy_arms && reads_predicate(region.merged))))) return;
    if (!arm_effects.empty()) {
      region.arm_effects.resize(arm_effects.size());
      std::copy(arm_effects.begin(), arm_effects.end(), region.arm_effects.begin());
      region.consequent_effects = consequent_effects;
    }
    // Retain the original branch predicate (including VM boolean-vs-zero
    // semantics), rather than assuming JavaScript truthiness from source style.
    region.conditions = std::move(conditions); region.condition_phases = std::move(phases);
    // A nested child supplies the shared join's remaining phi inputs.
    for (const auto* side : {&*yes, &*no}) if (side->child && !side->transfer) {
      if (side == &*yes) region.keep_input.reset(); else region.evaluate_input.reset();
    }
    // A link of `a?.b?.c` covers only part of the shared join; it stands only
    // as a nested child of the selection that covers the rest.
    region.complete_phi = uses[yes->merged.value] == leaves;
    incomplete_copy_arm |= region.copy_arms && !region.complete_phi;
    if (effect_count) {
      region.condition_effect_candidates.resize(effect_count);
      std::size_t written = 0;
      for (const auto* link = first_link; link; link = link_at(link->next.value)) {
        for (const auto effect : std::span(condition_effects).subspan(link->first_effect, link->effect_count)) {
          region.condition_effect_candidates[written++] = effect;
        }
      }
    }
    if (!arm_prefixes.empty()) {
      region.arm_prefixes.resize(arm_prefixes.size());
      for (std::size_t p = 0; p < arm_prefixes.size(); ++p) {
        auto& prefix = result[arm_prefixes[p]];
        prefix.prefix_parent = branch; region.arm_prefixes[p] = prefix.branch;
        if (p == 0 || p == consequent_prefixes) {
          const auto entry = p < consequent_prefixes ? shared : fallback;
          prefix.arm_entry = graph.edges[entry.value].target;
        }
      }
    }
    if (!header_regions.empty()) header_regions[b] = static_cast<std::uint32_t>(result.size() + 1);
    region_leaves.push_back(leaves);
    if (condition_owners) index_conditions(region);
    if (arm_owners) index_arms(region);
    result.push_back(std::move(region));
    for (const auto* side : {&*yes, &*no}) if (side->child) {
      result[*side->child].parent = branch;
      result[*side->child].forwarded = side->transfer;
    }
    for (const auto* link = first_link; link; link = link_at(link->next.value)) {
      for (const auto index : link->prefixes) { result[index].prefix_parent = branch; }
    }
  };
  for (std::size_t b = 0; b < graph.blocks.size(); ++b) consider(b, false);
  // Close predicate selections before enclosing decisions, using graph postorder
  // rather than physical block order. Inner phis remain independent values.
  // A linked decision can have an eager selection inside its shared arm.
  // Its root already has a condition link, so the scan of unlinked tests
  // below cannot request nested discovery on its behalf.
  bool needs_prefixes = incomplete_copy_arm || (expanded_prefix && incomplete_linked_arm);
  std::size_t existing = 0;  // Initial candidates were indexed in header order.
  for (std::size_t b = 0; b < graph.blocks.size() && !needs_prefixes; ++b) {
    const auto& phase = graph.phases[b]; const auto& block = graph.blocks[b];
    if (existing < result.size() && result[existing].header.value == b) { ++existing; continue; }
    if (parent[b] || link_at(b) || phase.phase != ExceptionPhase::kCommit || !phase.operation ||
        block.edge_count != 2 || !std::holds_alternative<ValueBranch>(graph.ops[phase.operation->value].operation)) continue;
    needs_prefixes = incoming[graph.edges[block.first_edge.value].target.value] > 1 ||
        incoming[graph.edges[block.first_edge.value + 1].target.value] > 1;
  }
  // A register reload can move a shared entry away from the branch's
  // immediate successors. When a known argument still lacks its member
  // Reference, reuse the existing nested discovery traversal.
  if (!needs_prefixes && expanded_prefix)
    needs_prefixes = std::ranges::any_of(result, [&](const auto& region) { return blocked_argument(region.merged); });
  struct DeferredCondition {
    WorkBlockId header;
    std::array<std::optional<WorkBlockId>, 2> prefixes{};
  };
  // Retry a condition when the missing prefix is published, or when the
  // enclosing ownership index gains an arm that it could not prove yet.
  const auto compose_condition = [&](WorkBlockId header) -> std::optional<DeferredCondition> {
    const auto b = header.value;
    if (header_regions[b] || parent[b] || link_at(b)) return {};
    const auto& block = graph.blocks[b];
    DeferredCondition deferred{header};
    for (std::uint32_t side = 0; side != 2; ++side) {
      const auto shared = graph.edges[block.first_edge.value + side].target;
      if (incoming[shared.value] < 2) continue;
      auto link = next_condition(EdgeId{block.first_edge.value + (1 - side)}, &deferred.prefixes[side]);
      if (!link || link->prefixes.empty()) continue;
      const auto& next = graph.blocks[link->next.value];
      const bool taken = graph.edges[next.first_edge.value].target == shared;
      const bool other = graph.edges[next.first_edge.value + 1].target == shared;
      if (taken == other || parent[link->next.value]) continue;
      link->shared_on_taken = side == 0; link->next_shared_on_taken = taken;
      record_effects(*link);
      add_link(b, std::move(*link));
      const bool with_immediates = immediate_count != 0;
      missing_arm_prefix = false;
      consider(b, false, with_immediates);
      // A composed predicate can select an arm that is itself a region
      // over the same phi. Reuse the nested arm proof before discarding
      // the link. It must still account for each original incoming edge.
      if (!header_regions[b]) consider(b, true, with_immediates);
      if (header_regions[b]) {
        parent[link_at(b)->next.value] = 1;
        if (immediate_count) {
          if (repeated_immediates->empty()) (*repeated_immediates).resize(graph.ops.size());
          for (const auto id : std::span(pending_immediates).first(immediate_count)) {
            (*repeated_immediates)[id.value] = 1;
          }
        }
      } else {
        RequireTree(link_slots[b] == links.size(), TreeStructureError::kOwnership);
        const auto& rejected = links.back();
        if (rejected.effect_count) condition_effects.resize(rejected.first_effect);
        links.pop_back();
        link_slots[b] = 0;
        if (use_enclosures && missing_arm_prefix && indexed_regions != result.size())
          return DeferredCondition{header};
        return {};
      }
      return {};
    }
    return expanded_prefix && (deferred.prefixes[0] || deferred.prefixes[1])
        ? std::optional{deferred} : std::nullopt;
  };
  // A child discovered during postorder can supply new retained-input
  // ownership. Retry only the blocked decisions on the next shared index
  // revision, after discarding their speculative links and effect intervals.
  std::pmr::vector<DeferredCondition> deferred_conditions(&arm_scratch);
  std::vector<WorkBlockId> postorder;
  if (!result.empty() && needs_prefixes) {
    header_regions.resize(graph.blocks.size());
    for (std::size_t i = 0; i < result.size(); ++i) {
      header_regions[result[i].header.value] = static_cast<std::uint32_t>(i + 1);
    }
    predicate_roots = IndexSelectionRoots(graph, evaluation, PredicateCopies::kTransparent);
    prefix_owner = predicate_prefixes();
    prefix_visits.resize(result.capacity());
    pending_prefixes.reserve(result.capacity());
    postorder = PhaseSelectionPostorder(graph);
    for (const auto id : postorder) {
      const auto b = id.value;
      if (header_regions[b] || parent[b] || !branch_header(b)) continue;
      // A later decision and its exact arm copies can complete a predicate
      // prefix of an earlier short-circuit condition in the same traversal.
      // A prelinked decision can still need a nested arm. Close it before
      // visiting its consumers, and retain the existing links for replay.
      if (expanded_prefix) consider(b, true);
      if (const auto deferred = compose_condition(id)) {
        deferred_conditions.push_back(*deferred);
      }
    }
  }
  // Inner links first: a later header may already be found, an earlier one
  // not. Each round adds at least one enclosing link; a constant bound keeps
  // discovery linear (a longer chain stays opaque).
  bool partial = false;
  for (const auto& region : result) {
    partial |= !region.complete_phi ||
        (evaluation.phase_prefix_domain == PhasePrefixDomain::kSelection && phi_producer(region.merged).has_value());
  }
  if (partial && header_regions.empty()) {
    header_regions.resize(graph.blocks.size());
    for (std::size_t i = 0; i < result.size(); ++i) { header_regions[result[i].header.value] = static_cast<std::uint32_t>(i + 1); }
  }
  // Preserve reverse discovery order. Only unclaimed branch headers can
  // become nested selections. A rejected suffix already saw the last region
  // revision unless a deferred condition advanced it or prefix owners changed.
  std::vector<WorkBlockId> pending_headers;
  if (partial) {
    for (std::size_t b = graph.blocks.size(); b-- > 0;)
      if (!header_regions[b] && !parent[b] && branch_header(b))
        pending_headers.push_back(WorkBlockId{static_cast<std::uint32_t>(b)});
  }
  auto retry_count = pending_headers.size();
  for (std::size_t round = 0; round < 16 && (retry_count || !deferred_conditions.empty()); ++round) {
    const auto before = result.size();
    if (use_enclosures) prefix_owner = predicate_prefixes();
    std::size_t kept = 0, next_retry = 0;
    for (std::size_t i = 0; i < pending_headers.size(); ++i) {
      const auto id = pending_headers[i];
      if (header_regions[id.value] || parent[id.value]) continue;
      if (i < retry_count) consider(id.value, true);
      if (header_regions[id.value]) {
        next_retry = kept;
        // A new child can also unblock the previously unchanged suffix.
        retry_count = pending_headers.size();
      } else {
        pending_headers[kept++] = id;
      }
    }
    pending_headers.resize(kept);
    const auto after_headers = result.size();
    std::size_t waiting = 0;
    for (const auto& condition : deferred_conditions) {
      const auto& [first, second] = condition.prefixes;
      const bool has_prefix = first || second;
      const bool ready = (first && header_regions[first->value]) || (second && header_regions[second->value]);
      if (has_prefix && !ready) {
        deferred_conditions[waiting++] = condition;
      } else if (const auto deferred = compose_condition(condition.header)) {
        deferred_conditions[waiting++] = *deferred;
      }
    }
    deferred_conditions.resize(waiting);
    if (result.size() == before) break;
    retry_count = use_enclosures || result.size() != after_headers ? kept : next_retry;
  }
  // Nested selection proof consumes the published regions, not the scratch
  // links that discovered them or their tentative event prefixes.
  const auto retire = []<class T, class A>(std::vector<T, A>& column) {
    std::vector<T, A>{column.get_allocator()}.swap(column);
  };
  if (selection_dependencies) {
    selection_dependencies.reset();
  }
  if (canonical_uses) {
    retire(canonical_uses->heads);
    retire(canonical_uses->next);
    canonical_uses.reset();
  }
  retire(link_slots);
  retire(parent);
  retire(scratch);
  retire(header_regions);
  retire(pending_headers);
  retire(prefix_visits);
  retire(pending_prefixes);
  condition_owners.reset();
  arm_owners.reset();
  exception_consumers.clear();
  copied_forwarding.clear();
  child_transfers.clear();
  decltype(deferred_conditions){&arm_scratch}.swap(deferred_conditions);
  decltype(links){&arm_scratch}.swap(links);
  decltype(condition_effects){&arm_scratch}.swap(condition_effects);
  decltype(pending_effects){&arm_scratch}.swap(pending_effects);
  decltype(arm_effects){&arm_scratch}.swap(arm_effects);
  decltype(copy_sources){&arm_scratch}.swap(copy_sources);
  // A prefix can feed both a branch predicate and that branch's exact phi
  // edge. Keep incomplete candidates in the ownership input until the nested
  // walk decides which families cover every incoming edge.
  // Candidates are immutable throughout the nested walk. Borrow the current
  // index on demand, including any last revision from the discovery loop.
  auto nested = NestedPhaseSelections(graph, evaluation, result, {inputs, copies, uses},
      incoming, staged, roots, [&] { return predicate_prefixes(); }, references(), std::move(postorder));
  {
    std::size_t kept = 0;
    for (std::size_t i = 0; i < result.size(); ++i) {
      if (!result[i].complete_phi && !result[i].parent) continue;
      if (kept != i) result[kept] = std::move(result[i]);
      ++kept;
    }
    result.resize(kept);
  }
  if (!nested.empty()) {
    enum class Replacement : std::uint8_t { kNone, kAppend, kInsert, kInserted };
    std::vector<Replacement> claimed; claimed.resize(graph.values.size());
    bool attached = false;
    for (const auto& region : nested) {
      auto& slot = claimed[region.merged.value];
      if (region.prefix_parent) { slot = Replacement::kInsert; attached = true; }
      else if (slot == Replacement::kNone) slot = Replacement::kAppend;
    }
    if (attached) {
      // Child regions must precede the outer selection whose prefix consumes
      // them. Splice at the old decision, retaining relative order inside
      // the replacement family and the existing order of unrelated regions.
      using Insertion = std::pair<ValueId, std::size_t>;
      std::vector<Insertion> insertions;
      insertions.resize(nested.size());
      std::size_t count = 0;
      for (std::size_t i = 0; i < nested.size(); ++i) {
        const auto value = nested[i].merged;
        if (claimed[value.value] == Replacement::kInsert) insertions[count++] = {value, i};
      }
      insertions.resize(count);
      std::sort(insertions.begin(), insertions.end());
      std::vector<SelectionRegion> ordered;
      const auto capacity = result.size() + nested.size();
      ordered.reserve(capacity);
      for (auto& region : result) {
        auto& slot = claimed[region.merged.value];
        if (slot == Replacement::kNone) ordered.push_back(std::move(region));
        if (slot != Replacement::kInsert) continue;
        for (auto at = std::lower_bound(insertions.begin(), insertions.end(), Insertion{region.merged, 0});
             at != insertions.end() && at->first == region.merged; ++at) {
          ordered.push_back(std::move(nested[at->second]));
        }
        slot = Replacement::kInserted;
      }
      result = std::move(ordered);
    } else {
      std::size_t kept = 0;
      for (std::size_t i = 0; i < result.size(); ++i) {
        if (claimed[result[i].merged.value] != Replacement::kNone) continue;
        if (kept != i) result[kept] = std::move(result[i]);
        ++kept;
      }
      result.resize(kept);
    }
    for (auto& region : nested) {
      const auto replacement = claimed[region.merged.value];
      if (replacement == Replacement::kInsert) throw EvaluationError::kOwnership;
      if (replacement == Replacement::kAppend) result.push_back(std::move(region));
    }
  }
  if (arguments && evaluation.phase_prefix_domain == PhasePrefixDomain::kSelection)
    *arguments = std::move(reference_inputs);
  if (literal_roots && borrow_literals && !result.empty() &&
      evaluation.phase_prefix_domain == PhasePrefixDomain::kSelection)
    *literal_roots = std::move(roots);
  return result;
}
std::vector<SelectionRegion> FindPhasedPhiSelections(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, std::optional<ReferenceArguments>* arguments, std::vector<std::uint8_t>* repeated_immediates,
    std::vector<analysis::OpId>* literal_roots) {
  std::optional<ReferenceArguments> discovered_arguments;
  auto regions = DiscoverPhasedPhiSelections(graph, evaluation, arguments ? &discovered_arguments : nullptr, repeated_immediates, literal_roots);
  if (discovered_arguments) {
    *arguments = std::move(discovered_arguments);
  }
  return regions;
}
// Bind graph candidates to the actual exception-control owner before emission.
// Control IDs never substitute for phase-block IDs in the discovery algorithm.
std::vector<SelectionRegion> FindPhasedSelections(const analysis::ValueProgram& graph,
    const ControlPlan& control, const EvaluationPlan& evaluation, const ExceptionTreeInput* exceptions) {
  // Control nodes address projection units, not original phase blocks. Close
  // and forwarded-handler removal can change every later index. Bind only
  // PhaseControlUnit identities; wrappers/close ports cannot own a selection.
  // Assembly can hand this binding to its own TreeFlow check. Standalone
  // checks derive it for their independently supplied control input.
  const auto* projection = exceptions ? &exceptions->control : nullptr;
  const auto source_block = [&](const ControlNode& node) -> std::optional<analysis::WorkBlockId> {
    if (!std::holds_alternative<std::monostate>(node.synthetic)) return {};
    if (!projection) return node.block;
    const auto index = static_cast<std::size_t>(&node - control.nodes.data());
    if (index >= projection->units.size()) return {};
    const auto* phase = std::get_if<PhaseControlUnit>(&projection->units[index]);
    return phase ? std::optional{phase->block} : std::nullopt;
  };
  // A committed operand may join at the first phase of a protected body.
  // Reuse the wrapper's original entry without claiming its body or changing
  // the statement-backed choices that still own their original Phi copies.
  const auto joins = [&](ControlId next, const SelectionRegion& selection) {
    if (next.value >= control.nodes.size()) return false;
    const auto& node = control.nodes[next.value];
    if (source_block(node) == selection.join) return true;
    if (!exceptions || !std::holds_alternative<std::monostate>(node.synthetic) ||
        exceptions->regions.revision != graph.revision || exceptions->regions.cfg_revision != graph.cfg_revision)
      return false;
    return evaluation.operations[selection.branch.value].kind == EvaluationKind::kLogicalValue &&
        selection.merged.value < evaluation.logical_values.size() &&
        evaluation.logical_values[selection.merged.value] == selection.branch &&
        ExceptionNodeBlock(*exceptions, {next.value}) == selection.join;
  };
  using namespace analysis;
  std::vector<OpId> literal_roots;
  auto regions = FindPhasedPhiSelections(graph, evaluation, nullptr, nullptr, &literal_roots);
  // A retained phi binding cannot stand in for an expression-valued prefix.
  // Keep the ordinary statement regions if any child lacks its sealed value
  // certificate. The graph candidate alone never claims executable ownership.
  std::vector<std::uint8_t> unavailable; unavailable.resize(graph.ops.size());
  bool has_unavailable = false;
  for (const auto& region : regions) {
    if (region.prefix_parent && evaluation.operations[region.branch.value].kind != EvaluationKind::kLogicalValue) {
      unavailable[region.prefix_parent->value] = 1;
      has_unavailable = true;
    }
  }
  if (has_unavailable) {
    {
      // A discarded prefix owner can itself supply a nested Phi arm. Close
      // both dependencies before removing any rows the binding proof needs.
      // Nested discovery can splice regions, so do not rely on their order.
      const SelectionScopeIndex index(graph.ops.size(), regions);
      std::vector<SelectionScopeOrdinal> pending;
      pending.resize(regions.size());
      pending.clear();
      for (std::size_t i = 0; i < regions.size(); ++i) {
        if (unavailable[regions[i].branch.value]) pending.push_back(static_cast<SelectionScopeOrdinal>(i));
      }
      for (std::size_t i = 0; i < pending.size(); ++i) {
        const auto& region = regions[pending[i]];
        for (const auto owner : {region.parent, region.prefix_parent}) {
          if (!owner || unavailable[owner->value]) continue;
          unavailable[owner->value] = 1;
          if (const auto next = index.Find(*owner)) pending.push_back(*next);
        }
      }
    }
  }
  std::size_t retained = 0;
  for (std::size_t i = 0; i < regions.size(); ++i) {
    auto& region = regions[i];
    if (unavailable[region.branch.value]) continue;
    if (region.prefix_parent && unavailable[region.prefix_parent->value]) region.prefix_parent.reset();
    if (retained != i) regions[retained] = std::move(region);
    ++retained;
  }
  regions.resize(retained);
  auto bindings = FindPhaseSelectionBindings(graph, evaluation, regions, literal_roots);
  std::vector<OpId>{}.swap(literal_roots);
  std::vector<std::optional<std::size_t>> binding_indices;
  binding_indices.resize(graph.ops.size());
  for (std::size_t i = 0; i < bindings.size(); ++i) {
    binding_indices[bindings[i].branch.value] = i;
  }
  std::vector<std::optional<ControlId>> headers;
  std::vector<std::uint8_t> counts;
  headers.resize(graph.blocks.size()); counts.resize(graph.blocks.size());
  for (std::size_t i = 0; i < control.nodes.size(); ++i) {
    const auto& node = control.nodes[i];
    const auto block = source_block(node);
    if (!node.arms || !block || block->value >= headers.size()) continue;
    if (counts[block->value]) { headers[block->value].reset(); continue; }
    counts[block->value] = 1; headers[block->value] = ControlId{static_cast<std::uint32_t>(i)};
  }
  struct PredicatePrefix { OpId parent; WorkBlockId join; };
  std::vector<std::optional<PredicatePrefix>> predicate_prefixes;
  for (const auto& region : regions) {
    if (!region.prefix_parent) continue;
    if (predicate_prefixes.empty()) predicate_prefixes.resize(graph.blocks.size());
    predicate_prefixes[region.header.value] = PredicatePrefix{*region.prefix_parent, region.join};
  }
  // A standalone catch save has no expression to carry it when a statement
  // arm becomes a selected operand. Keep that path in ordinary control.
  // Use the final copy placements: uniform staging is only a discovery domain.
  const auto statement_stage = [&](OpId id, const WorkBlock& block) {
    if (!evaluation.exceptions ||
        Disposition(evaluation.operations[id.value].kind) != EvaluationDisposition::kAnchor) return false;
    const auto& emission = evaluation.exception_emission;
    if (!emission.entries.empty() && emission.entries[id.value]) {
      const auto& group = emission.groups[*emission.entries[id.value]];
      if (group.count && Disposition(evaluation.operations[group.root.value].kind) ==
          EvaluationDisposition::kAnchor) return true;
    }
    const auto& phis = *evaluation.phis;
    for (std::uint32_t i = 0; i < block.edge_count; ++i) {
      const EdgeId edge{block.first_edge.value + i};
      const auto& flow = graph.edges[edge.value];
      if (flow.kind != FlowEdgeKind::kException || graph.phases[flow.source.value].operation != id) continue;
      const IncomingKey incoming{edge};
      const auto bundle = std::lower_bound(phis.bundles.begin(), phis.bundles.end(), incoming,
          [&](const PhiBundle& row, const IncomingKey& key) {
            return IncomingLess(row.incoming, key);
          });
      if (bundle == phis.bundles.end() || !SameIncoming(bundle->incoming, incoming)) continue;
      const auto index = static_cast<std::size_t>(bundle - phis.bundles.begin());
      if (!emission.bundles.empty() && emission.bundles[index]) continue;
      const auto& copies = *evaluation.exceptions;
      for (std::size_t copy = bundle->first; copy < std::size_t(bundle->first) + bundle->count; ++copy) {
        if (ProtocolConsumedCopy(copies, phis, copy)) continue;
        const auto slot = copies.staging[copy];
        if (slot && exceptions && exceptions->result_stages &&
            ProvenResultStageSlot(exceptions->result_stages->stages, *slot)) continue;
        return true;
      }
    }
    return false;
  };
  const auto statement_backed = [&](const SelectionRegion& region) {
    return evaluation.operations[region.branch.value].kind == EvaluationKind::kRoot ||
        (binding_indices[region.branch.value] && !region.arm_prefixes.empty());
  };
  const bool track_close_guards = evaluation.for_of && evaluation.cells;
  const auto note_guard = [&](OpId id, SelectionRegion& selection) {
    if (evaluation.operations[id.value].kind != EvaluationKind::kCellGuard) return;
    auto& guards = selection.initialized_guards;
    if (guards.size() == guards.capacity()) {
      const auto old = guards.capacity();
      const auto wanted = old ? std::min(graph.ops.size(), 2 * old) : 1;
      RequireTree(wanted > old, TreeStructureError::kOwnership);
      guards.reserve(wanted);
    }
    guards.push_back(id);
  };
  const auto path = [&](std::optional<ControlId> first, EdgeId edge, WorkBlockId terminal,
                        bool child, SelectionRegion& owner, bool consequent) {
    // A statement-backed selection replaces its ordinary statement arms.
    // Bind their final execution owners, including effects left standalone
    // after operand composition. A graph candidate cannot move such a root
    // into the parent block or make it part of the selected value.
    const bool check_prefixes = statement_backed(owner);
    auto effects = check_prefixes ? owner.ArmEffects(consequent) : std::span<const OpId>{};
    std::span<const OpId> child_prefix;
    if (check_prefixes && child) {
      const auto branch = graph.phases[terminal.value].operation;
      if (branch && binding_indices[branch->value])
        child_prefix = bindings[*binding_indices[branch->value]].prefix;
    }
    auto expected = graph.edges[edge.value].target;
    for (std::size_t visited = 0; first && visited < control.nodes.size(); ++visited) {
      const auto& node = control.nodes[first->value];
      const auto original = source_block(node);
      if (!original || *original != expected) return false;
      const auto& block = graph.blocks[original->value];
      // Graph discovery may propose an expression prefix for a nested operand.
      // Replaying the source path requires an actual owner for each retained
      // root. Otherwise the ordinary statement arm must keep that root lazy.
      for (std::uint32_t i = 0; (check_prefixes || track_close_guards) && i < block.op_count; ++i) {
        const OpId id{block.first_op.value + i};
        const auto& op = graph.ops[id.value];
        if (op.life != ValueLife::kLive) continue;
        if (track_close_guards) note_guard(id, owner);
        if (!check_prefixes) continue;
        if (statement_stage(id, block) || RetainedLiteralCommitOwner(evaluation, id)) return false;
        if (!child_prefix.empty() && child_prefix.front() == id) {
          child_prefix = child_prefix.subspan(1);
          continue;
        }
        if (!effects.empty() && effects.front() == id) {
          effects = effects.subspan(1);
          continue;
        }
        if (evaluation.operations[id.value].kind != EvaluationKind::kRoot ||
            std::holds_alternative<ValueBranch>(op.operation) ||
            std::holds_alternative<ValueJump>(op.operation) ||
            RetainedLiteralAllocation(evaluation, id) || LiteralFieldPrefix(evaluation, id) ||
            evaluation.argument_prefixes.Owns(id) ||
            (id.value < evaluation.phase_prefixes.size() && evaluation.phase_prefixes[id.value])) continue;
        return false;
      }
      if (original == terminal)
        return child_prefix.empty() && effects.empty() &&
            (child ? node.arms.has_value() : !node.arms && !node.next);
      if (const auto prefix = predicate_prefixes.empty() ? std::nullopt : predicate_prefixes[original->value];
          node.arms && prefix && prefix->parent == owner.branch) {
        expected = prefix->join; first = node.next; continue;
      }
      if (node.arms || node.decision) return false;
      std::optional<EdgeId> normal;
      for (std::uint32_t e = 0; e < block.edge_count; ++e) {
        const EdgeId candidate{block.first_edge.value + e};
        if (graph.edges[candidate.value].kind == FlowEdgeKind::kException) continue;
        if (normal) return false;
        normal = candidate;
      }
      if (!normal) return false;
      expected = graph.edges[normal->value].target; first = node.next;
    }
    return false;
  };
  std::size_t kept = 0;
  for (auto& region : regions) {
    if (!headers[region.header.value]) continue;
    if (region.copy_arms && !FindPhaseSelectionOperand(graph, evaluation, region.branch)) continue;
    // A fused family needs its checked execution owner; a retained binding
    // needs original control ownership. Discovery grants neither placement.
    if (region.parent) {
      if (!binding_indices[region.branch.value] && (region.branch.value >= evaluation.phase_children.size() ||
          evaluation.phase_children[region.branch.value] != region.parent)) continue;
    } else if (std::holds_alternative<SelectionChild>(region.right) ||
               std::holds_alternative<SelectionChild>(*region.consequent)) {
      const auto* owner = FindPhaseSelectionOperand(graph, evaluation, region.branch);
      if (!owner && !binding_indices[region.branch.value]) continue;
    }
    // Discovery may cross an effectful scalar-test path, but only its
    // operand/original-site certificate owns those conditional snapshots.
    // Without that certificate retain the ordinary statement decision.
    bool condition_effects = false, condition_stage = false;
    const bool check_condition_stage = statement_backed(region);
    for (const auto phase : region.condition_phases) {
      const auto& block = graph.blocks[phase.value];
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        const OpId id{block.first_op.value + i};
        const auto& op = graph.ops[id.value];
        if (op.life != ValueLife::kLive) continue;
        condition_effects |= HasOrderedEffect(op);
        condition_stage |= check_condition_stage && statement_stage(id, block);
        if (track_close_guards) note_guard(id, region);
      }
    }
    if (condition_stage) continue;
    if ((condition_effects || !region.arm_effects.empty()) && !binding_indices[region.branch.value] &&
        !FindPhaseSelectionOperand(graph, evaluation, region.branch)) continue;
    const auto& node = control.nodes[headers[region.header.value]->value];
    if (region.parent) {
      if (node.next && source_block(control.nodes[node.next->value]) != region.join) continue;
    } else if (!node.next || !joins(*node.next, region)) continue;
    const auto* last = &node; std::size_t phase = 0, blocks = 0; bool bound = true;
    region.condition_blocks.resize(region.condition_phases.size());
    for (std::size_t i = 1; i < region.conditions.size() && bound; ++i) {
      const auto& condition = region.conditions[i];
      const auto taken = region.conditions[i - 1].shared_on_taken;
      ControlId at{};
      std::optional<ControlId> terminal;
      if (last->decision) {
        if (last->decision->evaluate_on_taken == taken ||
            last->decision->shared_on_taken != condition.shared_on_taken) { bound = false; break; }
        at = last->decision->evaluate; terminal = last->decision->predicate.value_or(at);
      } else {
        // When the shared outcome is the join itself, ordinary control puts
        // the next test in the sole nonempty arm. Bind that existing owner.
        if (!condition.shared_input || !last->arms) { bound = false; break; }
        const auto shared = taken ? last->arms->taken : last->arms->fallthrough;
        const auto other = taken ? last->arms->fallthrough : last->arms->taken;
        if (shared || !other) { bound = false; break; }
        at = *other;
      }
      bool found = false;
      for (std::size_t visited = 0; visited < control.nodes.size(); ++visited) {
        const auto& part = control.nodes[at.value];
        if (phase >= region.condition_phases.size() || source_block(part) != region.condition_phases[phase] ||
            !std::holds_alternative<std::monostate>(part.synthetic)) { bound = false; break; }
        const auto source = region.condition_phases[phase++];
        if (const auto prefix = predicate_prefixes.empty() ? std::nullopt : predicate_prefixes[source.value];
            prefix && prefix->parent == region.branch) {
          if (!part.arms || !part.next || source_block(control.nodes[part.next->value]) != prefix->join) {
            bound = false; break;
          }
          if (region.prefix_regions.size() == region.prefix_regions.capacity()) {
            const auto capacity = region.prefix_regions.empty() ? 1 :
                std::min(regions.size(), region.prefix_regions.size() * 2);
            region.prefix_regions.reserve(capacity);
          }
          region.prefix_regions.push_back(at); at = *part.next; continue;
        }
        region.condition_blocks[blocks] = at; region.condition_phases[blocks++] = source;
        const auto& site = graph.phases[source.value];
        if (terminal ? at == *terminal : site.phase == ExceptionPhase::kCommit && site.operation == condition.branch) {
          last = &part; found = part.arms && site.operation == condition.branch; break;
        }
        if (part.arms || part.decision || !part.next) { bound = false; break; }
        at = *part.next;
      }
      bound &= found;
    }
    if (!bound || phase != region.condition_phases.size() || last->decision) continue;
    region.condition_blocks.resize(blocks); region.condition_phases.resize(blocks);
    const bool first_taken = region.conditions.front().shared_on_taken;
    const bool last_taken = region.conditions.back().shared_on_taken;
    const auto first = graph.blocks[region.header.value].first_edge;
    const auto end = graph.blocks[source_block(*last)->value].first_edge;
    const auto shared = first_taken ? node.arms->taken : node.arms->fallthrough;
    const auto fallback = last_taken ? last->arms->fallthrough : last->arms->taken;
    // A bare arm has no control node: its branch edge must enter the join.
    const auto bound_arm = [&](std::optional<ControlId> start, EdgeId edge,
                               std::optional<WorkBlockId> terminal, bool child, bool consequent) {
      if (!terminal) return !start && region.ArmEffects(consequent).empty() &&
          graph.edges[edge.value].target == region.join;
      return path(start, edge, *terminal, child, region, consequent);
    };
    if (!bound_arm(shared, EdgeId{first.value + (first_taken ? 0U : 1U)}, region.keep,
            std::holds_alternative<SelectionChild>(*region.consequent), true) ||
        !bound_arm(fallback, EdgeId{end.value + (last_taken ? 1U : 0U)}, region.evaluate,
            std::holds_alternative<SelectionChild>(region.right), false)) continue;
    region.keep_path = shared; region.evaluate_path = fallback;
    if (&regions[kept] != &region) regions[kept] = std::move(region);
    ++kept;
  }
  regions.resize(kept);
  // No prefix is consumed before all control children have a bound owner.
  // This also preserves old statement output across a try-wrapper boundary.
  std::vector<std::optional<std::size_t>> indices; indices.resize(graph.ops.size());
  std::vector<std::uint8_t> closed; closed.resize(regions.size());
  for (std::size_t i = 0; i < regions.size(); ++i) { indices[regions[i].branch.value] = i; }
  for (std::size_t i = 0; i < regions.size(); ++i) {
    bool complete = true;
    for (const auto* arm : {&regions[i].right, &*regions[i].consequent}) {
      if (const auto* child = std::get_if<SelectionChild>(arm))
        complete &= indices[child->branch.value] && closed[*indices[child->branch.value]];
    }
    for (const auto prefix : regions[i].prefix_regions) {
      const auto block = source_block(control.nodes[prefix.value]);
      const auto branch = block ? graph.phases[block->value].operation : std::nullopt;
      complete &= branch && indices[branch->value] && closed[*indices[branch->value]];
    }
    for (const auto prefix : regions[i].arm_prefixes) {
      complete &= indices[prefix.value] && closed[*indices[prefix.value]];
    }
    closed[i] = complete;
  }
  for (std::size_t i = regions.size(); i-- > 0;) {
    auto& region = regions[i];
    // Discovery can attach an already proved value as a candidate prefix of
    // a larger selection. If that parent has no projected owner, ordinary
    // control still owns its region. Keep the child's independently checked
    // operand route. Shared-join arms still require their actual parent.
    if (!region.parent && region.prefix_parent &&
        (!indices[region.prefix_parent->value] || !closed[*indices[region.prefix_parent->value]]) &&
        evaluation.operations[region.branch.value].kind == EvaluationKind::kLogicalValue)
      region.prefix_parent.reset();
    const auto parent = region.parent ? region.parent : region.prefix_parent;
    if (parent) closed[i] &= indices[parent->value] && closed[*indices[parent->value]];
  }
  kept = 0;
  for (std::size_t i = 0; i < regions.size(); ++i) {
    if (!closed[i]) continue;
    auto& region = regions[i];
    // Enclosing arm checks borrow the exact terminal child's original
    // prefix. Keep its certificate intact until all its consumers bind.
    if (const auto index = binding_indices[region.branch.value]) {
      region.original_prefix = std::move(bindings[*index].prefix);
      region.original_condition_prefixes = std::move(bindings[*index].condition_prefixes);
    }
    if (kept != i) regions[kept] = std::move(regions[i]);
    ++kept;
  }
  regions.resize(kept); return regions;
}
}  // namespace abcd::source
