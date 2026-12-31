// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phase_evaluation.h"
#include "selection_predicate.h"
#include "phase_snapshot_reads.h"
#include "selection_scope.h"
#include <algorithm>
#include <array>
#include <bit>
#include <iterator>
#include <limits>
#include <map>
#include <ranges>
#include <tuple>
#include <type_traits>

#include "../analysis/phased_availability_scope.h"
#include "../analysis/value_edits.h"
#include "../analysis/value_flow.h"
#include "assignment_values.h"
#include "call_plan.h"
#include "checked_read_event.h"
#include "derived_native_protocol.h"
#include "evaluation_aliases.h"
#include "evaluation_flow.h"
#include "evaluation_failure.h"
#include "evaluation_liveness.h"
#include "for_in_evaluation.h"
#include "for_of_evaluation.h"
#include "literal_event_view.h"
#include "literal_field_forest.h"
#include "literal_reference_view.h"
#include "logical_evaluation.h"
#include "logical_regions.h"
#include "member_update.h"
#include "phase_composition.h"
#include "phase_corridor.h"
#include "phase_predicate_prefix.h"
#include "phi_copy_checks.h"
#include "recovery_scratch.h"
#include "reference_arguments.h"

namespace abcd::source {
namespace {
using namespace analysis;
void Require(bool value) { if (!value) throw EvaluationError::kOwnership; }
bool MemberRead(const ValueOperation& operation) {
  return std::holds_alternative<ValueNamedRead>(operation) || std::holds_alternative<ValuePropertyRead>(operation);
}
// A plain call's callee read: evaluated before the arguments, no receiver.
bool BindingRead(const ValueOperation& operation) {
  return std::holds_alternative<ValueGlobalRead>(operation) || std::holds_alternative<ValueModuleRead>(operation) ||
      std::holds_alternative<ValueLexicalLoad>(operation);
}
bool Pure(const ValueOp& op) {
  return op.normal == LanguageEffect::kNone && op.before_throw == LanguageEffect::kNone &&
      op.exceptional == ExceptionalCompletion::kImpossible;
}
class OperandSelections {
 public:
  enum class Mode { kDiscover, kArrayInputs, kReplay };
  OperandSelections(const ValueProgram& graph, const EvaluationPlan& plan, std::span<const SelectionRegion> regions, std::span<const OpId> literal_roots,
      const ReferenceArguments* arguments = nullptr,
      std::span<const PhaseArgumentOperand> earlier_arguments = {})
      : graph_(graph), plan_(plan), roots_([&] {
          root_inputs_.resize(graph.ops.size());
          argument_inputs_.resize(graph.ops.size());
          return IndexPhaseInlineRoots(graph, plan, root_inputs_, argument_inputs_);
        }()),
        // Predicate ownership follows a proved literal's whole interval.
        // Keep original inline roots for callee and argument occurrences.
        predicates_(IndexPhasePredicatePrefixes(graph, plan,
            literal_roots.empty() ? std::span<const OpId>{roots_} : literal_roots, UsesPhasePredicateEnclosures(plan) ? regions : std::span<const SelectionRegion>{}, arguments,
            PhasePredicateOwnerIndex::kRetain, PhasedAvailabilityScope::Dominators(graph))),
        corridors_(graph, plan, PhaseLiteralIntervals::kInclude, CheckedReadFusion::kCompose) {
    // Selection indexes live only for this traversal. Their containers own
    // the storage directly. Only published plan storage crosses this boundary.
    incoming_.resize(graph.blocks.size());
    copied_.resize(graph.edges.size());
    callees_.resize(graph.values.size());
    heads_.resize(graph.values.size()); next_.resize(graph.uses.size());
    regions_ = regions;
    for (const auto& edge : graph.edges) {
      if (edge.kind != FlowEdgeKind::kException) ++incoming_[edge.target.value];
    }
    if (plan.phis) for (const auto& bundle : plan.phis->bundles) {
      if (const auto* edge = std::get_if<EdgeId>(&bundle.incoming)) copied_[edge->value] = !bundle.schedule.steps.empty();
    }
    std::optional<ValueIdentities> receiver_identities;
    for (std::size_t i = 0; i < graph.uses.size(); ++i) {
      const auto& use = graph.uses[i];
      if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use) ||
          IsArrayCursorInput(graph, plan, use)) continue;
      if (i < plan.assignment_values.size() && plan.assignment_values[i]) {
        const auto placement = BeforeLogicalFusion(graph, plan, plan.assignment_values[i]->value);
        // An already placed assignment produces this occurrence. Its RHS
        // remains the selected value's observation in the original graph.
        if (placement.kind == EvaluationKind::kInline &&
            placement.consumer == UseId{static_cast<std::uint32_t>(i)}) continue;
      }
      if (const auto* op = std::get_if<OpId>(&use.owner)) {
        const auto kind = BeforeLogicalFusion(graph, plan, op->value).kind;
        if (kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure) continue;
        // Predicate discovery already excludes a receiver guard discharged
        // by the derived-constructor proof. Scope replay uses the same
        // source observations of the prefix.
        if (kind == EvaluationKind::kReceiverGuard) continue;
        // A TDZ check the cell proof discharged observes nothing (`let TAG`).
        if (plan.cells && IsInitializedCellGuard(graph, *plan.cells, *op)) continue;
      }
      const auto operand = ResolveEvaluationOperand(plan, use.operand);
      if (const auto* value = std::get_if<ValueId>(&operand)) {
        // A native Reference evaluates the property base once. Its VM
        // receiver supplies that same value even through distinct SSA copies.
        if (use.role == OperandRole::kReceiver &&
            ReferenceReceiver(use, *value, receiver_identities)) continue;
        if (use.role == OperandRole::kCallee) {
          if (const auto* owner = std::get_if<OpId>(&use.owner)) {
            const auto* invoke = std::get_if<ValueInvoke>(&graph.ops[owner->value].operation);
            if (invoke && invoke->receiver == InvokeReceiver::kExplicit) callees_[value->value] = 1;
          }
        }
        next_[i] = heads_[value->value]; heads_[value->value] = static_cast<std::uint32_t>(i + 1);
      }
    }
    receiver_identities.reset();
    const auto index_argument = [&](const PhaseArgumentOperand& argument) {
      if (!argument.first) return;
      Require(argument.composed_prefix && argument.first->value < graph.ops.size() &&
          argument.producer.value < graph.ops.size() && argument.argument.value < graph.uses.size());
      if (earlier_arguments_.size() == earlier_arguments_.capacity()) {
        const auto previous = earlier_arguments_.capacity();
        RequireTree(GrowSyntax(earlier_arguments_, 1), TreeStructureError::kResourceLimit);
      }
      earlier_arguments_.push_back(&argument);
    };
    for (const auto& argument : earlier_arguments) { index_argument(argument); }
    for (const auto& row : plan.phase_selections) {
      for (const auto& argument : row.operands) index_argument(argument);
    }
    std::ranges::sort(earlier_arguments_, {}, ArgumentStart);
  }
  ~OperandSelections() {
    decltype(earlier_arguments_){}.swap(earlier_arguments_);
  }

  struct OperandSelection {
    std::size_t region;
    OpId consumer;
    UseId input;
    std::optional<OpId> transport;
    bool saved = false;
    bool eager = false;
  };
  struct PrefixOperand {
    OpId consumer;
    UseId input;
    bool proved_suffix = false;
  };
  struct LaterArgumentSlot { std::uint32_t index; };
  struct ChainedSelection {
    OpId branch;
    WorkBlockId join;
    std::optional<OpId> consumer;
  };
  struct ArmIntervals {
    const SelectionRegion* start = nullptr;
    std::optional<WorkBlockId> previous_join;
  };
  struct Group {
    std::size_t first, end;
    std::optional<std::size_t> parent, child, sibling;
    std::optional<OpId> execution, prefix_dispatch, enclosing_reference, lexical_anchor;
    std::optional<LaterArgumentSlot> later_argument;
    ArmIntervals arm;
  };
  struct LaterSelectionStep {
    enum class Kind : std::uint8_t { kReference, kPrefix, kDecision };
    UseId argument;
    OpId execution, consumer;
    std::size_t group;
    std::optional<WorkBlockId> join;
    Kind kind;
  };
  struct InlineReferences {
    std::span<const std::optional<std::size_t>> groups;
    std::vector<PhaseCallReference> used;
  };
  class LaterSelections {
   public:
    using Kind = LaterSelectionStep::Kind;
    LaterSelections(std::span<const Group> groups, const SelectionScopeIndex& region_index)
        : groups_(groups), region_index_(region_index) {}
    LaterArgumentSlot Bind(std::size_t group, UseId argument, OpId consumer) {
      Require(group < groups_.size() && groups_[group].execution &&
          group <= std::numeric_limits<std::uint32_t>::max());
      const Argument proof{argument, consumer, static_cast<std::uint32_t>(group)};
      if (!first_argument_) { first_argument_ = proof; return {0}; }
      Require(arguments_.size() + 1 < std::numeric_limits<std::uint32_t>::max() / kKindSlots);
      arguments_.push_back(proof);
      return {static_cast<std::uint32_t>(arguments_.size())};
    }
    void Record(OpId site, LaterArgumentSlot argument, Kind kind) {
      const auto encoded = kKindSlots * (argument.index + 1) + static_cast<std::uint32_t>(kind);
      if (!first_) {
        first_ = site; first_claim_ = encoded;
        return;
      }
      if (indices_.empty() && site == *first_) { first_claim_ = kAmbiguous; return; }
      if (indices_.empty()) {
        indices_.resize(region_index_.Operations());
        indices_[first_->value] = first_claim_;
      }
      auto& claim = indices_[site.value];
      claim = claim ? kAmbiguous : encoded;
    }
    void Save(OpId root, UseId argument) {
      if (saved_.empty()) { saved_.resize(region_index_.Operations()); }
      saved_[root.value] = argument;
    }
    std::optional<UseId> Saved(OpId root) const { return saved_.empty() ? std::nullopt : saved_[root.value]; }
    bool Enabled() const { return first_argument_.has_value(); }
    // An ambiguous claim does not certify a step, but still blocks falling
    // back to the separate predicate-owner index at this exact operation.
    bool HasClaim(OpId site) const { return Claim(site) != kMissing; }
    std::optional<LaterSelectionStep> Find(OpId site) const {
      const auto claim = Claim(site);
      if (claim <= kAmbiguous) return {};
      const auto index = claim / kKindSlots - 1;
      const auto kind = static_cast<Kind>(claim % kKindSlots);
      const auto& [argument, consumer, group] = index ? arguments_[index - 1] : *first_argument_;
      const auto join = kind == Kind::kDecision ?
          std::optional{region_index_.Regions()[region_index_.At(site)].join} : std::nullopt;
      return LaterSelectionStep{argument, *groups_[group].execution, consumer, group, join, kind};
    }

   private:
    // Group availability and the exact occurrence are common to all these
    // claims. Keep one occurrence per admitted group and use the group's
    // existing execution root, giving an inline first claim no arena cost.
    static constexpr auto kKindSlots = std::bit_ceil(static_cast<std::uint32_t>(Kind::kDecision) + 1);
    static constexpr std::uint32_t kMissing = 0;
    static constexpr std::uint32_t kAmbiguous = 1;
    struct Argument { UseId occurrence; OpId consumer; std::uint32_t group; };
    std::uint32_t Claim(OpId site) const {
      if (!indices_.empty()) return indices_[site.value];
      return first_ == site ? first_claim_ : kMissing;
    }
    std::span<const Group> groups_;
    const SelectionScopeIndex& region_index_;
    std::optional<OpId> first_;
    std::uint32_t first_claim_ = kMissing;
    std::optional<Argument> first_argument_;
    std::vector<std::uint32_t> indices_;
    std::vector<Argument> arguments_;
    std::vector<std::optional<UseId>> saved_;
  };
  struct GroupDependencies {
    struct Dependent { std::size_t group; std::optional<std::size_t> next; };
    struct InlineExecution { std::size_t prerequisite, dependent, enclosure; PhaseCallReference reference; };
    GroupDependencies(std::size_t groups)
         {
      heads.resize(groups);
    }
    void Add(std::size_t prerequisite, std::size_t dependent) {
      if (prerequisite == dependent) return;
      edges.push_back({dependent, heads[prerequisite]});
      heads[prerequisite] = edges.size() - 1;
    }
    void DeferInline(std::size_t prerequisite, std::size_t dependent, std::size_t enclosure,
        PhaseCallReference reference) {
      if (inline_executions.size() == inline_executions.capacity()) {
        const auto previous = inline_executions.capacity();
        RequireTree(GrowSyntax(inline_executions, 1), TreeStructureError::kResourceLimit);
      }
      inline_executions.push_back({prerequisite, dependent, enclosure, reference});
    }
    std::vector<std::optional<std::size_t>> heads;
    std::vector<Dependent> edges;
    std::vector<InlineExecution> inline_executions;
  };
  bool ReferenceReceiver(const OperandUse& use, ValueId receiver,
      std::optional<ValueIdentities>& identities) {
    const auto* call = std::get_if<OpId>(&use.owner);
    if (!call || UsesExplicitReceiver(plan_, *call)) return false;
    const auto property = MemberProperty(graph_, plan_, *call);
    if (!property || !MemberReferenceInline(graph_, plan_, *call, *property)) return false;
    const auto& read = graph_.ops[property->value];
    const auto operand = ResolveEvaluationOperand(plan_, graph_.uses[read.first_use.value].operand);
    const auto* base = std::get_if<ValueId>(&operand);
    if (!base) return false;
    if (*base == receiver) return true;
    if (!identities) {
      auto analyzed = AnalyzeValueIdentities(graph_);
      if (const auto* error = std::get_if<ValueSimplifyError>(&analyzed)) {
        if (*error == ValueSimplifyError::kWorkLimit) throw EvaluationError::kWorkLimit;
        if (*error == ValueSimplifyError::kResourceLimit) throw EvaluationError::kResourceLimit;
        throw EvaluationError::kOwnership;
      }
      identities = std::get<ValueIdentities>(std::move(analyzed));
    }
    return identities->canonical[base->value] == identities->canonical[receiver.value];
  }
  bool HasGuardedArgument(const ReferenceArguments& arguments) {
    // Selection discovery already resolved aliases and the enclosing argument
    // for these occurrences. Export only the choice of replay domain; replay
    // still proves the original read, guard, catch state and every later event.
    for (const auto& pair : plan_.guarded_reads) {
      const auto value = ResolveEvaluationValue(plan_, pair.value);
      for (auto at = FirstUse(value); at; at = NextUse(*at)) {
        const auto& use = graph_.uses[at->value];
        if (const auto* owner = std::get_if<OpId>(&use.owner); owner && *owner == pair.guard) continue;
        if (arguments.NeedsMemberArgument(graph_, plan_, use)) return true;
      }
    }
    return false;
  }

  std::optional<UseId> PhiCopyInput(OpId id, const OpEvaluation& placement) const {
    if (placement.kind != EvaluationKind::kPhiInput) return {};
    const auto& op = graph_.ops[id.value];
    if (!std::holds_alternative<ValueCopy>(op.operation) || !CanErasePureOp(op)) return {};
    return placement.consumer;
  }
  bool ReadsAfterSave(ValueId observed, UseId saved_at, ValueId completed) {
    // A handler, incoming phi edge or earlier operand can bypass the save.
    // Use the original SSA completion point for every retained observation.
    const auto& availability = Availability();
    for (auto at = FirstUse(observed); at; at = NextUse(*at)) {
      if (*at == saved_at) continue;
      const auto* use = &graph_.uses[at->value];
      if (const auto* owner = std::get_if<OpId>(&use->owner)) {
        const auto& op = graph_.ops[owner->value];
        const auto edge_read = PhiCopyInput(*owner, BeforeLogicalFusion(graph_, plan_, owner->value));
        if (!edge_read) {
          if (!ValueAvailableAt(graph_, availability, completed, op.block, op.order)) return false;
          continue;
        }
        // This carrier's checked source placement reads on the edge.
        use = &graph_.uses[edge_read->value];
      }
      const auto* edge = use->incoming ? std::get_if<EdgeId>(&*use->incoming) : nullptr;
      if (!edge) return false;
      const auto source = graph_.edges[edge->value].source;
      if (!ValueAvailableAt(graph_, availability, completed, source, graph_.blocks[source.value].op_count))
        return false;
    }
    return true;
  }
  // A pure first test can save the selection once. Every other use must
  // follow that save, regardless of how the enclosing predicate or arm reads it.
  std::optional<OperandSelection> SaveSelectionAtTest(const SelectionRegion& region, std::size_t index,
      ValueId observed, std::optional<OpId> transport = {}) {
    // Phase blocks between the join and the next header hold only pure
    // operations on one edge; the first test may sit on that path.
    if (headers_.empty()) {
      // Built on first use: most selections are read once.
      headers_.resize(graph_.blocks.size());
      for (std::size_t i = 0; i < regions_.size(); ++i) {
        headers_[regions_[i].header.value] = static_cast<std::uint32_t>(i + 1);
      }
    }
    auto at_block = region.join;
    for (std::size_t visited = 0; !headers_[at_block.value]; ++visited) {
      const auto& block = graph_.blocks[at_block.value];
      if (block.edge_count != 1 || visited == graph_.blocks.size()) return {};
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        const auto& op = graph_.ops[block.first_op.value + i];
        if (op.life == ValueLife::kLive && !Pure(op)) return {};
      }
      const auto& edge = graph_.edges[block.first_edge.value];
      if (edge.kind == FlowEdgeKind::kException) return {};
      at_block = edge.target;
    }
    const auto& guard = regions_[headers_[at_block.value] - 1];
    // A nested guard can own the first test of a prefix evaluated inside
    // its parent. The whole selection family must publish that saved value.
    if (guard.branch == region.branch || (guard.parent && guard.parent != region.prefix_parent)) return {};
    const auto& availability = Availability();
    const auto position = [&](UseId input) {
      const auto& op = graph_.ops[std::get<OpId>(graph_.uses[input.value].owner).value];
      return std::tuple{availability.nodes[op.block.value].begin, op.order, input};
    };
    std::optional<UseId> first;
    std::optional<OpId> first_test;
    for (auto at = FirstUse(observed); at; at = NextUse(*at)) {
      // A register reload can be inlined into the first nullish test.
      // Save at its original input, but require the actual comparison to
      // complete before every later observation, including the keep edge.
      auto input = *at;
      const auto* owner = std::get_if<OpId>(&graph_.uses[input.value].owner);
      if (!owner || roots_[owner->value] != guard.branch) continue;
      while (const auto next = CopyDestination(input)) {
        const auto placement = BeforeLogicalFusion(graph_, plan_, owner->value);
        if (placement.kind != EvaluationKind::kInline || placement.consumer != next) break;
        input = *next;
        owner = std::get_if<OpId>(&graph_.uses[input.value].owner);
        if (!owner || roots_[owner->value] != guard.branch) break;
      }
      if (!owner || roots_[owner->value] != guard.branch || !Test(*owner, graph_.uses[input.value])) continue;
      const auto& op = graph_.ops[owner->value];
      if (!op.result || !availability.Dominates({region.join.value}, {op.block.value}) ||
          !ValueAvailableAt(graph_, availability, *op.result, guard.header, 0))
        continue;
      if (!first || position(*at) < position(*first)) {
        first = *at;
        first_test = *owner;
      }
    }
    if (!first) return {};
    const auto owner = std::get<OpId>(graph_.uses[first->value].owner);
    const auto& test = graph_.ops[first_test->value];
    if (!test.result || !Inert(region.join, test.block, true) ||
        !ReadsAfterSave(observed, *first, *test.result)) return {};
    return OperandSelection{index, owner, *first, transport, true};
  }
  bool Test(OpId id, const OperandUse& use) const {
    const auto& op = graph_.ops[id.value];
    if (!Pure(op)) return false;
    if (const auto* unary = std::get_if<ValueUnary>(&op.operation))
      return unary->op == UnaryOperator::kToBoolean || unary->op == UnaryOperator::kLogicalNot;
    return InspectNullishTest(graph_, plan_, op, ConstantEvidence::kAllowSelectionCopy, &use).has_value();
  }
  bool ReachesPhiInput(UseId input) {
    // Follow only single-consumer SSA transport. A phi on this path still
    // observes the original value at its own edge, through the original copy.
    for (;;) {
      const auto& use = graph_.uses[input.value];
      const auto* owner = std::get_if<OpId>(&use.owner);
      if (!owner) return use.role == OperandRole::kPhiInput;
      const auto& op = graph_.ops[owner->value];
      if (!std::holds_alternative<ValueCopy>(op.operation) || !Pure(op) ||
          !op.result || op.use_count != 1 || op.first_use != input) return false;
      const auto following = UniqueUse(*op.result);
      if (!following) return false;
      input = *following;
    }
  }
  std::optional<OpId> ReferenceLookup(OpId consumer) const {
    const auto& operation = graph_.ops[consumer.value];
    if (!std::holds_alternative<ValueInvoke>(operation.operation)) return {};
    const auto callee = ResolveEvaluationOperand(plan_, graph_.uses[operation.first_use.value].operand);
    const auto* value = std::get_if<ValueId>(&callee);
    const auto* read = value ? std::get_if<OpResult>(&graph_.values[value->value].origin) : nullptr;
    return read ? std::optional{read->op} : std::nullopt;
  }
  bool ExecutionBeforeLookup(OpId execution, OpId lookup) const {
    const auto& at = graph_.ops[lookup.value];
    return !predicates_.order->Dominators().nodes.empty() &&
        predicates_.order.Before(graph_, execution, at.block, at.order);
  }
  bool RetainedBeforeReference(const SelectionRegion& region, OpId consumer,
      std::optional<OpId> local_owner = {}) {
    if (!HasRetainedEvaluationValue(graph_, plan_, region.merged)) return false;
    const auto lookup = ReferenceLookup(consumer);
    if (!lookup) return false;
    // Argument ancestry can reach a future call through an expression that
    // already completed before its Reference. That expression can own the
    // selection locally, subject to the same interval and exception proof.
    if (local_owner && ExecutionBeforeLookup(*local_owner, *lookup)) return false;
    const auto& at = graph_.ops[lookup->value];
    return ValueAvailableAt(graph_, Availability(), region.merged, at.block, at.order);
  }
  bool HasOriginalReferenceInput(const SelectionRegion& region, OpId test, OpId consumer,
      const SelectionScopeIndex& index, const ReferenceArguments& arguments) {
    if (region.merged.value < plan_.logical_values.size() && plan_.logical_values[region.merged.value]) return false;
    // The same original argument occurrence remains after the callee has
    // been placed. Pending Reference demand does not determine whether the
    // enclosing test reads a value already saved before that lookup.
    const auto enclosing = index.Find(test);
    if (!enclosing) return false;
    const auto observed = UniqueUse(index.Regions()[*enclosing].merged);
    if (!observed) return false;
    const auto reference = arguments.ArgumentCall(graph_.uses[observed->value]);
    return reference && RetainedBeforeReference(region, *reference, roots_[consumer.value]);
  }
  bool RetainedBeforeLiteralField(const SelectionRegion& region, OpId test, UseId read,
      const SelectionScopeIndex& index) {
    if (region.prefix_parent || !plan_.literals || (plan_.literals->staged.empty() && !HasArraySelections(plan_)) ||
        (region.merged.value < plan_.logical_values.size() && plan_.logical_values[region.merged.value])) return false;
    const auto enclosing = index.Find(test);
    const auto observed = enclosing ? UniqueUse(index.Regions()[*enclosing].merged) : std::nullopt;
    if (!observed) return false;
    const auto occurrence = CopyDestination(*observed).value_or(*observed);
    const auto& input = graph_.uses[occurrence.value];
    const auto* field = std::get_if<OpId>(&input.owner);
    if (!field) return false;
    // A choice saved before allocation may feed a later element's test.
    // Keep its original phi and effects outside the construction. The test
    // must read the binding after allocation succeeds, on the original path.
    const auto retained = [&](OpId allocation) {
      if (!HasRetainedEvaluationValue(graph_, plan_, region.merged)) return false;
      const auto& at = graph_.ops[allocation.value];
      const auto& available = Availability();
      return PhaseCompletionPrecedes(graph_, available, allocation, read) &&
          ValueAvailableAt(graph_, available, region.merged, at.block, at.order);
    };
    if (SelectedArrayInput(plan_, occurrence) == index.Regions()[*enclosing].merged &&
        IsArrayInitialization(plan_, *field)) {
      const auto array = ArrayInitializations(plan_)->owners[field->value];
      return array && retained(*array);
    }
    if ((input.role != OperandRole::kStoredValue && input.role != OperandRole::kKey) ||
        !IsStagedLiteral(&*plan_.literals, *field)) return false;
    const auto& base = graph_.uses[graph_.ops[field->value].first_use.value];
    const auto operand = ResolveEvaluationOperand(plan_, base.operand);
    const auto* value = std::get_if<ValueId>(&operand);
    const auto* allocation = value ? std::get_if<OpResult>(&graph_.values[value->value].origin) : nullptr;
    return allocation && PhaseCorridors::Aggregate(graph_.ops[allocation->op.value].operation) &&
        HasOrderedEffect(graph_.ops[allocation->op.value]) && retained(allocation->op);
  }
  bool ControlOwns(const SelectionRegion& region) const {
    const auto& controls = plan_.phase_selection_controls;
    const auto control = std::lower_bound(controls.begin(), controls.end(), region.header,
        [&](const auto& entry, const auto header) { return entry.header < header; });
    const bool found = control != controls.end() && control->header == region.header;
    if (plan_.phase_selection_placement == PhaseSelectionPlacement::kValueRegions)
      return found && (control->join == region.join || (region.parent && !control->join));
    return region.parent.has_value() || !found;
  }
  bool CrossesInvocation(OpId producer, OpId consumer) const {
    if (!plan_.invocation_end) return false;
    const auto before_end = [&](OpId id) {
      const auto& origin = graph_.origins[graph_.ops[id.value].origin.value];
      return origin.original.value_or(origin.pc) < *plan_.invocation_end;
    };
    return before_end(producer) != before_end(consumer);
  }
  std::optional<OperandSelection> SaveSelectionAtArgument(const SelectionRegion& region, std::size_t index) {
    if (plan_.phase_prefix_domain != PhasePrefixDomain::kSelection || region.copy_arms) return {};
    struct SaveSite { UseId input; OpId call; ValueId completed; };
    std::optional<SaveSite> first;
    // A later argument to another call is also an observation. In the
    // dominator order, only the earliest candidate can precede all of them.
    for (auto at = FirstUse(region.merged); at; at = NextUse(*at)) {
      const auto& use = graph_.uses[at->value];
      const auto* owner = std::get_if<OpId>(&use.owner);
      if (!owner || use.role != OperandRole::kArgument ||
          !NeedsMemberReference(graph_, plan_, *owner)) continue;
      const auto& op = graph_.ops[owner->value];
      const auto* result = op.result ? std::get_if<OpResult>(&graph_.values[op.result->value].origin) : nullptr;
      if (!result || !result->commit || result->op != *owner) continue;
      if (first && Availability().nodes[graph_.ops[first->call.value].block.value].begin <=
          Availability().nodes[op.block.value].begin) continue;
      first = SaveSite{*at, *owner, *op.result};
    }
    // Keep a selection that already supplies a binding before the callee
    // lookup. Commit dominance only proves reads after the call.
    if (!first || RetainedBeforeReference(region, first->call) ||
        !ReadsAfterSave(region.merged, first->input, first->completed)) return {};
    return OperandSelection{index, first->call, first->input, {}, true};
  }
  std::optional<OperandSelection> Operand(const SelectionRegion& region, std::size_t index,
      const std::optional<ReferenceArguments>& arguments) {
    if (region.parent || !region.complete_phi || !ControlOwns(region)) return {};
    const auto head = FirstUse(region.merged);
    if (!head) return {};
    auto input = *head;
    const bool multiple = NextUse(*head).has_value();
    std::optional<OpId> transport;
    bool saved = false;
    if (multiple) {
      if (auto assignment = AssignedSelection(region, index)) return assignment;
      if (auto saved = SaveSelectionAtTest(region, index, region.merged)) return saved;
      if (auto argument = SaveSelectionAtArgument(region, index)) return argument;
    } else if (const auto* owner = std::get_if<OpId>(&graph_.uses[input.value].owner)) {
      // `sta v` keeps the joined value in a register first (-O0); the copy
      // carries it to the tests and the guarded reads.
      const auto& op = graph_.ops[owner->value];
      if (std::holds_alternative<ValueCopy>(op.operation) && Pure(op) && op.result && op.use_count == 1 &&
          op.first_use == input && MultipleUses(*op.result))
        if (auto saved = SaveSelectionAtTest(region, index, *op.result, *owner)) return saved;
    }
    if (multiple) {
      // `(a || b) || c`: read by the outer test (through a register copy) and
      // kept on the outer phi's edge. The test owns the expression.
      // `(a || b) ?? c`: the outer null and undefined tests both read it.
      std::optional<UseId> test; std::optional<OpId> carrier; std::size_t count = 0, tests = 0; bool kept = false;
      std::optional<OpId> forwarded_keep;
      for (auto at = FirstUse(region.merged); at; at = NextUse(*at)) {
        ++count; const auto& use = graph_.uses[at->value];
        if (const auto* owner = std::get_if<OpId>(&use.owner)) {
          const auto& op = graph_.ops[owner->value];
          if (ChainedTest(region, *owner, &use)) { ++tests; if (!test || *at < *test) test = *at; }
          else if (std::holds_alternative<ValueCopy>(op.operation) && Pure(op) && op.result && op.use_count == 1) {
            const auto next_use = UniqueUse(*op.result);
            if (!next_use) continue;
            if (const auto* reader = std::get_if<OpId>(&graph_.uses[next_use->value].owner); reader && ChainedTest(region, *reader)) {
              test = next_use; carrier = *owner; ++tests;
            } else if (ReachesPhiInput(*next_use)) {
              kept = true; forwarded_keep = *owner;
            }
          }
        } else kept |= use.role == OperandRole::kPhiInput;
      }
      if (count != tests + 1 || !test || !kept || (carrier && tests != 1)) return {};
      if (forwarded_keep) {
        // The first test saves the selection. A retained copy can read that
        // save only after the test has executed, even on another CFG path.
        const auto& test_op = graph_.ops[std::get<OpId>(graph_.uses[test->value].owner).value];
        const auto& copy = graph_.ops[forwarded_keep->value];
        if (!test_op.result ||
            !ValueAvailableAt(graph_, Availability(), *test_op.result, copy.block, copy.order)) return {};
      }
      input = *test; transport = carrier;
      // The predicate and kept edge are distinct observations. Save at the
      // first test even when there is only one predicate: the enclosing
      // selection may retain a conditional binding instead of collapsing to
      // a logical operator that implicitly shares its LHS value.
      saved = true;
    }
    if (const auto* owner = std::get_if<OpId>(&graph_.uses[input.value].owner); owner && !transport) {
      const auto& op = graph_.ops[owner->value];
      if (std::holds_alternative<ValueCopy>(op.operation)) {
        // A transparent SSA copy transports the selected value even when the
        // common evaluator already owns it inside its consumer. Root/inline
        // is representation, not identity or an execution-count obligation.
        // Canonical uses and the shared prefix/scope proof remain authoritative.
        const auto next = CopyDestination(input);
        if (!next) return {};
        transport = *owner; input = *next;
      }
    }
    const auto& use = graph_.uses[input.value];
    const auto* consumer = std::get_if<OpId>(&use.owner);
    if (!consumer) return {};
    const auto& operation = graph_.ops[consumer->value];
    if (ChainedTest(region, *consumer, &use)) return OperandSelection{index, *consumer, input, transport, saved};
    // The private spread has no ordinary expression shape. Its proof names
    // the actual source UseId, and the same selection interval owns the value
    // whether the consumer is a spread, an own write or a nested eager RHS.
    if (SelectedArrayInput(plan_, input) == region.merged && IsArrayInitialization(plan_, *consumer))
      return OperandSelection{index, *consumer, input, transport};
    const auto shape = DescribeEvaluation(operation.operation);
    if (!shape || shape->inputs != InputEvaluation::kEager || shape->NeedsSnapshot(plan_, *consumer, use.role) ||
        use.role == OperandRole::kReceiver || PredicateSnapshot(graph_, operation, use.operand)) {
      Refuse(*consumer, CallRouteGate::kConsumerShape); return {};
    }
    const bool member_argument = use.role == OperandRole::kArgument &&
        std::holds_alternative<ValueInvoke>(operation.operation);
    // A selected value saved before the callee remains an original binding.
    if (member_argument && RetainedBeforeReference(region, *consumer)) return {};
    // The same boundary applies through eager argument ancestry. Keep the
    // dominating phi at its original site, so only operands inside the
    // Reference interval participate in the enclosing expression group.
    if (!member_argument && arguments) {
      if (const auto call = arguments->ArgumentCall(use);
          call && RetainedBeforeReference(region, *call, roots_[consumer->value])) return {};
    }
    if (!member_argument && !PhaseCorridors::ConsumesOperands(operation.operation)) {
      Refuse(*consumer, CallRouteGate::kConsumerShape); return {};
    }
    return OperandSelection{index, *consumer, input, transport};
  }
  std::optional<OperandSelection> AssignedSelection(const SelectionRegion& region, std::size_t index) {
    if (plan_.assignment_values.empty() || region.copy_arms) return {};
    std::optional<UseId> result, stored;
    for (auto input = FirstUse(region.merged); input; input = NextUse(*input)) {
      auto& occurrence = plan_.assignment_values[input->value] ? result : stored;
      if (occurrence) return {};
      occurrence = input;
    }
    if (!result || !stored) return {};
    // The assignment proof owns the result read. The selected expression
    // supplies the original store's RHS, possibly through its pure copy.
    const auto write = *plan_.assignment_values[result->value];
    const auto& occurrence = graph_.uses[stored->value];
    if (occurrence.owner == decltype(occurrence.owner){write} && occurrence.role == OperandRole::kStoredValue)
      return OperandSelection{index, write, *stored, {}};
    const auto destination = CopyDestination(*stored);
    if (!destination) return {};
    const auto& use = graph_.uses[destination->value];
    if (use.owner != decltype(use.owner){write} || use.role != OperandRole::kStoredValue) return {};
    return OperandSelection{index, write, *destination, std::get<OpId>(occurrence.owner)};
  }
  struct StagedArmRequest { OpId call; bool proved = false; };
  std::vector<PhaseSelectionOperand> CheckAll(std::span<const SelectionRegion> regions,
      const std::optional<ReferenceArguments>& arguments,
      std::span<const std::optional<WorkBlockId>> argument_joins = {}, Mode mode = Mode::kDiscover,
      StagedArmRequest* independent_arm = nullptr) {
    regions_ = regions; headers_.clear();
    completed_operands_.clear();
    selection_branches_.resize(graph_.ops.size());
    bool reference_arguments = false;
    for (const auto& region : regions) {
      const auto observed = UniqueUse(region.merged);
      const auto kind = arguments && observed &&
          arguments->NeedsMemberArgument(graph_, plan_, graph_.uses[observed->value])
          ? SelectionBranch::kReferenceArgument : SelectionBranch::kSelection;
      reference_arguments |= kind == SelectionBranch::kReferenceArgument;
      MarkSelection(region, kind);
    }
    const SelectionScopeIndex region_index(graph_.ops.size(), regions);
    std::vector<OperandSelection> operands;
    operands.reserve(regions.size());
    std::vector<std::uint8_t> committed;
    if (mode != Mode::kDiscover) committed = IndexCommittedBranches();
    for (std::size_t i = 0; i < regions.size(); ++i) {
      // Replay the published placement before grouping dependencies. An
      // uncommitted operand can change another group's execution owner.
      // All regions still participate in proving arms, scope and order.
      if (mode == Mode::kReplay && !committed[regions[i].branch.value]) continue;
      if (mode == Mode::kArrayInputs && !committed[regions[i].branch.value]) {
        const auto input = UniqueUse(regions[i].merged);
        if (!input || SelectedArrayInput(plan_, *input) != regions[i].merged) continue;
      }
      // Retain the original branch and phi edge copies when a composition
      // invalidated its selection. Keep it in the scope and effect indexes.
      if (mode != Mode::kReplay && plan_.retain_branch == regions[i].branch) continue;
      if (auto input = Operand(regions[i], i, arguments)) operands.push_back(*input);
    }
    if (reference_arguments) PropagateReferencePrefixes(operands, region_index);
    std::size_t owned = 0;
    for (auto input : operands) {
      const auto& region = regions[input.region];
      // An invocation selection can supply a saved value to a resumption.
      // Its arms cannot execute there as inline operands.
      const auto root = OperandOwner(input);
      if (CrossesInvocation(region.branch, root)) continue;
      // A later test can read a value already saved before its enclosing
      // member Reference. Keep that selection at its original join even
      // when the test reaches the argument through an eager expression.
      // The outer group independently proves its own argument interval.
      if (arguments && HasOriginalReferenceInput(region, root, input.consumer, region_index, *arguments))
        continue;
      if (RetainedBeforeLiteralField(region, root, input.input, region_index)) continue;
      // A selection used inside an enclosing predicate supplies a complete
      // operand at its original join. Its expression owner can be reached
      // through any already owned eager operand, including a comparison.
      // An argument save is owned by its full Reference interval. Only
      // a saved test has a selection join that another prefix can cross.
      const bool saved_test = input.saved &&
          !std::holds_alternative<ValueInvoke>(graph_.ops[input.consumer.value].operation);
      if (saved_test || (root != region.branch && IsSelectionBranch(root))) {
        const bool eager = root != region.branch && IsSelectionBranch(root) &&
            !std::holds_alternative<ValueInvoke>(graph_.ops[input.consumer.value].operation);
        input.eager = eager;
        chained_.push_back({region.branch, region.join,
            eager ? std::optional{input.consumer} : std::nullopt});
        const auto range = predicates_.ranges[region.branch.value];
        if (chain_prefix_.empty() && (input.transport || range.count)) chain_prefix_.resize(graph_.ops.size());
        if (input.transport) chain_prefix_[input.transport->value] = 1;
        for (std::size_t p = 0; p < range.count; ++p) { chain_prefix_[predicates_.operations[range.first + p].value] = 1; }
      }
      if (input.transport) {
        if (transport_owners_.empty()) transport_owners_.resize(graph_.ops.size());
        transport_owners_[input.transport->value] = input.consumer;
      }
      operands[owned++] = input;
    }
    operands.resize(owned);
    std::sort(chained_.begin(), chained_.end(), [&](const auto& left, const auto& right) {
      return left.branch < right.branch;
    });
    std::sort(operands.begin(), operands.end(), [&](const auto& a, const auto& b) {
      return a.consumer != b.consumer ? a.consumer < b.consumer : a.input < b.input;
    });
    IndexEagerSuffixes(operands);
    std::vector<PhaseSelectionOperand> selected;
    std::vector<std::size_t> publication_groups;
    std::vector<UseId> publication_inputs;
    publication_groups.reserve(regions.size());
    publication_inputs.reserve(regions.size());
    selected.reserve(regions.size());
    std::vector<Group> groups;
    std::vector<std::optional<std::size_t>> branches, calls;
    std::vector<std::size_t> queue;
    branches.resize(graph_.ops.size()); queue.resize(operands.size());
    groups.reserve(operands.size());
    bool eager_arguments = false;
    for (std::size_t first = 0; first < operands.size();) {
      auto end = first + 1;
      while (end < operands.size() && operands[end].consumer == operands[first].consumer) { ++end; }
      const auto consumer = operands[first].consumer;
      const bool invoke = std::holds_alternative<ValueInvoke>(graph_.ops[consumer.value].operation);
      const bool find_eager_arguments = !invoke && !eager_arguments &&
          plan_.phase_prefix_domain == PhasePrefixDomain::kSelection &&
          PhaseCorridors::ConsumesOperands(graph_.ops[consumer.value].operation);
      bool copy_arms = false;
      for (auto i = first; i < end; ++i) {
        const auto& region = regions[operands[i].region];
        const auto branch = region.branch;
        if (find_eager_arguments) eager_arguments |= graph_.uses[operands[i].input.value].role == OperandRole::kArgument;
        copy_arms |= region.copy_arms;
        Require(!branches[branch.value]); branches[branch.value] = groups.size();
        for (const auto& condition : regions[operands[i].region].conditions) {
          Require(!branches[condition.branch.value] || branches[condition.branch.value] == groups.size());
          branches[condition.branch.value] = groups.size();
        }
      }
      const auto& last = operands[end - 1];
      const bool composed = !argument_joins.empty() &&
          argument_joins[last.input.value] == regions[last.region].join;
      if (calls.empty() && (invoke || AssignedArgument(consumer, roots_[consumer.value]) ||
          (composed && EnclosingArgument(consumer, roots_[consumer.value])) ||
          (arguments && PendingReferenceArgument(consumer, roots_[consumer.value])) ||
          (copy_arms && plan_.exception_stage_domain == ExceptionStageDomain::kUniform &&
           EnclosingArgument(consumer, roots_[consumer.value]))))
        calls.resize(graph_.ops.size());
      if (invoke) calls[consumer.value] = groups.size();
      groups.push_back({first, end}); first = end;
    }
    for (std::size_t i = regions.size(); i-- > 0;) {
      const auto& region = regions[i];
      // A sequence of selections can form a single eager operand. Its earlier
      // siblings precede the first test, even when it consumes the final join.
      // Bind that interval only once per original arm.
      const SelectionRegion* start = nullptr;
      std::optional<WorkBlockId> preceding;
      for (const auto branch : region.arm_prefixes) {
        const auto index = region_index.Find(branch);
        const auto owner = branches[branch.value];
        if (!index || !owner || regions[*index].prefix_parent != region.branch) {
          start = nullptr; preceding.reset();
          continue;
        }
        if (regions[*index].arm_entry) {
          start = &regions[*index];
          preceding.reset();
        }
        if (!start) continue;
        auto& group = groups[*owner];
        const auto& input = operands[group.first];
        // A saved eager operand between selections belongs to the same
        // lazy arm. Partition at each join, including intermediate consumers
        // whose result is itself saved before the final phi input.
        if (input.region == *index) group.arm.previous_join = preceding;
        preceding = regions[*index].join;
        // Eager siblings begin inside the same lazy arm even if their
        // consumer feeds another predicate before reaching the arm's phi.
        const auto root = roots_[input.consumer.value];
        const auto predicate = predicates_.Owner(root).value_or(root);
        const auto test = region_index.Find(predicate);
        const bool nested_test = test && regions[*test].parent == region.branch;
        const bool incoming = BeforeLogicalFusion(graph_, plan_, root.value).kind == EvaluationKind::kPhiInput;
        if (input.region == *index) {
          if (incoming) group.arm.start = start;
          else if (nested_test && HasSavedSibling(input.consumer, input.input)) group.arm.start = start;
        }
        if (incoming) start = nullptr;
      }
      // Index nested arm predicates under the same execution root.
      if (!region.parent || !branches[region.parent->value]) continue;
      const auto group = branches[region.parent->value];
      branches[region.branch.value] = group;
      for (const auto& condition : region.conditions) {
        branches[condition.branch.value] = group;
      }
    }
    std::size_t begin = 0, finish = 0;
    const auto own_execution = [&](const Group& group, OpId reference) {
      const auto lookup = ReferenceLookup(reference);
      return lookup && ExecutionBeforeLookup(roots_[operands[group.first].consumer.value], *lookup);
    };
    for (std::size_t i = 0; i < groups.size(); ++i) {
      auto& group = groups[i];
      group.parent = branches[OperandOwner(operands[group.first]).value];
      if (group.parent) {
        auto& parent = groups[*group.parent];
        const auto consumer = operands[parent.first].consumer;
        // A later predicate can read a selection already saved before the
        // enclosing Reference. Its original phi owns the earlier effects
        // and catches. Only dependent evaluations inside the interval must
        // publish together.
        if (std::all_of(operands.begin() + group.first, operands.begin() + group.end, [&](const auto& item) {
              return RetainedBeforeReference(regions[item.region], consumer);
            })) {
          group.parent.reset();
          // If the local consumer itself already completed before the later
          // lookup, recheck its own interval without the enclosing claim.
          // Retaining a value alone is insufficient to move its execution.
          if (own_execution(group, consumer)) queue[finish++] = i;
          continue;
        }
        group.sibling = parent.child; parent.child = i;
      } else queue[finish++] = i;
    }
    if (!calls.empty()) {
      // The inner call completes before the enclosing selection acquires its
      // result. Dominance order visits each independent prefix before its
      // consumer, independent of block layout and operation storage order.
      const auto& dom = Availability();
      const auto position = [&](std::size_t group) {
        const auto& op = graph_.ops[operands[groups[group].first].consumer.value];
        return std::tuple{dom.nodes[op.block.value].begin, op.order, group};
      };
      std::sort(queue.begin(), queue.begin() + finish, [&](auto a, auto b) {
        return position(a) < position(b);
      });
    }
    std::vector<std::size_t> nested;
    nested.resize(regions.size());
    GroupDependencies dependencies(groups.size());
    std::vector<std::pair<std::size_t, OpId>> pending_dispatch;
    std::optional<LaterSelections> later(std::in_place, groups, region_index);
    InlineReferences inline_calls{calls, {}};
    const auto depend_on_inline_calls = [&](std::size_t group, std::size_t enclosure) {
      for (const auto& reference : inline_calls.used) {
        const auto call = reference.call;
        const auto prerequisite = calls.empty() ? std::nullopt : calls[call.value];
        if (!prerequisite) return false;
        const auto placed = groups[*prerequisite].execution;
        if (placed != roots_[call.value] || CompletedReference(reference.callee) != call)
          dependencies.DeferInline(*prerequisite, group, enclosure, reference);
        dependencies.Add(*prerequisite, group);
      }
      return true;
    };
    // Resolve actual source dependencies from the outside inward. A child's
    // pure syntax consumer cannot supply a throw dispatch: only a successfully
    // checked enclosing selection or the original inline root supplies its
    // execution scope. Cycles and failed parents remain unowned. Each group
    // checks its operands in use order and retains the joint interval checks.
    // Complete an indexed argument's predicate family before advancing to
    // another consumer of the same evaluation. Use the unused tail of the
    // existing worklist for descendants and retain ordinary queue order for
    // groups that do not certify a later argument.
    auto pending = queue.size();
    while (begin < finish || pending < queue.size()) {
      const auto group_index = pending < queue.size() ? queue[pending++] : queue[begin++];
      auto& group = groups[group_index];
      const auto first = group.first, end = group.end;
      // An unplaced enclosing choice retains its original control and Phi
      // copies. A child inside an actual Phi input can still prove its own
      // operand interval at the original arm root, with its own dispatch.
      // A predicate prefix has no independent arm root to fall back to.
      if (group.parent && !groups[*group.parent].execution && PhiArmOwner(operands[first]))
        group.parent.reset();
      auto reference_boundary = group.parent ? groups[*group.parent].enclosing_reference : std::nullopt;
      if (reference_boundary && std::all_of(operands.begin() + first, operands.begin() + end, [&](const auto& item) {
            return RetainedBeforeReference(regions[item.region], *reference_boundary);
          })) {
        // Keep a value already materialized before the enclosing callee read
        // at its original phi. A later predicate may read it without owning
        // its evaluation or adding it to the argument's dependency closure.
        group.parent.reset();
        if (!own_execution(group, *reference_boundary)) continue;
        reference_boundary.reset();
      }
      group.enclosing_reference = reference_boundary;
      const auto enclosing_lookup = reference_boundary ? ReferenceLookup(*reference_boundary) : std::nullopt;
      const auto execution = group.parent ? groups[*group.parent].execution :
          std::optional{roots_[operands[first].consumer.value]};
      const auto& final = operands[end - 1];
      const auto join = regions[final.region].join;
      const bool composed = !argument_joins.empty() && argument_joins[final.input.value] == join;
      auto enclosing_argument = composed && execution &&
              !Inert(join, graph_.ops[final.consumer.value].block, true)
          ? EnclosingArgument(final.consumer, *execution) : std::nullopt;
      if (!enclosing_argument && execution && arguments)
        enclosing_argument = PendingReferenceArgument(final.consumer, *execution);
      const auto base = selected.size();
      auto last_selected = base;
      bool retained_callee = false;
      std::optional<WorkBlockId> previous;
      bool complete = execution.has_value();
      auto prefix_dispatch = group.parent ? groups[*group.parent].prefix_dispatch : std::nullopt;
      if (group.parent) group.lexical_anchor = groups[*group.parent].lexical_anchor;
      if (!group.parent && execution && arguments && !calls.empty() &&
          !EvaluationMayThrow(graph_, plan_, *execution)) {
        // A nonthrowing eager argument (such as a comparison) supplies the
        // selection's exact operand owner but has no exception dispatch. Its
        // sole enclosing Reference may supply that dispatch after the group
        // proves the original operand interval.
        const auto input = SavedArgument(*execution, true);
        if (input && arguments->NeedsMemberArgument(graph_, plan_, graph_.uses[input->value])) {
          const auto outer = std::get<OpId>(graph_.uses[input->value].owner);
          if (const auto reference = calls[outer.value]; reference && *reference != group_index) {
            dependencies.Add(*reference, group_index);
            prefix_dispatch = outer;
          } else if (!reference && plan_.RequestsEagerReference(outer)) {
            // A later eager operand may prove the enclosing Reference only
            // after this argument. Borrow its dispatch provisionally.
            pending_dispatch.emplace_back(group_index, outer);
            prefix_dispatch = outer;
          }
        }
      }
      group.prefix_dispatch = prefix_dispatch;
      if (!complete) Refuse(operands[first].consumer, CallRouteGate::kParentSelection);
      for (auto i = first; i < end && complete; ++i) {
        const auto& region = regions[operands[i].region];
        if (i != first && operands[i - 1].input == operands[i].input) { complete = false; break; }
        const auto previous_input = i == first ? std::nullopt : std::optional{operands[i - 1].input};
        const auto argument = i == first && !calls.empty() && !calls[execution->value]
            ? AssignedArgument(operands[i].consumer, *execution) : std::nullopt;
        inline_calls.used.clear();
        // Additional callee forms close a missing outer Reference. An
        // already complete statement schedule keeps its original placement.
        const auto outer_property = arguments ? arguments->PendingMemberProperty(
            graph_, plan_, graph_.uses[operands[i].input.value]) : std::nullopt;
        std::optional<OpId> local_dispatch;
        auto entry = Check(region, operands[i], previous, *execution, previous_input, argument, enclosing_argument,
                           prefix_dispatch, inline_calls, outer_property, enclosing_lookup, group.lexical_anchor,
                           local_dispatch, previous ? ArmIntervals{} : group.arm, retained_callee);
        if (!entry) { complete = false; break; }
        if (local_dispatch) group.prefix_dispatch = local_dispatch;
        // Check may have chosen a distinct throwing prefix for a literal.
        // Nested arms execute under that proved dispatch before the field write.
        const auto children_dispatch = local_dispatch ? local_dispatch : entry->prefix_dispatch;
        entry->saved = operands[i].saved;
        // Use the exact placement that proved the corridor. A copy may
        // already be inline at this same occurrence before selection fusion.
        if (entry->transport)
          entry->transport_origin = BeforeLogicalFusion(graph_, plan_, entry->transport->value);
        previous = region.join; last_selected = selected.size();
        selected.push_back(std::move(*entry)); publication_groups.push_back(group_index);
        publication_inputs.push_back(operands[i].input);
        std::size_t child_begin = 0, child_end = 1; nested[0] = operands[i].region;
        while (child_begin < child_end && complete) {
          const auto& parent = regions[nested[child_begin++]];
          for (const auto* arm : {&parent.right, &*parent.consequent}) {
            const auto* child = std::get_if<SelectionChild>(arm); if (!child) continue;
            const auto index = region_index.At(child->branch);
            Require(regions[index].parent == parent.branch);
            auto entry = Child(regions[index], *execution, Placement::kConsumer, children_dispatch, &inline_calls,
                &group.lexical_anchor);
            if (!entry) { Refuse(operands[first].consumer, CallRouteGate::kNestedArm, regions[index].branch); complete = false; break; }
            nested[child_end++] = index; selected.push_back(std::move(*entry)); publication_groups.push_back(group_index);
            publication_inputs.push_back(operands[i].input);
          }
        }
        if (!complete) break;
        complete = depend_on_inline_calls(group_index, operands[i].region);
      }
      if (complete && !Inert(*previous, graph_.ops[operands[first].consumer.value].block, true)) {
        const auto consumer = operands[first].consumer;
        const auto last = operands[end - 1].input;
        auto& entry = selected[last_selected];
        if (composed && std::holds_alternative<PhaseCallReference>(entry.owner))
          entry.composed_join = PhaseComposedJoin{*previous, last};
        else if (composed && enclosing_argument && !entry.ancestors.empty() &&
                 entry.ancestors.front().call == *execution)
          entry.composed_join = PhaseComposedJoin{*previous, *enclosing_argument};
        else complete = LaterOperands(*previous, consumer, *execution, last, group_index, *later, dependencies,
            selected[last_selected].operands);
      }
      if (!complete) {
        selected.resize(base); publication_groups.resize(base); publication_inputs.resize(base);
      }
      else {
        group.execution = execution;
        auto& first_operand = selected[base];
        const auto* direct = std::get_if<PhaseCallReference>(&first_operand.owner);
        const auto reference = direct ? std::optional{*direct} :
            first_operand.ancestors.empty() ? std::nullopt : std::optional{first_operand.ancestors.front()};
        if (reference) {
          // The outer checked Reference bounds nested argument evaluations.
          if (!group.enclosing_reference) group.enclosing_reference = reference->call;
          if (!direct) calls[reference->call.value] = group_index;
          inline_calls.used.clear();
          Ancestors(first_operand, *reference, inline_calls);
          Require(depend_on_inline_calls(group_index, region_index.At(first_operand.branch)));
          if (!calls.empty() && calls[reference->call.value]) {
            RecordCompletedOperand(reference->callee, graph_.ops[reference->call.value].first_use);
            IndexLaterReference(*reference, *execution, group_index, *later);
          }
          for (const auto& ancestor : first_operand.ancestors) {
            auto& owner = calls[ancestor.call.value];
            // An ancestor with its own selection group needs that group's
            // completed interval. Its callee proof alone cannot seal it.
            if (owner && owner != group_index) break;
            if (owner) continue;
            // The enclosed call is already inline at the exact argument.
            // Publish the ancestor's existing interval to the prefix walk
            // and its dependency closure alongside the selected inner call.
            owner = group_index;
            RecordCompletedOperand(ancestor.callee, graph_.ops[ancestor.call.value].first_use);
          }
        } else if (!group.parent) {
          const auto completed = std::span(selected).subspan(base);
          if (!calls.empty()) IndexEarlierSelection(*execution, group_index, completed, region_index);
          if (!calls.empty() || (eager_arguments && groups.size() > 1))
            group.later_argument = IndexLaterSelection(operands[first].consumer, group_index, completed,
                                                      eager_arguments, *later);
        } else if (const auto binding = groups[*group.parent].later_argument) {
          group.later_argument = binding;
          RecordLaterSelection(*binding, std::span(selected).subspan(base), *later);
        }
        for (const auto& selection : std::span(selected).subspan(base)) {
          for (const auto& input : selection.operands) {
            RecordCompletedOperand(input.producer, input.argument, selection.execution);
            auto* suffix = Suffix(input.producer);
            if (!suffix || suffix->input != input.argument) continue;
            Require(!suffix->group || suffix->group == group_index);
            suffix->group = group_index;
          }
        }
      }
      for (auto child = group.child; child; child = groups[*child].sibling) {
        if (group.later_argument) queue[--pending] = *child;
        else queue[finish++] = *child;
      }
    }
    later.reset();
    if (!eager_suffixes_.empty()) for (std::size_t i = 0; i < selected.size(); ++i) {
      auto& entry = selected[i];
      const auto owned = [&](OpId operation, OpId test) {
        const auto* suffix = Suffix(operation);
        if (!suffix || !suffix->group || !PredicateOwns(test, suffix->consumer)) return false;
        // The later-operand interval already owns this operation inside the
        // test. If that interval loses its proof, the test cannot publish
        // with the prefix missing. Replay applies the same assignment.
        dependencies.Add(*suffix->group, publication_groups[i]);
        return true;
      };
      std::erase_if(entry.prefix, [&](OpId prefix) { return owned(prefix, entry.branch); });
      std::erase_if(entry.condition_prefixes, [&](const ConditionPrefix& prefix) {
        return owned(prefix.operation, prefix.branch);
      });
    }
    // A predicate prefix is part of the enclosing expression, not an optional
    // earlier statement. Publish only complete dependency families; otherwise
    // retain the original snapshots and let the existing fallback try its domain.
    std::vector<std::uint8_t> closed; closed.resize(groups.size());
    for (std::size_t i = 0; i < groups.size(); ++i) { closed[i] = groups[i].execution.has_value(); }
    // All candidate dependency groups are now known. A child selection used
    // by a parent's predicate belongs to that source enclosure, even though
    // its phi has a different identity. Never infer this from block layout.
    std::vector<SelectionScopeParent> parents;
    std::vector<std::uint8_t> failures;
    parents.resize(regions.size());
    {
      // Only parent selection needs this operation-to-owner index. The
      // independent scope check consumes the resulting typed parent links.
      std::vector<SelectionScopeClaim> owners;
      owners.resize(graph_.ops.size());
      failures.resize(graph_.ops.size());
      for (std::size_t i = 0; i < regions.size(); ++i) { parents[i].branch = regions[i].parent; }
      for (const auto& entry : selected) {
        owners[entry.branch.value].Assign(entry.branch);
        for (const auto& condition : regions[region_index.At(entry.branch)].conditions) {
          owners[condition.branch.value].Assign(entry.branch);
        }
      }
      if (!calls.empty()) for (std::size_t i = 0; i < selected.size(); ++i) {
        const auto& entry = selected[i];
        for (const auto prefix : entry.prefix) {
          const auto child = calls[prefix.value];
          if (!child || *child == publication_groups[i] || groups[*child].execution != prefix) continue;
          // The prefix walk already consumed the complete call interval. Its
          // selected arguments execute under this exact predicate prefix.
          owners[prefix.value].Include(entry.branch);
        }
      }
      for (std::size_t i = 0; i < selected.size(); ++i) {
        const auto& entry = selected[i]; const auto group = publication_groups[i];
        auto& parent = parents[region_index.At(entry.branch)];
        if (parent.branch) continue;
        if (groups[group].parent) {
          const auto root = OperandOwner(operands[groups[group].first]);
          if (const auto owner = owners[root.value].Owner()) parent.branch = *owner;
          else closed[group] = 0;
        } else if (!calls.empty() && calls[entry.Consumer().value] == group) {
          if (const auto owner = owners[entry.Consumer().value].Owner()) parent = {*owner, true};
        }
      }
    }
    const SelectionScopeTree scope(std::cref(region_index), parents);
    (void)ClosedScope(selected, scope, failures, publication_inputs);
    for (std::size_t i = 0; i < selected.size(); ++i) {
      if (!failures[selected[i].branch.value]) continue;
      const auto group = publication_groups[i]; closed[group] = 0;
      Refuse(operands[groups[group].first].consumer, CallRouteGate::kScope, selected[i].branch);
    }
    // Require the actual Reference owner, including its scope and prefix
    // dependencies. A missing or self-dependent proof cannot supply dispatch.
    for (const auto& [group, outer] : pending_dispatch) {
      const auto owner = calls[outer.value];
      if (!owner || *owner == group) closed[group] = 0;
      else dependencies.Add(*owner, group);
    }
    CloseDependencies(scope, branches, calls, groups, operands, selected, publication_groups,
        closed, queue, mode, dependencies);
    std::size_t kept = 0;
    for (std::size_t i = 0; i < selected.size(); ++i) {
      if (!closed[publication_groups[i]]) continue;
      if (kept != i) selected[kept] = std::move(selected[i]);
      ++kept;
    }
    selected.resize(kept);
    PublishArgumentOccurrences(selected);
    if (independent_arm) {
      const auto staged = [&](const PhaseSelectionOperand& entry) {
        const auto* reference = entry.StagedCall();
        if (!reference || reference->call != independent_arm->call) return false;
        // Use the already checked region of the published selection. The
        // alias fallback only needs a new route for a distinct arm save.
        const auto& region = regions[region_index.At(entry.branch)];
        return std::any_of(region.arm_effects.begin(), region.arm_effects.end(), [&](const auto effect) {
          return IndependentArmStage(effect, reference->callee);
        });
      };
      independent_arm->proved = std::any_of(selected.begin(), selected.end(), staged);
    }
    std::sort(selected.begin(), selected.end(), [&](const auto& a, const auto& b) {
      return a.branch < b.branch;
    });
    return selected;
  }
  void CloseIndexedFields(std::span<const SelectionRegion> regions,
      std::span<const OperandSelection> operands, std::span<const Group> groups,
      std::span<std::uint8_t> closed, auto add) {
    if (!plan_.literals || groups.empty() || plan_.phase_prefix_domain != PhasePrefixDomain::kSelection) return;
    const auto group_for = [&](const ArrayInitializationStep& step) -> std::optional<std::size_t> {
      const auto group = std::lower_bound(groups.begin(), groups.end(), step.operation, [&](const auto& entry, OpId op) {
        return operands[entry.first].consumer < op;
      });
      if (group == groups.end() || operands[group->first].consumer != step.operation) return {};
      for (std::size_t i = group->first; i < group->end; ++i) {
        if (operands[i].input == *step.value) return static_cast<std::size_t>(group - groups.begin());
      }
      return {};
    };
    const auto& literal = *plan_.literals;
    for (const auto& object : literal.objects) {
      if (object.form != LiteralForm::kStatements || !object.indexed_first) continue;
      const auto steps = std::span(literal.indexed_commits).subspan(*object.indexed_first, object.count);
      // The reported allocation is the first failed commit. Other pending
      // arrays (including nested operands) can depend on the same selection
      // pass. Retain their early phis together, without disturbing arrays
      // that already own a complete logical construction.
      if (plan_.retain_indexed_selections &&
          (plan_.retain_indexed_selections == object.allocation || plan_.logical_objects.empty() ||
           !plan_.logical_objects[object.allocation.value])) {
        for (const auto& step : steps.first(steps.size() - 1)) {
          if (const auto group = group_for(step)) closed[*group] = 0;
        }
        continue;
      }
      if (!plan_.logical_objects.empty() && plan_.logical_objects[object.allocation.value]) continue;
      const auto& allocation = graph_.ops[object.allocation.value];
      const auto available = [&](ValueId value) {
        return ValueAvailableAt(graph_, Availability(), value, allocation.block, allocation.order);
      };
      const auto retained_phi = [&](ValueId value) {
        return std::holds_alternative<PhiDefinition>(graph_.values[value.value].origin) && available(value);
      };
      const auto retained_arm = [&](const SelectionOperand& arm) {
        const auto* snapshot = std::get_if<SelectionSnapshot>(&arm);
        return snapshot && retained_phi(snapshot->value);
      };
      std::optional<std::size_t> pivot;
      for (const auto& step : steps) {
        const auto group = group_for(step);
        if (!group) continue;
        for (std::size_t i = groups[*group].first; i < groups[*group].end; ++i) {
          if (operands[i].input != *step.value) continue;
          const auto& region = regions[operands[i].region];
          if (!available(region.merged) && ((region.logical && retained_phi(region.logical->value)) ||
              retained_arm(region.right) || (region.consequent && retained_arm(*region.consequent)))) {
            pivot = group;
            break;
          }
        }
        if (pivot) break;
      }
      if (!pivot) continue;
      // A new field selection over a pre-allocation phi straddles the
      // allocation. If that selection loses its inline owner, preserve all
      // fields for the existing retained-commit proof. An already available
      // field value has no such dependency. Each field adds at most two links.
      for (const auto& step : steps) {
        if (const auto group = group_for(step)) {
          add(*pivot, *group);
          add(*group, *pivot);
        }
      }
    }
  }
  void CloseDependencies(const SelectionScopeTree& scope,
      std::span<const std::optional<std::size_t>> branches,
      std::span<const std::optional<std::size_t>> calls, std::span<const Group> groups,
      std::span<const OperandSelection> operands, std::span<const PhaseSelectionOperand> selected,
      std::span<const std::size_t> publication_groups, std::span<std::uint8_t> closed,
      std::span<std::size_t> queue, Mode mode, GroupDependencies& dependencies) {
    const auto regions = scope.Index().Regions();
    // Scope failures occur after local interval checking. Each failed group
    // invalidates its dependents once. An inner prefix call can still survive
    // on its own when the enclosing selection fails.
    const auto add = [&](std::size_t prerequisite, std::size_t dependent) {
      dependencies.Add(prerequisite, dependent);
    };
    for (std::size_t i = 0; i < groups.size(); ++i) {
      if (const auto parent = groups[i].parent) { add(i, *parent); add(*parent, i); }
    }
    for (const auto& region : regions) {
      if (!region.prefix_parent) continue;
      const auto parent = branches[region.prefix_parent->value], child = branches[region.branch.value];
      if (!parent) continue;
      if (child) add(*child, *parent);
      else closed[*parent] = 0;
    }
    if (!calls.empty() && (!completed_operands_.empty() || !earlier_groups_.empty())) for (std::size_t i = 0; i < selected.size(); ++i) {
      for (const auto prefix : selected[i].prefix) {
        if (const auto call = calls[prefix.value]; call && groups[*call].execution)
          add(*call, publication_groups[i]);
      }
      for (const auto& operand : selected[i].operands) {
        if (const auto call = calls[operand.producer.value]; call && groups[*call].execution)
          add(*call, publication_groups[i]);
        if (!earlier_groups_.empty()) {
          for (auto entry = earlier_groups_[operand.producer.value]; entry; entry = earlier_next_[*entry])
            add(*entry, publication_groups[i]);
        }
      }
    }
    if (mode != Mode::kReplay) CloseIndexedFields(regions, operands, groups, closed, add);
    // A predicate may need an inline Reference before the enclosing selection
    // has established that Reference's execution root. Check both plans as
    // one dependency family, using the original inline occurrence.
    for (const auto& use : dependencies.inline_executions) {
      const auto call = use.reference.call;
      const auto& prerequisite = groups[use.prerequisite];
      // Prefix reached the original inline call before the predicate. Its
      // published execution root can be the whole expression, including when
      // intermediate selections consume the result before the outer predicate.
      bool enclosed = prerequisite.parent == use.dependent;
      const bool same_execution = prerequisite.execution && prerequisite.execution == groups[use.dependent].execution;
      if (!enclosed && same_execution && prerequisite.parent) {
        const auto& inner = scope.intervals[operands[prerequisite.first].region];
        const auto& outer = scope.intervals[use.enclosure];
        enclosed = outer.begin < inner.begin && inner.end <= outer.end && inner.call_prefix == outer.call_prefix;
      }
      const bool same_enclosure = enclosed && same_execution;
      if ((!same_enclosure && prerequisite.execution != roots_[call.value]) ||
          calls[call.value] != use.prerequisite ||
          CompletedReference(use.reference.callee) != call)
        closed[use.dependent] = 0;
    }
    std::size_t read = 0, write = 0;
    for (std::size_t i = 0; i < closed.size(); ++i) {
      if (!closed[i]) queue[write++] = i;
    }
    while (read < write) {
      for (auto next = dependencies.heads[queue[read++]]; next; next = dependencies.edges[*next].next) {
        const auto owner = dependencies.edges[*next].group;
        if (closed[owner]) { closed[owner] = 0; queue[write++] = owner; }
      }
    }
  }
  std::vector<PhaseSelectionOperand> Bindings(std::span<const SelectionRegion> regions) {
    std::vector<PhaseSelectionOperand> selected;
    selected.reserve(regions.size());
    const SelectionScopeIndex region_index(graph_.ops.size(), regions);
    std::optional<SelectionScopeTree> scope;
    std::vector<std::size_t> nested;
    nested.resize(regions.size());
    // Unfused families retain their original control position and phi slot.
    // A later observation need not be eager or unique: it reads that slot.
    // Root predicate snapshots remain before the original branch; only child
    // prefixes are carried inside their original selected arms. Actual source
    // control binding and ExpressionScopes independently prove the same catch.
    auto owned = IndexCommittedBranches();
    for (std::size_t i = 0; i < regions.size(); ++i) {
      const auto& root = regions[i];
      if (root.parent || !root.complete_phi || root.copy_arms) continue;
      const PhaseSelectionOperand* fused = nullptr;
      if (owned[root.branch.value]) {
        if (!std::holds_alternative<SelectionChild>(root.right) &&
            !std::holds_alternative<SelectionChild>(*root.consequent)) continue;
        fused = FindPhaseSelectionOperand(graph_, plan_, root.branch);
        if (!fused || !fused->input || fused->value != root.merged) continue;
      }
      const auto execution = fused ? fused->execution : root.branch;
      const auto base = selected.size();
      if (!fused) {
        if (!ArmScope(root, execution, Placement::kOriginal)) continue;
        PhaseSelectionOperand binding{PhaseSelectionBinding{}, root.branch, root.merged, {}, {}, execution};
        if (!ConditionPrefixes(root, binding, Placement::kOriginal)) continue;
        selected.push_back(std::move(binding));
      }
      std::size_t child_begin = 0, child_end = 1; nested[0] = i; bool complete = true;
      while (child_begin < child_end && complete) {
        const auto& parent = regions[nested[child_begin++]];
        for (const auto* arm : {&parent.right, &*parent.consequent}) {
          const auto* child = std::get_if<SelectionChild>(arm); if (!child) continue;
          const auto index = region_index.At(child->branch);
          // The same branch may also head an independent selection.
          // A competing owner invalidates this binding proposal alone.
          if (regions[index].parent != parent.branch) { complete = false; break; }
          nested[child_end++] = index;
          if (fused && owned[child->branch.value]) {
            if (plan_.phase_children[child->branch.value] != parent.branch) { complete = false; break; }
            continue;
          }
          auto entry = Child(regions[index], execution, fused ? Placement::kConsumer : Placement::kOriginal);
          // Control can expose a scalar test as a nested arm of the same Phi.
          // Reuse the sealed execution owner only when the arm needs no new
          // prefix placement. Original edge coverage is checked by control
          // binding and again by the expression/flow verifier.
          if (!entry || (fused && (!entry->prefix.empty() || !entry->condition_prefixes.empty()))) {
            complete = false; break;
          }
          selected.push_back(std::move(*entry));
        }
      }
      if (complete && !fused) {
        if (!scope) scope.emplace(std::cref(region_index));
        complete = ClosedScope(std::span(selected).subspan(base), *scope);
      }
      if (!complete) selected.resize(base);
      else for (auto at = base; at < selected.size(); ++at) {
        Require(!owned[selected[at].branch.value]); owned[selected[at].branch.value] = 1;
      }
    }
    return selected;
  }
  std::vector<std::uint8_t> IndexCommittedBranches() {
    std::vector<std::uint8_t> committed;
    committed.resize(graph_.ops.size());
    for (const auto& entry : plan_.phase_selections) {
      Require(entry.branch.value < committed.size() && !committed[entry.branch.value]);
      committed[entry.branch.value] = 1;
    }
    return committed;
  }
  std::optional<UseId> ExecutionInput(const PhaseSelectionOperand& row) const {
    const auto consumer = row.Consumer();
    if (consumer == row.execution) return row.input;
    if (roots_[consumer.value] != row.execution) return {};
    return root_inputs_[consumer.value];
  }
  std::optional<UseId> EnclosingArgument(OpId operand, OpId execution) const {
    const auto input = argument_inputs_[operand.value];
    if (!input || operand == execution) return {};
    const auto& use = graph_.uses[input->value];
    if (use.role != OperandRole::kArgument || use.owner != decltype(use.owner){execution} ||
        !std::holds_alternative<ValueInvoke>(graph_.ops[execution.value].operation)) return {};
    return input;
  }
  bool PendingPlainLookup(OpId call) const {
    const auto& op = graph_.ops[call.value];
    const auto* invoke = std::get_if<ValueInvoke>(&op.operation);
    if (!invoke || invoke->receiver != InvokeReceiver::kUndefined) return false;
    const auto operand = ResolveEvaluationOperand(plan_, graph_.uses[op.first_use.value].operand);
    const auto* value = std::get_if<ValueId>(&operand);
    const auto* result = value ? std::get_if<OpResult>(&graph_.values[value->value].origin) : nullptr;
    return result && result->commit && BindingRead(graph_.ops[result->op.value].operation) &&
        BeforeLogicalFusion(graph_, plan_, result->op.value).kind == EvaluationKind::kRoot;
  }
  std::optional<UseId> PendingReferenceArgument(OpId operand, OpId execution) {
    if (plan_.phase_prefix_domain != PhasePrefixDomain::kSelection || operand == execution) return {};
    const auto input = argument_inputs_[operand.value];
    if (!input) return {};
    const auto& use = graph_.uses[input->value];
    const auto* call = std::get_if<OpId>(&use.owner);
    if (use.role != OperandRole::kArgument || !call || roots_[call->value] != execution) return {};
    // A plain call supplying a phi input owns its branch-local lookup.
    // CallPrefix must prove it before evaluating the selected argument.
    const bool arm_call = *call == execution && PendingPlainLookup(*call) &&
        BeforeLogicalFusion(graph_, plan_, execution.value).kind == EvaluationKind::kPhiInput;
    if (!arm_call && !ReferenceArguments::PendingProperty(graph_, plan_, *call)) {
      // A plain nested invocation can separate the selected operand from
      // the pending member call. Keep its nearest argument occurrence so
      // CallPrefix proves the inner lookup and Ancestors checks the outer
      // Reference. Only the requested root's argument can supply this proof.
      const auto outer = root_inputs_[operand.value];
      if (!plan_.RequestsEagerReference(execution) || *call == execution || !outer ||
          graph_.uses[outer->value].role != OperandRole::kArgument ||
          graph_.uses[outer->value].owner != decltype(use.owner){execution} ||
          !ReferenceArguments::PendingProperty(graph_, plan_, execution)) return {};
    }
    // An eager operand can feed the final Reference directly. Its selection
    // proof covers the original join up to that operand. From the operand
    // onward, the existing inline owner must cover every original effect
    // and catch, including the remaining arguments, up to the invocation.
    if (*call == execution &&
        ((!arm_call && !plan_.RequestsEagerReference(*call)) ||
         !ReferenceInterval(graph_.ops[operand.value].block, graph_.ops[call->value].block,
                            *call, *call, true))) return {};
    // The inner invocation's interval ends before suspension. Leave selection
    // placement at a suspension root to the existing route that checks its
    // statement anchors and resume boundary.
    const auto shape = DescribeEvaluation(graph_.ops[execution.value].operation);
    if (shape && shape->source == SourceEvaluation::kSuspending) return {};
    return input;
  }
  std::optional<UseId> AssignedArgument(OpId store, OpId execution) {
    if (store.value >= plan_.assignment_consumers.size() || !plan_.assignment_consumers[store.value]) return {};
    const auto input = *plan_.assignment_consumers[store.value];
    const auto placement = BeforeLogicalFusion(graph_, plan_, store.value);
    if (placement.kind != EvaluationKind::kInline || placement.consumer != input) return {};
    const auto& use = graph_.uses[input.value];
    if (use.role != OperandRole::kArgument || use.owner != decltype(use.owner){execution} ||
        !std::holds_alternative<ValueInvoke>(graph_.ops[execution.value].operation)) return {};
    // The assignment is an operand of this call whether or not another
    // selection consumes the call's result. CallPrefix independently proves
    // the enclosing Reference interval, including order and dispatch.
    return input;
  }
  struct CallPrefixProof {
    PhaseCallReference reference;
    std::size_t count;
    bool separate_stages;
    bool literal_callee;
  };
  // Only an earlier saved operand needs another interval. An independent
  // member Reference has its own lookup and must keep that placement.
  bool HasSavedSibling(OpId owner, UseId limit) {
    const auto& op = graph_.ops[owner.value];
    for (auto u = op.first_use.value; u < limit.value; ++u) {
      const auto producer = EvaluationProducer(graph_, plan_, UseId{u});
      if (producer && SavedEagerInput(*producer, true) == UseId{u}) return true;
    }
    return false;
  }
  std::optional<CallPrefixProof> CallPrefix(const SelectionRegion& region, OpId consumer, UseId input,
      std::optional<WorkBlockId> previous, std::optional<UseId> previous_input, OpId execution,
      bool allow_separate_stages, InlineReferences& inline_calls,
      const PrefixOperand* staged_operand = nullptr, const SelectionRegion* arm_start = nullptr) {
    const auto& invoke = graph_.ops[consumer.value];
    const auto& operation = std::get<ValueInvoke>(invoke.operation);
    // `g(a || b)`: a plain call's callee is a read evaluated before its
    // arguments, exactly like a member Reference without a receiver.
    const bool plain = operation.receiver != InvokeReceiver::kExplicit;
    const auto callee_value = ResolveEvaluationOperand(plan_, graph_.uses[invoke.first_use.value].operand);
    const auto* value = std::get_if<ValueId>(&callee_value);
    const auto* result = value ? std::get_if<OpResult>(&graph_.values[value->value].origin) : nullptr;
    if (!result || !result->commit) {
      Refuse(consumer, CallRouteGate::kCalleeShape); return {};
    }
    const auto callee = result->op; const auto& property = graph_.ops[callee.value];
    const auto placement = BeforeLogicalFusion(graph_, plan_, callee.value);
    // Reuse the literal's exact callee occurrence without making a second
    // placement. The selection and literal interval still check catch and order.
    const bool literal_callee = placement.kind == EvaluationKind::kNestedLiteral &&
        (plain ? NestedLiteralUse(plan_, callee) == invoke.first_use :
                 MemberReferenceInline(graph_, plan_, consumer, callee));
    // A proven module guard belongs to the binding read. The corridor
    // counts only its source observations and still checks both throw events.
    const bool module = plain && std::holds_alternative<ValueModuleRead>(property.operation);
    const bool sole = module ? corridors_.SoleUse(*value, invoke.first_use) :
        UniqueUse(*value) == invoke.first_use;
    if (!sole) {
      Refuse(consumer, CallRouteGate::kCalleeShape); return {};
    }
    if (plain ? !BindingRead(property.operation) : !MemberRead(property.operation)) {
      Refuse(consumer, CallRouteGate::kCalleeShape); return {};
    }
    if (placement.kind != EvaluationKind::kRoot && !literal_callee) {
      Refuse(consumer, CallRouteGate::kCalleeNotRoot, callee); return {};
    }
    const bool local_stage = corridors_.NeedsLocalStage(callee) || corridors_.NeedsLocalStage(consumer);
    // An initialized binding read still precedes every argument, but has
    // no exceptional exit to compare with the invocation's dispatch.
    const bool split_catch = EvaluationMayThrow(graph_, plan_, callee) && !corridors_.SameCatch(callee, consumer);
    bool separate_stages = false;
    if (local_stage || split_catch) {
      // A retained Reference may itself be an inline operand. Its invocation
      // stage can stay inside it when the enclosing root has that same catch
      // snapshot. The argument stage still belongs to the Reference's read.
      // A separated schedule publishes new Before owners. The native
      // literal route supplies a single already owned Reference.
      // Uniform staging checks the inner and enclosing saves even when the
      // normal arm copies need no discarded effects to be retained.
      separate_stages = !literal_callee && allow_separate_stages &&
          (execution == consumer ||
           ((plan_.retained_copy_arms || plan_.exception_stage_domain == ExceptionStageDomain::kUniform) &&
            roots_[consumer.value] == execution && corridors_.SameCatch(consumer, execution))) &&
          RetainedReferenceInterval(region, consumer, input, callee, *result->commit, staged_operand);
      if (!separate_stages) {
        Refuse(consumer, local_stage ? CallRouteGate::kLocalStage : CallRouteGate::kSplitCatch, callee);
        return {};
      }
    }
    // An eager subexpression still needs its complete suffix proof when
    // the same original catch state covers both the read and the call.
    if (staged_operand && !staged_operand->proved_suffix && !separate_stages &&
        (literal_callee || !RetainedReferenceInterval(region, consumer, input, callee, *result->commit, staged_operand)))
      return {};
    // Reference evaluation precedes all operands. Existing prefix ownership
    // keeps those snapshots in their original order and catch dispatch.
    operands_.clear();
    std::size_t prefix_count = 0;
    // The Reference starts after earlier inputs of its enclosing eager
    // expression. Verify that interval before resuming at the read commit.
    const auto outer = root_inputs_[consumer.value];
    if (arm_start && arm_start->arm_entry && outer && HasSavedSibling(roots_[consumer.value], *outer)) {
      std::size_t earlier_count = 0;
      if (!Prefix(*arm_start->arm_entry, property.block, consumer, region.branch,
          earlier_count, true, invoke.first_use, {}, callee, 0, nullptr, &inline_calls,
          roots_[consumer.value], callee)) return {};
    }
    if (!Prefix(previous.value_or(*result->commit), region.header, consumer, region.branch,
        prefix_count, previous.has_value(), input, previous_input,
        separate_stages ? std::optional{callee} : std::nullopt, {}, staged_operand, &inline_calls)) return {};
    return CallPrefixProof{{callee, consumer}, prefix_count, separate_stages, literal_callee};
  }
  bool RetainedPlainCallee(OpId consumer, WorkBlockId selection,
      std::optional<OpId> outer_property) {
    const auto& op = graph_.ops[consumer.value];
    const auto& invoke = std::get<ValueInvoke>(op.operation);
    if (invoke.receiver != InvokeReceiver::kUndefined || invoke.form != CallArgumentForm::kRegisters) return false;
    const auto operand = ResolveEvaluationOperand(plan_, graph_.uses[op.first_use.value].operand);
    const auto* value = std::get_if<ValueId>(&operand);
    if (!value || !HasRetainedEvaluationValue(graph_, plan_, *value)) return false;
    const auto& dom = Availability();
    // The plain callee reads an already retained value. Any operation that
    // produced it keeps its own evaluation site. When this call is inside a
    // pending outer Reference, its operation result must also be available
    // at that Reference's lookup before using this local operand proof.
    if (outer_property && std::holds_alternative<OpResult>(graph_.values[value->value].origin)) {
      const auto& outer = graph_.ops[outer_property->value];
      if (!ValueAvailableAt(graph_, dom, *value, outer.block, outer.order)) return false;
    }
    return ValueAvailableAt(graph_, dom, *value, selection, 0);
  }
  std::optional<PhaseSelectionOperand> Check(const SelectionRegion& region, const OperandSelection& selected_operand,
      std::optional<WorkBlockId> previous, OpId execution, std::optional<UseId> previous_input,
      std::optional<UseId> assignment, std::optional<UseId> enclosing_argument,
      std::optional<OpId> prefix_dispatch, InlineReferences& inline_calls,
      std::optional<OpId> outer_property, std::optional<OpId> enclosing_lookup,
      std::optional<OpId>& lexical_anchor, std::optional<OpId>& local_dispatch,
      ArmIntervals arm, bool& retained_callee) {
    const auto consumer = selected_operand.consumer;
    const auto input = selected_operand.input;
    const auto transport = selected_operand.transport;
    const bool invoke = std::holds_alternative<ValueInvoke>(graph_.ops[consumer.value].operation);
    const auto consumer_kind = BeforeLogicalFusion(graph_, plan_, consumer.value).kind;
    // A phi-input consumer is its own execution root: it owns the sole
    // executable incoming-copy RHS, whose original availability, effects and
    // exceptional staging were proved at its original edge.
    if (consumer_kind != EvaluationKind::kRoot && consumer_kind != EvaluationKind::kInline &&
        consumer_kind != EvaluationKind::kPhiInput &&
        !((consumer_kind == EvaluationKind::kInitializer || consumer_kind == EvaluationKind::kNestedLiteral) &&
          SelectedArrayInput(plan_, input) == region.merged)) return {};
    std::variant<OpId, PhaseCallReference, PhaseSelectionArm, PhaseSelectionBinding> owner = consumer;
    std::optional<CallPrefixProof> reference;
    if (invoke) {
      const bool retained = RetainedPlainCallee(consumer, region.header, outer_property);
      // A later argument only proves the interval since the preceding join.
      // It cannot move a callee retained by the first argument across that
      // earlier interval. Recheck availability at every subsequent use.
      if (retained_callee && !retained) return {};
      if (!retained_callee && (!outer_property || !retained)) {
        reference = CallPrefix(region, consumer, input, previous, previous_input, execution, true, inline_calls, nullptr, arm.start);
        if (!reference && !retained) return {};
        // An existing literal enclosing the exact callee keeps its placement.
        if (reference && !reference->literal_callee) owner = reference->reference;
      }
      retained_callee = !reference;
    } else if (assignment && !region.copy_arms) {
      reference = CallPrefix(region, execution, *assignment, previous, previous_input, execution, false, inline_calls);
    } else {
      if (enclosing_argument) {
        const auto call = std::get<OpId>(graph_.uses[enclosing_argument->value].owner);
        const PrefixOperand operand{consumer, input, true};
        if (call == execution) {
          // The checked composition owns the direct call's suffix.
          reference = CallPrefix(region, call, *enclosing_argument, previous, previous_input,
                                 execution, false, inline_calls, &operand);
          if (!reference || reference->literal_callee) return {};
        } else {
          const auto& operation = graph_.ops[consumer.value];
          const auto* result = operation.result ? std::get_if<OpResult>(&graph_.values[operation.result->value].origin)
                                                : nullptr;
          // LaterOperands still checks the join up to the consumer. The
          // existing interval checks the remaining inner argument effects.
          if (result && result->commit &&
              (!EvaluationMayThrow(graph_, plan_, consumer) || corridors_.SameCatch(consumer, call)) &&
              ReferenceInterval(*result->commit, graph_.ops[call.value].block, execution, call, true))
            reference = CallPrefix(region, call, *enclosing_argument, previous, previous_input,
                                   execution, false, inline_calls, &operand);
          if (reference && reference->literal_callee) reference.reset();
          // A failed optional Reference must leave the original operand
          // and its independent enclosing composition available to prove.
          if (!reference) inline_calls.used.clear();
        }
      }
      if (!reference && region.copy_arms && plan_.exception_stage_domain == ExceptionStageDomain::kUniform) {
        if (const auto enclosing = EnclosingArgument(consumer, execution)) {
          const PrefixOperand operand{consumer, input};
          reference = CallPrefix(region, execution, *enclosing, previous, previous_input, execution, true, inline_calls,
                                 &operand);
        }
      }
    }
    // A private array owns the selected storage operand. Its completed span
    // must prove that each original throw shares the save at allocation.
    if (!reference && corridors_.NeedsLocalStage(consumer) &&
        SelectedArrayInput(plan_, input) != region.merged) return {};
    auto dispatch = prefix_dispatch.value_or(execution);
    if (reference) {
      // A nonthrowing eager root has no exception exit. The checked nested
      // Reference supplies its invocation's dispatch, including propagation
      // out of the function. ArmScope still checks each original throw.
      if (reference->separate_stages) dispatch = reference->reference.callee;
      else if (!prefix_dispatch && !EvaluationMayThrow(graph_, plan_, execution) &&
               EvaluationMayThrow(graph_, plan_, reference->reference.call))
        dispatch = reference->reference.call;
    }
    std::size_t prefix_count = 0;
    bool stages_literal_operand = false;
    if (!reference) {
      inline_calls.used.clear();
      operands_.clear();
      // Check the eager reads up to the first predicate on this path.
      // Publish only the current predicate's own prefix with its operand.
      const auto& first = arm.start ? *arm.start : region;
      const auto begin = arm.start ? arm.start->arm_entry : previous;
      if (!prefix_dispatch && plan_.exception_stage_domain == ExceptionStageDomain::kUniform &&
          IsStagedLiteral(plan_.literals ? &*plan_.literals : nullptr, execution)) {
        // The field tail executes after its value. A predicate can read
        // the original Before state before an arm executes parallel copies.
        // Let its exact throwing prefix own that save. PredicatePrefix and
        // ArmScope still prove every event against that original dispatch.
        const auto range = predicates_.ranges[first.branch.value];
        for (const auto root : std::span(predicates_.operations).subspan(range.first, range.count)) {
          if (!EvaluationMayThrow(graph_, plan_, root)) continue;
          if (corridors_.SameDispatch(root, execution) && !corridors_.SameCatch(root, execution)) {
            prefix_dispatch = root;
            dispatch = root;
            const auto& eager = graph_.ops[consumer.value];
            const auto shape = DescribeEvaluation(eager.operation);
            stages_literal_operand = region.copy_arms && consumer != execution && eager.result && shape && shape->expression &&
                shape->inputs == InputEvaluation::kEager && shape->source == SourceEvaluation::kDirect &&
                corridors_.HasCatchCopies(consumer) && corridors_.SameCatch(consumer, execution) &&
                Inert(region.join, eager.block, true);
          }
          break;
        }
      }
      // A private array starts at its allocation, just as an argument
      // interval starts at its member lookup. Producers already saved
      // before that boundary keep their original exception state.
      auto boundary = enclosing_lookup;
      if (!boundary && SelectedArrayInput(plan_, input) == region.merged && IsArrayInitialization(plan_, consumer))
        boundary = ArrayInitializations(plan_)->owners[consumer.value];
      // A selected base executes before its own lookup. Preserve any outer
      // lookup boundary when the call is itself an argument.
      const bool selected_base = !boundary && arm.start && HasArraySelections(plan_) &&
          graph_.uses[input.value].role == OperandRole::kBase &&
          MemberProperty(graph_, plan_, execution) == consumer;
      auto count = PredicatePrefix(first, execution, Placement::kConsumer, dispatch, &inline_calls,
                                   boundary, lexical_anchor, selected_base);
      if (!count) return {};
      // Several proved short-circuit tests can enter the same arm. Permit
      // their shared landing, while still checking each later corridor block,
      // edge copy and original operation on the path to the predicate.
      const auto interval = [&](WorkBlockId start, const SelectionRegion& part) {
        std::size_t matched = 0;
        return Inert(start, part.header, true) ||
            SiblingPrefix(start, part.header, std::span(prefix_).first(*count)) ||
            Prefix(start, part.header, consumer, part.branch, matched, true, input,
                   previous_input, dispatch, *count, nullptr, &inline_calls,
                   arm.start ? std::optional{roots_[consumer.value]} : std::nullopt);
      };
      if (begin && !interval(*begin, first)) return {};
      if (&first != &region) {
        count = PredicatePrefix(region, execution, Placement::kConsumer, dispatch, &inline_calls,
                                boundary, lexical_anchor);
        if (!count) return {};
      }
      if (arm.previous_join) {
        // Only saved siblings of this consumer need the additional interval.
        // Completed independent operands already have their own proof.
        for (auto u = graph_.ops[consumer.value].first_use.value; u < input.value; ++u) {
          const auto producer = EvaluationProducer(graph_, plan_, UseId{u});
          if (!producer || EarlierOperand(*producer, consumer, input, true, dispatch, true) != UseId{u}) continue;
          if (!interval(*arm.previous_join, region)) return {};
          break;
        }
      }
      prefix_count = *count;
    } else prefix_count = reference->count;
    const bool staged_arm = plan_.retained_copy_arms && reference && reference->separate_stages;
    if (!ArmScope(region, dispatch, Placement::kConsumer, staged_arm, &lexical_anchor)) {
      Refuse(consumer, CallRouteGate::kScope, region.branch); return {};
    }
    PhaseSelectionOperand selected{owner, region.branch, region.merged, input, transport, execution};
    selected.prefix_dispatch = prefix_dispatch;
    selected.copy_arms = region.copy_arms;
    selected.separate_stages = reference && reference->separate_stages;
    selected.stages_literal_operand = stages_literal_operand;
    if (region.copy_arms && !TrailingDefinitions(region.join, consumer, selected)) return {};
    selected.prefix.resize(prefix_count);
    std::copy_n(prefix_.begin(), prefix_count, selected.prefix.begin());
    if (!operands_.empty()) {
      selected.operands.resize(operands_.size());
      std::copy(operands_.begin(), operands_.end(), selected.operands.begin());
    }
    if (reference && !invoke && !reference->literal_callee) {
      // Publish the enclosing Reference while retaining the selected
      // value's actual operand owner.
      selected.ancestors.resize(1);
      selected.ancestors.front() = reference->reference;
    }
    if (!ConditionPrefixes(region, selected, Placement::kConsumer, dispatch, &inline_calls, lexical_anchor,
        enclosing_lookup)) return {};
    // A dependent selection executes in this argument before its enclosing
    // call. Pass down the Reference's checked dispatch, including when the
    // final eager root cannot throw. Each child still proves its own sites.
    if (reference && !reference->literal_callee && (reference->separate_stages || dispatch != execution))
      local_dispatch = dispatch;
    return selected;
  }
  bool TrailingDefinitions(WorkBlockId at, OpId call, PhaseSelectionOperand& selected) {
    // An inlined decision now executes *inside* the callable's arguments.
    // Retained definitions after its join must follow that decision. The
    // tail wrapper owns their original order before the call's Before saves.
    const auto end = graph_.ops[call.value].block;
    if (!Inert(at, end, true)) return false;
    std::size_t count = 0;
    while (true) {
      const auto& block = graph_.blocks[at.value];
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        const OpId id{block.first_op.value + i};
        if (id == call) break;
        // The selected occurrence already owns its transparent transport.
        if (selected.transport == id) continue;
        const auto& op = graph_.ops[id.value];
        if (op.life != ValueLife::kLive ||
            BeforeLogicalFusion(graph_, plan_, id.value).kind != EvaluationKind::kRoot) continue;
        // The Reference's ancestor link is published after this walk.
        if ((!selected.separate_stages && !selected.stages_literal_operand) ||
            !corridors_.HasCatchCopies(call) || !op.result || !Pure(op))
          return false;
        const auto shape = DescribeEvaluation(op.operation);
        if (!shape || shape->source != SourceEvaluation::kPure) return false;
        if (trailing_.empty()) trailing_.resize(graph_.ops.size());
        Require(count < trailing_.size());
        trailing_[count++] = id;
      }
      if (at == end) break;
      std::optional<WorkBlockId> next;
      for (std::uint32_t i = 0; i < block.edge_count; ++i) {
        const auto& edge = graph_.edges[block.first_edge.value + i];
        if (edge.kind == FlowEdgeKind::kException) continue;
        if (next) return false;
        next = edge.target;
      }
      Require(next.has_value());
      at = *next;
    }
    selected.trailing.resize(count);
    std::copy_n(trailing_.begin(), count, selected.trailing.begin());
    return true;
  }
  bool RetainedReferenceInterval(const SelectionRegion& region, OpId call, UseId argument, OpId read,
      WorkBlockId read_commit, const PrefixOperand* staged_operand) {
    const auto& invoke = graph_.ops[call.value];
    const auto& property = graph_.ops[read.value];
    const auto& operation = std::get<ValueInvoke>(invoke.operation);
    // Prefix proves the member and earlier operands against the first
    // snapshot. The selected edge copies then make the later snapshot's
    // input available. A nested eager operand can stage before its own
    // effect and cover the invocation when their snapshots agree.
    const auto end = invoke.first_use.value + invoke.use_count;
    const bool uniform = plan_.exception_stage_domain == ExceptionStageDomain::kUniform;
    if (!region.copy_arms ||
        operation.receiver != InvokeReceiver::kExplicit || operation.form != CallArgumentForm::kRegisters ||
        argument.value < end - operation.arguments || argument.value >= end ||
        !corridors_.SameDispatch(read, call) || (!uniform && !Inert(read_commit, region.header))) return false;
    auto end_of_operands = invoke.block;
    if (staged_operand) {
      const auto stage = staged_operand->consumer;
      const auto& op = graph_.ops[stage.value];
      const auto shape = DescribeEvaluation(op.operation);
      const auto* result = op.result ? std::get_if<OpResult>(&graph_.values[op.result->value].origin) : nullptr;
      if (!uniform || !shape || !shape->expression || shape->inputs != InputEvaluation::kEager ||
          shape->source != SourceEvaluation::kDirect || !result || !result->commit ||
          staged_operand->input.value < op.first_use.value ||
          staged_operand->input.value - op.first_use.value >= op.use_count ||
          !corridors_.SameCatch(stage, call) ||
          !ReferenceInterval(*result->commit, invoke.block, call, call, true)) return false;
      // The selected operand may precede other eager values. The indexed
      // corridor below excludes intervening effects, exceptions and copies.
      // Source flow independently checks the resulting binding reads.
      end_of_operands = op.block;
    }
    if (!Inert(region.join, end_of_operands, true)) return false;
    const auto retained = [&](ValueId value) {
      return HasRetainedEvaluationValue(graph_, plan_, value) &&
          (value.value >= plan_.logical_values.size() || !plan_.logical_values[value.value]);
    };
    for (std::uint32_t i = 0; i < property.use_count; ++i) {
      const auto operand = ResolveEvaluationOperand(plan_, graph_.uses[property.first_use.value + i].operand);
      const auto* value = std::get_if<ValueId>(&operand);
      if (!value || retained(*value)) continue;
      // A base already owned by this member can retain its existing placement.
      // The shared stage covers its original throw before the member lookup.
      const auto* origin = std::get_if<OpResult>(&graph_.values[value->value].origin);
      if (!uniform || !origin || roots_[origin->op.value] != read ||
          (EvaluationMayThrow(graph_, plan_, origin->op) && !corridors_.SameCatch(origin->op, read)))
        return false;
    }
    for (auto i = argument.value + 1; i < end; ++i) {
      const auto operand = ResolveEvaluationOperand(plan_, graph_.uses[i].operand);
      const auto* value = std::get_if<ValueId>(&operand);
      if (!value || retained(*value)) continue;
      const auto* origin = std::get_if<OpResult>(&graph_.values[value->value].origin);
      if (!origin) return false;
      const auto& op = graph_.ops[origin->op.value];
      const auto shape = DescribeEvaluation(op.operation);
      if (!shape || shape->source != SourceEvaluation::kPure || op.use_count || !Pure(op)) return false;
    }
    if (uniform) return true;
    for (const auto part : region.condition_phases) {
      const auto& block = graph_.blocks[part.value];
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        const auto& op = graph_.ops[block.first_op.value + i];
        if (op.life == ValueLife::kLive && !Pure(op)) return false;
      }
    }
    return true;
  }
  enum class Placement : std::uint8_t { kConsumer, kOriginal };
  OpId ArmThrowSite(OpId root) {
    if (plan_.literal_arm_inputs.empty() || !plan_.literal_arm_inputs[root.value]) return root;
    if (literal_throwers_.empty()) {
      literal_throwers_.resize(graph_.ops.size());
      const auto events = BuildLiteralEventView(graph_, plan_);
      for (const auto& event : events.events) {
        if (event && event->exception_exit && plan_.literal_arm_inputs[event->allocation.value])
          literal_throwers_[event->allocation.value] = event->operation;
      }
    }
    // LiteralArmIndex has proved that all original throws in this arm share
    // one dispatch and copy state, even when creating the container cannot throw.
    return literal_throwers_[root.value].value_or(root);
  }
  struct ArmCatchState {
    std::optional<OpId> site;
    bool split = false;
    bool pending_reference = false;
  };
  void IndexArmCatches() {
    if (arm_catches_.empty() && !graph_.exceptional_exits.empty()) {
      // An arm ending in a pure operation can still own throwing inline
      // operands. Index their actual exits by the already checked inline
      // owner so a later consumer has to preserve the whole arm's catch state.
      arm_catches_.resize(graph_.ops.size());
      for (const auto& exit : graph_.exceptional_exits) {
        const auto owner = roots_[exit.op.value];
        if (owner == exit.op || EvaluationMayThrow(graph_, plan_, owner) ||
            !PhaseCorridors::Event(graph_.ops[exit.op.value], BeforeLogicalFusion(graph_, plan_, exit.op.value)))
          continue;
        auto& state = arm_catches_[owner.value];
        if (state.split) continue;
        if (state.site && !corridors_.SameCatch(*state.site, exit.op)) state.split = true;
        state.site = exit.op;
        state.pending_reference |= plan_.phase_prefix_domain == PhasePrefixDomain::kSelection &&
            NeedsMemberReference(graph_, plan_, exit.op) &&
            ReferenceArguments::PendingProperty(graph_, plan_, exit.op).has_value();
      }
    }
  }
  bool PreservesSelectionCatch(OpId operation, OpId execution, std::optional<OpId> lexical_anchor) {
    return lexical_anchor == execution ? corridors_.PreservesCatchAt(operation, execution) :
        corridors_.SameCatch(operation, execution);
  }
  bool ArmScope(const SelectionRegion& region, OpId execution,
      Placement placement = Placement::kConsumer, bool staged_arm = false,
      std::optional<OpId>* lexical_anchor = nullptr) {
    std::array<OpId, 2> throwers;
    std::size_t count = 0;
    bool reference = false;
    for (const auto* arm : {&region.right, &*region.consequent}) {
      // Snapshot inputs have no producer owned by the selected arm. Discovery
      // preserves their inert path, original edge use and available binding.
      if (std::holds_alternative<SelectionSnapshot>(*arm) || std::holds_alternative<SelectionChild>(*arm)) continue;
      const auto producer = SelectionArmProducer(graph_, plan_, *arm);
      if (!producer) return false;
      const auto root = ArmThrowSite(*producer);
      if (placement == Placement::kOriginal) {
        if (corridors_.NeedsLocalStage(root)) return false;
      } else if (EvaluationMayThrow(graph_, plan_, root)) {
        throwers[count++] = root;
      } else {
        IndexArmCatches();
        if (arm_catches_.empty()) continue;
        const auto& state = arm_catches_[root.value];
        if (state.split) return false;
        if (!state.site) continue;
        throwers[count++] = *state.site;
        reference |= state.pending_reference;
      }
    }
    // A pending Reference in one arm may need the enclosing test to own
    // the selection and its dependent tests. Check each arm at that same
    // anchor; an enclosing Reference still checks its own throwing dispatch.
    const bool lexical = lexical_anchor && (reference || *lexical_anchor == execution);
    const auto preserves = [&](OpId operation) {
      return PreservesSelectionCatch(operation, execution, lexical ? std::optional{execution} : std::nullopt);
    };
    for (const auto effect : region.arm_effects) {
      if (corridors_.NeedsLocalStage(effect)) return false;
      if (placement != Placement::kConsumer || !EvaluationMayThrow(graph_, plan_, effect) ||
          preserves(effect)) continue;
      // This root is already owned once by the selected copy arm. A staged
      // Reference can keep its own Before snapshot inside that expression.
      if (!staged_arm ||
          !corridors_.SameDispatch(EvaluationThrowSite(plan_, effect), EvaluationThrowSite(plan_, execution)))
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) if (!preserves(throwers[i])) return false;
    if (lexical && reference && !EvaluationMayThrow(graph_, plan_, execution)) *lexical_anchor = execution;
    return true;
  }
  bool IndependentArmStage(OpId effect, OpId prefix) {
    return EvaluationMayThrow(graph_, plan_, effect) &&
        corridors_.SameDispatch(EvaluationThrowSite(plan_, effect), EvaluationThrowSite(plan_, prefix)) &&
        !corridors_.SameCatch(effect, prefix);
  }
  void PhiReads(const SelectionRegion& region, auto record) {
    for (const auto edge : {region.keep_input, region.evaluate_input}) {
      if (!edge) continue;
      if (!region.copy_arms) {
        record(std::pair{region.merged, *edge});
        continue;
      }
      const auto& bundles = plan_.phis->bundles;
      const IncomingKey incoming{*edge};
      const auto bundle = std::lower_bound(bundles.begin(), bundles.end(), incoming,
          [&](const auto& item, const auto& key) { return IncomingLess(item.incoming, key); });
      Require(bundle != bundles.end() && SameIncoming(bundle->incoming, incoming));
      for (std::size_t i = bundle->first; i < std::size_t(bundle->first) + bundle->count; ++i) {
        if (plan_.phis->projection[i] == PhiCopyUse::kRetained)
          record(std::pair{plan_.phis->copies[i].destination, *edge});
      }
    }
    if (region.HasSharedInputs()) for (const auto& condition : region.conditions) {
      if (condition.shared_input) record(std::pair{region.merged, *condition.shared_input});
    }
  }
  struct OperandRead {
    OpId consumer;
    SelectionScopeRead location;
    UseId input;
    auto operator<=>(const OperandRead&) const = default;
  };
  std::vector<OperandRead> IndexOperandReads(std::span<const PhaseSelectionOperand> selected,
      std::span<const UseId> inputs, const SelectionScopeTree& scope,
      std::span<const SelectionScopeOwner> owned) {
    std::vector<std::optional<UseId>> by_ordinal;
    by_ordinal.resize(scope.Index().Regions().size());
    std::vector<OperandRead> reads;
    const auto capacity = owned.size();
    reads.reserve(capacity);
    const auto add = [&](UseId input, SelectionScopeRead reader) {
      reads.emplace_back(std::get<OpId>(graph_.uses[input.value].owner), reader, input);
    };
    for (std::size_t i = 0; i < selected.size(); ++i) {
      const auto index = scope.Index().At(selected[i].branch);
      by_ordinal[scope.intervals[index].begin] = inputs[i];
    }
    for (const auto& site : owned) {
      if (const auto input = site.ArgumentInput(by_ordinal)) add(*input, site.read);
    }
    std::sort(reads.begin(), reads.end(), [&](const auto& a, const auto& b) {
      return a < b;
    });
    return reads;
  }
  void ProposeSharedImmediate(const PhaseSelectionOperand& entry, OpId producer,
      std::span<const SelectionScopeOwner> owned, SelectionScopeInterval interval) {
    if (!repeat_candidates_ || plan_.phase_prefix_domain != PhasePrefixDomain::kSelection || !entry.input)
      return;
    const auto* reference = std::get_if<PhaseCallReference>(&entry.owner);
    const auto placement = BeforeLogicalFusion(graph_, plan_, producer.value);
    if (!reference || placement.kind != EvaluationKind::kRoot ||
        placement.temporary != TemporaryReason::kMultipleUses || !ImmediateCopyOperand(graph_, producer))
      return;
    bool selected = false;
    for (auto at = FirstUse(*graph_.ops[producer.value].result); at; at = NextUse(*at)) {
      const auto& use = graph_.uses[at->value];
      if (const auto* owner = std::get_if<OpId>(&use.owner)) {
        const auto root = roots_[owner->value];
        const auto execution = PhasePredicateExecutionRoot(graph_, plan_, roots_, root);
        selected = SelectionOwns(owned, execution, interval);
      } else if (use.role == OperandRole::kPhiInput && use.incoming) {
        if (const auto* edge = std::get_if<EdgeId>(&*use.incoming))
          selected = SelectionOwns(owned, std::pair{std::get<ValueId>(use.owner), *edge}, interval);
      }
      if (selected) break;
    }
    // The missing reference proposes this retry only after an actual use in
    // its selected argument. Any outside observer can read the same immutable
    // immediate at its original occurrence. Replaying verifies all uses.
    if (!selected) return;
    auto& candidates = *repeat_candidates_;
    if (candidates.size() == candidates.capacity()) {
      const auto previous = candidates.capacity();
      const auto next = previous ? 2 * previous : 1;
      candidates.reserve(next);
    }
    candidates.push_back({producer, *entry.input});
  }
  bool ClosedScope(std::span<const PhaseSelectionOperand> selected, const SelectionScopeTree& scope,
      std::span<std::uint8_t> failures = {},
      std::span<const UseId> inputs = {}) {
    Require(inputs.empty() || inputs.size() == selected.size());
    const auto regions = scope.Index().Regions();
    bool valid = true;
    // Index locally checked candidates together. Publication rejects the
    // dependent family if any scope proof fails. A descendant predicate may
    // consume the saved value; unowned prefixes and early outer reads may not.
    // Euler intervals express descendant membership without ancestor walks.
    using Owned = SelectionScopeOwner;
    const auto arm_reference = [&](const PhaseSelectionOperand& entry,
                                   const SelectionRegion& region) -> std::optional<Owned> {
      const auto* reference = std::get_if<PhaseCallReference>(&entry.owner);
      if (!reference || !region.prefix_parent) return {};
      const auto parent_index = scope.Index().Find(*region.prefix_parent);
      if (!parent_index) return {};
      const auto& parent = regions[*parent_index];
      // The inner call's checked Reference executes before its arguments.
      // Attribute that read to the enclosing arm that consumes the call,
      // never to the later predicate whose operand uses the Reference.
      for (const auto* arm : {&parent.right, &*parent.consequent}) {
        if (SelectionArmProducer(graph_, plan_, *arm) == roots_[reference->call.value]) {
          const auto ordinal = scope.intervals[*parent_index].begin;
          return Owned{reference->callee, ordinal, ordinal};
        }
      }
      return {};
    };
    std::vector<Owned> owned;
    std::size_t capacity = 0;
    for (const auto& entry : selected) {
      const auto& region = regions[scope.Index().At(entry.branch)];
      capacity += 1 + region.conditions.size() + entry.prefix.size() + entry.trailing.size() +
          entry.condition_prefixes.size() + region.arm_effects.size();
      capacity += arm_reference(entry, region).has_value();
      PhiReads(region, [&](auto) { ++capacity; });
      for (const auto* arm : {&region.right, &*region.consequent}) {
        if (SelectionArmProducer(graph_, plan_, *arm)) ++capacity;
      }
    }
    owned.resize(capacity); std::size_t count = 0;
    for (const auto& entry : selected) {
      const auto index = scope.Index().At(entry.branch);
      const auto& region = regions[index]; const auto& interval = scope.intervals[index];
      const auto add = [&](OpId operation) {
        owned[count++] = {operation, interval.begin, interval.begin};
      };
      PhiReads(region, [&](auto read) {
        // The selected arm owns this exact incoming read even when it
        // supplies an inner predicate of a later argument selection.
        const auto owner = region.copy_arms ? interval.begin : interval.call_prefix.value_or(interval.begin);
        owned[count++] = {read, owner, interval.begin};
      });
      add(entry.branch);
      if (const auto reference = arm_reference(entry, region)) owned[count++] = *reference;
      for (const auto& condition : region.conditions) add(condition.branch);
      for (const auto op : entry.prefix) add(op);
      for (const auto op : entry.trailing) add(op);
      for (const auto& prefix : entry.condition_prefixes) add(prefix.operation);
      for (const auto effect : region.arm_effects) add(effect);
      for (const auto* arm : {&region.right, &*region.consequent}) {
        if (const auto producer = SelectionArmProducer(graph_, plan_, *arm)) add(*producer);
      }
    }
    Require(count == capacity);
    std::sort(owned.begin(), owned.end(), [&](const Owned& a, const Owned& b) { return a < b; });
    std::optional<std::vector<OperandRead>> operand_reads;
    const auto later_operand = [&](const PhaseSelectionOperand& entry, WorkBlockId join,
        SelectionScopeRead reader, WorkBlockId observation) {
      if (inputs.empty() || !entry.input || std::holds_alternative<PhaseSelectionArm>(entry.owner) ||
          !Availability().Dominates(BlockId{join.value}, BlockId{observation.value})) return false;
      if (!operand_reads) operand_reads = IndexOperandReads(selected, inputs, scope, owned);
      const auto consumer = entry.Consumer();
      const auto key = std::pair{consumer, reader};
      const auto found = std::lower_bound(operand_reads->begin(), operand_reads->end(),
          key, [&](const auto& item, const auto& target) {
            return std::pair{item.consumer, item.location} < target;
          });
      // These slots were checked together and publish atomically. An arm
      // inherits its argument slot, but cannot export a conditional save.
      // Compare the earliest owner; overlapping claims cannot hide a read
      // that precedes the save. Use the actual edge source for phi reads.
      return found != operand_reads->end() && found->consumer == consumer &&
          found->location == reader && found->input > *entry.input;
    };
    for (const auto& entry : selected) {
      const auto index = scope.Index().At(entry.branch);
      const auto& region = regions[index]; const auto interval = scope.intervals[index];
      for (const auto prefix : entry.prefix) {
        const auto value = *graph_.ops[prefix.value].result;
        for (auto at = FirstUse(value); at; at = NextUse(*at)) {
          const auto& use = graph_.uses[at->value];
          const auto* owner = std::get_if<OpId>(&use.owner);
          const auto execution = owner ? std::optional{
              PhasePredicateExecutionRoot(graph_, plan_, roots_, roots_[owner->value])} : std::nullopt;
          if (execution && SelectionOwns(owned, *execution, interval)) continue;
          // A checked member Reference keeps its lookup before the selected
          // arguments. When this enclosure owns the completed invocation, it
          // also owns the lookup's original operand reads.
          if (owner && scope.UsesProjectedParents()) {
            const auto call = CompletedReference(*owner);
            if (call && SelectionOwns(owned, *call, interval)) continue;
          }
          // Only eager groups name the completed enclosing expression here.
          // Original-control bindings name an entry branch, not completion.
          if (scope.UsesProjectedParents() && PhaseCompletionPrecedes(graph_, Availability(), entry.execution, *at)) continue;
          // Keep the original phi observation in this selection or at an
          // indexed port of a jointly checked later operand.
          const auto* merged = std::get_if<ValueId>(&use.owner);
          const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
          if (merged && edge && use.role == OperandRole::kPhiInput) {
            const auto& incoming = graph_.edges[edge->value];
            if (SelectionOwns(owned, std::pair{*merged, *edge}, interval)) continue;
            if (*merged == region.merged &&
                (*edge == region.keep_input || *edge == region.evaluate_input || incoming.target == region.join))
              continue;
            if (later_operand(entry, region.join, std::pair{*merged, *edge}, incoming.source)) continue;
          }
          if (execution && later_operand(entry, region.join, *execution, graph_.ops[owner->value].block))
            continue;
          if (failures.empty()) return false;
          // Publish no moved prefix. A pure immediate can instead be
          // replayed at its original uses by the existing Reference retry.
          ProposeSharedImmediate(entry, prefix, owned, interval);
          failures[entry.branch.value] = 1; valid = false; break;
        }
      }
    }
    return valid;
  }
  struct CompletedOperand {
    std::optional<UseId> input;
    std::optional<OpId> execution;
    bool visiting = false;
  };
  void RecordCompletedOperand(OpId producer, UseId input, std::optional<OpId> execution = {}) {
    if (completed_operands_.empty()) completed_operands_.resize(graph_.ops.size());
    auto& saved = completed_operands_[producer.value];
    Require(!saved.input || saved.input == input);
    saved.input = input;
    // A group can prove another enclosure for the same use. The first
    // nontrivial completion still proves that use and is the next link
    // toward an enclosing result.
    if (execution && *execution != producer && !saved.execution)
      saved.execution = execution;
  }
  std::optional<ValueId> RetainedPrefixCompletion(OpId source) {
    const auto retained = [&](OpId owner) -> std::optional<ValueId> {
      const auto result = graph_.ops[owner.value].result;
      return result && HasRetainedEvaluationValue(graph_, plan_, *result) ? result : std::nullopt;
    };
    auto result = retained(source);
    if (result || completed_operands_.empty()) return result;
    const auto next = [&](OpId operation) -> std::optional<OpId> {
      const auto& completed = completed_operands_[operation.value];
      if (!completed.input) return {};
      const auto& input = graph_.uses[completed.input->value];
      if (const auto* owner = std::get_if<OpId>(&input.owner)) {
        const auto root = roots_[owner->value];
        if (retained(root)) return root;
      }
      return completed.execution;
    };
    const auto first = next(source);
    if (!first) return {};
    result = retained(*first);
    if (result) return result;

    // Each earlier group supplies the execution that consumed this exact
    // operand. Follow those proved links until a result remains available.
    // Compress the visited links even when a later group has yet to prove
    // the tail. Never cache a negative lookup across publication of a link.
    auto at = *first;
    completed_operands_[source.value].visiting = true;
    while (!result) {
      const auto parent = next(at);
      if (!parent || *parent == at) break;
      auto& visited = completed_operands_[at.value].visiting;
      Require(!visited);
      visited = true;
      at = *parent;
      result = retained(at);
    }
    while (source != at) {
      const auto parent = next(source);
      auto& completed = completed_operands_[source.value];
      Require(parent && completed.visiting);
      completed.visiting = false;
      completed.execution = at;
      source = *parent;
    }
    return result;
  }
  bool RetainedPredicateInput(OpId source, OpId test, std::optional<OpId> boundary = {}) {
    const auto original = graph_.ops[source.value].result;
    const auto available = [&](ValueId value, OpId at) {
      const auto& use = graph_.ops[at.value];
      return ValueAvailableAt(graph_, predicates_.order->Dominators(), value, use.block, use.order);
    };
    if (!original || !available(*original, test)) return false;
    // Replay sees a previously saved sibling inline at its unique use.
    // The joint operand proof checks that exact occurrence independently.
    if (source.value < plan_.phase_references.size()) {
      const auto use = plan_.phase_references[source.value];
      if (use && use->value < graph_.uses.size() && SavedUse(source, true) == use) {
        const auto* owner = std::get_if<OpId>(&graph_.uses[use->value].owner);
        if (owner && PredicateOwns(test, *owner) && ArgumentOccurrence(use, *owner) &&
            (!boundary || available(*original, *boundary))) return true;
      }
    }
    const auto result = RetainedPrefixCompletion(source);
    return result && (*original == *result || available(*result, test)) &&
        (!boundary || available(*result, *boundary));
  }
  bool PredicateReference(OpId id, OpId next, OpId branch, OpId execution,
      EvaluationKind expected, InlineReferences* inline_calls) {
    if (!inline_calls || inline_calls->groups.empty()) return false;
    if (!inline_calls->groups[next.value]) {
      // The predicate can await a selected call or read its result. The
      // callee still belongs to that direct inline invocation. Require the
      // original callee and argument proof through ReferenceCommit and the
      // same publication dependency as a bare predicate invocation.
      const auto& root = graph_.ops[next.value];
      if (BeforeLogicalFusion(graph_, plan_, next.value).kind != expected || root.use_count != 1 ||
          (!std::holds_alternative<ValueNamedRead>(root.operation) &&
           !(std::holds_alternative<ValueAwait>(root.operation) && corridors_.EmbeddableSuspension(next))))
        return false;
      const auto call = EvaluationProducer(graph_, plan_, root.first_use);
      if (!call || !inline_calls->groups[call->value] || roots_[call->value] != next) return false;
      const auto placement = BeforeLogicalFusion(graph_, plan_, call->value);
      if (placement.kind != EvaluationKind::kInline || placement.consumer != root.first_use) return false;
      next = *call;
      expected = EvaluationKind::kInline;
    }
    const auto reference = ReferenceCommit(id, execution, graph_.ops[branch.value].block,
        expected, inline_calls->groups);
    if (!reference || reference->call != next) return false;
    inline_calls->used.push_back({id, reference->call});
    return true;
  }
  // module(convert(test ? a : b)).field can own a selected array predicate.
  // The callee read precedes the argument decision and the property follows
  // the call. Only propose a prefix for that exact single-use call chain.
  // SelectionSpan must still consume every owned event and the intervening
  // decision through its predicate parent, and merge all throw snapshots.
  bool ArrayPredicateCall(OpId read, OpId next, std::optional<OpId> allocation) {
    if (!allocation || !std::holds_alternative<ValueArrayAllocation>(graph_.ops[allocation->value].operation) ||
        !std::holds_alternative<ValueNamedRead>(graph_.ops[next.value].operation) ||
        graph_.ops[next.value].use_count != 1) return false;
    const auto& op = graph_.ops[read.value];
    if (!op.result || !std::holds_alternative<ValueModuleRead>(op.operation)) return false;
    const auto use = corridors_.UniqueUse(*op.result);
    if (!use || graph_.uses[use->value].role != OperandRole::kCallee) return false;
    const auto* call = std::get_if<OpId>(&graph_.uses[use->value].owner);
    if (!call || roots_[call->value] != next) return false;
    const auto& expression = graph_.ops[call->value];
    const auto* invoke = std::get_if<ValueInvoke>(&expression.operation);
    if (!invoke || invoke->receiver != InvokeReceiver::kUndefined || expression.use_count != 2 ||
        expression.first_use != use || EvaluationProducer(graph_, plan_, graph_.ops[next.value].first_use) != *call)
      return false;
    const auto argument = UseId{expression.first_use.value + 1};
    const auto convert = EvaluationProducer(graph_, plan_, argument);
    if (!convert || roots_[convert->value] != next) return false;
    const auto& nested = graph_.ops[convert->value];
    const auto* inner = std::get_if<ValueInvoke>(&nested.operation);
    if (!inner || inner->receiver != InvokeReceiver::kUndefined || nested.use_count != 2) return false;
    auto argument_input = UseId{nested.first_use.value + 1};
    if (const auto id = EvaluationProducer(graph_, plan_, argument_input)) {
      const auto& copy = graph_.ops[id->value];
      if (roots_[id->value] != next || !std::holds_alternative<ValueCopy>(copy.operation) ||
          copy.use_count != 1 || !CanErasePureOp(copy)) return false;
      argument_input = copy.first_use;
    }
    const auto input = ResolveEvaluationOperand(plan_, graph_.uses[argument_input.value].operand);
    const auto* value = std::get_if<ValueId>(&input);
    return value && std::holds_alternative<PhiDefinition>(graph_.values[value->value].origin);
  }
  std::optional<std::size_t> PredicatePrefix(const SelectionRegion& region, OpId execution,
      Placement placement = Placement::kConsumer, std::optional<OpId> dispatch = {},
      InlineReferences* inline_calls = nullptr, std::optional<OpId> enclosing_lookup = {},
      std::optional<OpId> lexical_anchor = {}, bool selected_base = false) {
    const auto range = predicates_.ranges[region.branch.value];
    const auto reference = placement == Placement::kConsumer && range.count && !selected_base ?
        (enclosing_lookup ? enclosing_lookup : MemberProperty(graph_, plan_, execution)) : std::nullopt;
    std::size_t count = 0, retained = 0;
    for (std::size_t p = 0; p < range.count; ++p) {
      const auto id = predicates_.operations[range.first + p];
      // A proved selection transport already belongs to the exact operand of
      // this predicate. Replay can see its former root placement, but must
      // not schedule a second execution as a separate prefix root.
      if (OwnsTransport(region.branch, id)) continue;
      const auto next = p + 1 == range.count ? region.branch : predicates_.operations[range.first + p + 1];
      const bool adjacent =
          (predicates_.order->after[id.value] == next &&
           predicates_.order->before[next.value] == EffectPredecessor{id}) ||
          (placement == Placement::kConsumer && ArrayPredicateCall(id, next, enclosing_lookup));
      const auto predicate_execution = dispatch.value_or(execution);
      const bool same_catch = placement == Placement::kOriginal || !EvaluationMayThrow(graph_, plan_, id) ||
          PreservesSelectionCatch(id, predicate_execution, lexical_anchor);
      // Composition can hide the member lookup from the predicate's event
      // chain. An argument still runs after that lookup. Preserve evaluated
      // inputs at their original roots when they precede the lookup.
      const bool before_reference = reference && ExecutionBeforeLookup(id, *reference);
      if (placement == Placement::kConsumer && (!adjacent || before_reference || (enclosing_lookup && !same_catch))) {
        // The predicate can start with a callee read whose argument selects a
        // value before invocation. Its existing Reference group owns the gap.
        const auto next_kind = BeforeLogicalFusion(graph_, plan_, next.value).kind;
        if (!adjacent && !before_reference && (next_kind == EvaluationKind::kRoot || next_kind == EvaluationKind::kInline) &&
            same_catch && !corridors_.NeedsLocalStage(id) &&
            PredicateReference(id, next, region.branch, predicate_execution, next_kind, inline_calls)) continue;
        // Keep materialized values at their original roots. Only the
        // contiguous suffix can move into the conditional's consumer.
        // Storage and Commit availability apply independently of the two
        // arm values. The consumer still owns its interval and catch proof.
        for (; retained <= p; ++retained) {
          const auto saved = predicates_.operations[range.first + retained];
          if (OwnsTransport(region.branch, saved)) continue;
          // A member argument cannot retain an independent root inside the
          // callee-to-call interval, even if it is available at the test.
          if (!RetainedPredicateInput(saved, region.branch, reference)) return {};
        }
        count = 0;
        continue;
      }
      // A selected array operand can stage its checked read with the
      // allocation. Require the same catch snapshot at the predicate's
      // dispatch. LiteralSpan independently checks the entire interval
      // and requires the shared save to belong to this allocation.
      if ((placement == Placement::kOriginal || GuardedInput(plan_, id)) &&
          corridors_.NeedsLocalStage(id) &&
          (placement != Placement::kConsumer || !enclosing_lookup ||
           !std::holds_alternative<ValueArrayAllocation>(graph_.ops[enclosing_lookup->value].operation) ||
           !corridors_.SameCatch(id, predicate_execution))) return {};
      if (!adjacent ||
          !predicates_.order.Before(graph_, id,
                                    graph_.ops[region.branch.value].block,
                                    graph_.ops[region.branch.value].order) ||
          !same_catch)
        return {};
      if (!OwnsGuardedPredicate(region.branch, id)) {
        Require(count < graph_.ops.size()); StorePrefix(count++, id);
      }
    }
    return count;
  }
  std::optional<PhaseSelectionOperand> Child(const SelectionRegion& region, OpId execution,
      Placement placement = Placement::kConsumer, std::optional<OpId> dispatch = {},
      InlineReferences* inline_calls = nullptr, std::optional<OpId>* lexical_anchor = nullptr) {
    Require(region.parent.has_value());
    // A forward edge can be represented as an expression only after the
    // enclosing operand proof has reserved both original phi schedules.
    if (region.forwarded && placement == Placement::kOriginal) return {};
    if (placement == Placement::kConsumer && !ControlOwns(region)) return {};
    const auto anchor = lexical_anchor ? *lexical_anchor : std::nullopt;
    const auto count = PredicatePrefix(region, execution, placement, dispatch, inline_calls, {}, anchor);
    if (!count || !ArmScope(region, dispatch.value_or(execution), placement, false, lexical_anchor)) return {};
    PhaseSelectionOperand result{PhaseSelectionArm{*region.parent}, region.branch, region.merged,
        region.forwarded, {}, execution};
    result.copy_arms = region.copy_arms;
    result.prefix_dispatch = dispatch;
    result.prefix.resize(*count); std::copy_n(prefix_.begin(), *count, result.prefix.begin());
    if (!ConditionPrefixes(region, result, placement, dispatch, inline_calls,
        lexical_anchor ? *lexical_anchor : std::nullopt)) return {};
    return result;
  }
  // Each suffix belongs to its scalar test's exclusive-use domain. The
  // common effect-order index proves its once-only order; original staging
  // and final catch dispatch must remain representable at that same test.
  bool ConditionPrefixes(const SelectionRegion& region, PhaseSelectionOperand& selected, Placement placement,
      std::optional<OpId> dispatch = {}, InlineReferences* inline_calls = nullptr,
      std::optional<OpId> lexical_anchor = {}, std::optional<OpId> enclosing_lookup = {}) {
    std::size_t count = 0;
    for (std::size_t c = 1; c < region.conditions.size(); ++c) {
      count += predicates_.ranges[region.conditions[c].branch.value].count;
    }
    selected.condition_prefixes.resize(count); count = 0;
    std::size_t covered_effects = 0;
    const auto reference = placement == Placement::kConsumer && !selected.condition_prefixes.empty()
        ? (enclosing_lookup ? enclosing_lookup : MemberProperty(graph_, plan_, selected.execution)) : std::nullopt;
    for (std::size_t c = 1; c < region.conditions.size(); ++c) {
      const auto branch = region.conditions[c].branch;
      const auto range = predicates_.ranges[branch.value];
      for (std::size_t p = 0; p < range.count; ++p) {
        const auto id = predicates_.operations[range.first + p];
        if (OwnsTransport(branch, id)) continue;
        // A later test can be the only reader of a value materialized before
        // the choice. Keep the original execution when its result already
        // reaches the first test and, for a member argument, the lookup.
        if (RetainedPredicateInput(id, region.branch, reference)) continue;
        const auto next = p + 1 == range.count ? branch : predicates_.operations[range.first + p + 1];
        const auto execution = placement == Placement::kOriginal ? branch : dispatch.value_or(selected.execution);
        const auto& predicate = graph_.ops[branch.value];
        if (!predicates_.order.Before(graph_, id, predicate.block, predicate.order) ||
            corridors_.NeedsLocalStage(id) ||
            (EvaluationMayThrow(graph_, plan_, id) && !PreservesSelectionCatch(id, execution, lexical_anchor))) return false;
        if (predicates_.order->after[id.value] != next ||
            predicates_.order->before[next.value] != EffectPredecessor{id}) {
          // An invocation can own this callee read and the intervening
          // selected arguments. Its original interval must publish in this
          // dependency family. An independent prefix cannot move ahead of it.
          if (!PredicateReference(id, next, branch, execution, EvaluationKind::kRoot, inline_calls)) return false;
          continue;
        }
        if (OwnsGuardedPredicate(branch, id)) continue;
        const ConditionPrefix prefix{id, branch};
        selected.condition_prefixes[count++] = prefix;
        if (covered_effects < region.condition_effect_candidates.size() &&
            region.condition_effect_candidates[covered_effects] == prefix) ++covered_effects;
      }
    }
    selected.condition_prefixes.resize(count);
    return covered_effects == region.condition_effect_candidates.size();
  }
  void Record(std::vector<CallRouteNote>& refusals) { refusals_ = &refusals; }
  void RetainImmediateCandidates(std::vector<PhaseArgumentOperand>& output) {
    repeat_candidates_ = &output;
  }
  void RetainStagedArgumentDemands(std::vector<StagedArgumentDemand>& output) {
    staged_arguments_ = &output;
  }
 private:
  // The canonical use list already distinguishes no, one and several uses.
  // Its filter belongs to operand selection, independently of corridor reads.
  static std::optional<UseId> UseFromLink(std::uint32_t link) {
    if (!link) return {};
    return UseId{link - 1};
  }
  std::optional<UseId> FirstUse(ValueId value) const { return UseFromLink(heads_[value.value]); }
  std::optional<UseId> NextUse(UseId use) const { return UseFromLink(next_[use.value]); }
  std::optional<UseId> CopyDestination(UseId input) const {
    const auto* owner = std::get_if<OpId>(&graph_.uses[input.value].owner);
    if (!owner) return {};
    const auto& op = graph_.ops[owner->value];
    if (!std::holds_alternative<ValueCopy>(op.operation) || !Pure(op) || !op.result ||
        op.use_count != 1 || op.first_use != input) return {};
    return UniqueUse(*op.result);
  }
  bool MultipleUses(ValueId value) const {
    const auto head = FirstUse(value);
    return head && NextUse(*head).has_value();
  }
  std::optional<UseId> UniqueUse(ValueId value) const {
    const auto head = FirstUse(value);
    return head && !NextUse(*head) ? head : std::nullopt;
  }
  enum class SelectionBranch : std::uint8_t { kAbsent, kSelection, kReferencePrefix, kReferenceArgument };
  void MarkSelection(const SelectionRegion& region, SelectionBranch kind) {
    const auto mark = [&](OpId branch) {
      auto& slot = selection_branches_[branch.value];
      slot = std::max(slot, kind);
    };
    mark(region.branch);
    // Shared-arm decisions have several scalar tests for one result.
    for (const auto& condition : region.conditions) { mark(condition.branch); }
  }
  bool IsSelectionBranch(OpId id) const {
    return selection_branches_[id.value] != SelectionBranch::kAbsent;
  }
  bool InReferenceArgument(OpId branch) const {
    return selection_branches_[branch.value] >= SelectionBranch::kReferencePrefix;
  }
  std::optional<OpId> EagerPredicateOwner(OpId root) const {
    // An invocation owns its own argument interval. The prefix can consume it
    // only after that separate Reference proof has completed.
    if (std::holds_alternative<ValueInvoke>(graph_.ops[root.value].operation)) return {};
    return predicates_.Owner(root);
  }
  void PropagateReferencePrefixes(std::span<const OperandSelection> operands, const SelectionScopeIndex& index) {
    struct Demand {
      std::optional<SelectionScopeOrdinal> parent;
      enum class Visit : std::uint8_t { kUnseen, kActive, kDone } visit = Visit::kUnseen;
    };
    std::vector<Demand> pending;
    for (const auto& operand : operands) {
      // A test can already be the exact inline root of the operand. The
      // predicate index describes the separate retained roots, so follow
      // the inline root as well when it names a selection.
      const auto root = roots_[operand.consumer.value];
      const auto owner = EagerPredicateOwner(root).value_or(root);
      const auto parent = index.Find(owner);
      if (!parent || *parent == operand.region ||
          CrossesInvocation(index.Regions()[operand.region].branch, owner)) continue;
      if (pending.empty()) pending.resize(index.Regions().size());
      pending[operand.region].parent = parent;
    }
    if (pending.empty()) return;
    for (const auto& operand : operands) {
      std::optional<SelectionScopeOrdinal> at{static_cast<SelectionScopeOrdinal>(operand.region)}, path;
      // One eager predicate owner per operand. Reverse the temporary path
      // while resolving it, then mark every prefix that reaches a demanded
      // Reference. A cycle without that anchor acquires no demand.
      while (at && !InReferenceArgument(index.Regions()[*at].branch) &&
          pending[*at].visit == Demand::Visit::kUnseen) {
        auto& item = pending[*at];
        item.visit = Demand::Visit::kActive;
        const auto parent = item.parent;
        item.parent = path;
        path = at;
        at = parent;
      }
      const bool demanded = at && InReferenceArgument(index.Regions()[*at].branch);
      while (path) {
        auto& item = pending[*path];
        item.visit = Demand::Visit::kDone;
        if (demanded) MarkSelection(index.Regions()[*path], SelectionBranch::kReferencePrefix);
        path = item.parent;
      }
    }
  }
  std::optional<OpId> PhiArmOwner(const OperandSelection& operand) const {
    const auto root = roots_[operand.consumer.value];
    const auto& region = regions_[operand.region];
    const auto arm = predicates_.argument_arms.empty() ? std::nullopt : predicates_.argument_arms[root.value];
    if (arm && *arm != region.branch &&
        (selection_branches_[arm->value] == SelectionBranch::kReferenceArgument ||
         region.prefix_parent == arm)) return arm;
    return {};
  }
  OpId OperandOwner(const OperandSelection& operand) const {
    if (const auto arm = PhiArmOwner(operand)) return *arm;
    const auto root = roots_[operand.consumer.value];
    const auto& region = regions_[operand.region];
    const auto predicate = predicates_.Owner(root);
    if (!predicate) return root;
    // The full enclosure census also owns retained results read by a test
    // and forwarded on its keep edge. Reuse that owner for a selection
    // feeding the retained expression, even if discovery found both phis
    // independently. Use it when the selected argument still needs the
    // enclosing Reference interval. A nested call retains its own argument
    // proof; the prefix walk can consume a proved call via ReferenceCommit.
    // Belonging to one prefix does not make an independently indexed
    // predicate its owner. The two proofs must name the same selection.
    if (region.prefix_parent == predicate ||
        (InReferenceArgument(*predicate) && EagerPredicateOwner(root))) return *predicate;
    return root;
  }
  // The ordered prefix can check this event without adding another source root.
  bool OwnsGuardedPredicate(OpId branch, OpId read) const {
    const auto result = graph_.ops[read.value].result;
    return result && callees_[result->value] && predicates_.Owner(read) == branch &&
        plan_.operations[read.value].kind == EvaluationKind::kPredicateSnapshot;
  }
  std::optional<OpId> TransportOwner(OpId operation) const {
    return transport_owners_.empty() ? std::nullopt : transport_owners_[operation.value];
  }
  bool PredicateOwns(OpId branch, OpId operation) const {
    const auto root = roots_[operation.value];
    return root == branch || predicates_.Owner(root) == branch;
  }
  bool OwnsTransport(OpId branch, OpId operation) const {
    const auto owner = TransportOwner(operation);
    return owner && PredicateOwns(branch, *owner);
  }
  void StorePrefix(std::size_t index, OpId id) {
    Require(index <= prefix_.size());
    if (index < prefix_.size()) {
      prefix_[index] = id;
      return;
    }
    prefix_.push_back(id);
  }
  void AppendOperand(PhaseArgumentOperand operand) {
    operands_.push_back(operand);
  }
  bool ChildPrefix(OpId branch, OpId operation, WorkBlockId end) const {
    if (chain_prefix_.empty() || !chain_prefix_[operation.value] || OwnsTransport(branch, operation))
      return false;
    const auto owner = predicates_.Owner(operation);
    // A retained operand can feed a later test through its enclosing call.
    // That test cannot account for an event in a corridor that ends before
    // reaching it. The corridor still checks the operand at its exact use.
    return !owner || (*owner != branch &&
        predicates_.order->Dominators().Dominates({graph_.ops[owner->value].block.value}, {end.value}));
  }
  const ChainedSelection* Chain(OpId branch) {
    const auto row = std::lower_bound(chained_.begin(), chained_.end(), branch,
        [&](const ChainedSelection& item, OpId wanted) { return item.branch < wanted; });
    return row != chained_.end() && row->branch == branch ? &*row : nullptr;
  }
  struct ReferencePosition {
    std::optional<WorkBlockId> head;
    // A corridor visits each block and operation at most once. The indices
    // fit the same domain as WorkBlockId and OpId.
    std::uint32_t order = 0, effects = 0, run_start = 0;
    std::optional<OpId> root;
  };
  struct ReferenceExit {
    WorkBlockId target;
    ReferencePosition position;
  };
  struct ReferenceLink {
    using Ordinal = decltype(WorkBlock::edge_count);
    static constexpr auto kNoSuccessor = std::numeric_limits<Ordinal>::max();
    Ordinal successor = kNoSuccessor;
    bool has_previous = false;
  };
  void IndexReferences() {
    if (!reference_positions_.empty()) return;
    // A sole normal successor serves both roles: continue within the
    // corridor, or observe its boundary without entering a shared target.
    // Retain its ordinal in the existing adjacency, not a second edge.
    std::vector<ReferenceLink> links(graph_.blocks.size());
    reference_positions_.resize(graph_.blocks.size());
    reference_bad_catches_.resize(graph_.ops.size());
    const auto joins_corridor = [&](WorkBlockId target) {
      return incoming_[target.value] == 1 && graph_.phases[target.value].phase != ExceptionPhase::kCatch;
    };
    for (std::size_t b = 0; b < graph_.blocks.size(); ++b) {
      if (graph_.phases[b].phase == ExceptionPhase::kCatch) continue;
      const auto& block = graph_.blocks[b];
      auto successor = ReferenceLink::kNoSuccessor;
      for (ReferenceLink::Ordinal i = 0; i < block.edge_count; ++i) {
        if (graph_.edges[block.first_edge.value + i].kind == FlowEdgeKind::kException) continue;
        if (successor != ReferenceLink::kNoSuccessor) { successor = ReferenceLink::kNoSuccessor; break; }
        successor = i;
      }
      if (successor == ReferenceLink::kNoSuccessor) continue;
      const auto edge = block.first_edge.value + successor;
      if (copied_[edge]) continue;
      links[b].successor = successor;
      const auto target = graph_.edges[edge].target;
      if (joins_corridor(target)) links[target.value].has_previous = true;
    }
    // Disjoint normal corridors carry the last homogeneous effect-owner run.
    // Closed cycles have no head. Only a real cross-corridor exit needs an
    // endpoint coordinate in addition to the block's own position.
    for (std::size_t head = 0; head < graph_.blocks.size(); ++head) {
      if (links[head].has_previous) continue;
      ReferencePosition position{WorkBlockId{static_cast<std::uint32_t>(head)}};
      auto at = head;
      for (;;) {
        Require(!reference_positions_[at].head);
        reference_positions_[at] = position;
        const auto& block = graph_.blocks[at];
        for (std::uint32_t i = 0; i < block.op_count; ++i) {
          const OpId id{block.first_op.value + i}; const auto& op = graph_.ops[id.value];
          if (op.life != ValueLife::kLive) continue;
          const bool copies = corridors_.NeedsLocalStage(id);
          if (Pure(op) && !copies) continue;
          const auto root = copies ? std::optional<OpId>{} : std::optional{roots_[id.value]};
          if (root != position.root) { position.root = root; position.run_start = position.effects; }
          ++position.effects;
          if (op.exceptional == ExceptionalCompletion::kMayThrow &&
              !corridors_.SameCatch(id, roots_[id.value])) reference_bad_catches_[roots_[id.value].value] = 1;
        }
        const auto successor = links[at].successor;
        if (successor == ReferenceLink::kNoSuccessor) break;
        ++position.order;
        const auto target = graph_.edges[block.first_edge.value + successor].target;
        if (!joins_corridor(target)) {
          if (reference_exit_indices_.empty()) reference_exit_indices_.resize(graph_.blocks.size());
          reference_exits_.push_back({target, position});
          reference_exit_indices_[head] = static_cast<std::uint32_t>(reference_exits_.size());
          break;
        }
        at = target.value;
      }
    }
  }
  const ReferencePosition& ReferenceFinish(WorkBlockId head, WorkBlockId end) const {
    if (!reference_exit_indices_.empty()) {
      if (const auto index = reference_exit_indices_[head.value]) {
        const auto& exit = reference_exits_[index - 1];
        if (exit.target == end) return exit.position;
      }
    }
    return reference_positions_[end.value];
  }
  bool ReferenceInterval(WorkBlockId at, WorkBlockId end, OpId owner, OpId call, bool join_entry = false) {
    if (at == end) return true;
    if (incoming_[at.value] != 1 && !join_entry) return false;
    IndexReferences();
    const auto& begin = reference_positions_[at.value];
    if (!begin.head) return false;
    // The destination is observed before entering it. Its other predecessors
    // do not invalidate the original unique path, and its effects stay outside
    // this interval; never introduce a single-entry requirement at the endpoint.
    const auto& finish = ReferenceFinish(*begin.head, end);
    if (begin.head != finish.head || begin.order >= finish.order) return false;
    if (begin.effects == finish.effects) return true;
    return finish.root == owner && finish.run_start <= begin.effects &&
        !reference_bad_catches_[owner.value] && corridors_.SameCatch(owner, call);
  }
  bool AncestorPrefix(PhaseSelectionOperand& selected, OpId call, UseId argument,
      OpId read, WorkBlockId begin, OpId child_read, const PrefixOperand* enclosing_operand,
      InlineReferences& inline_calls) {
    const auto end = graph_.ops[child_read.value].block;
    if (ReferenceInterval(begin, end, child_read, child_read)) return true;
    // The enclosing Reference already ran before these earlier arguments.
    // Check their exact uses, order and exception state before transferring
    // the reads to the enclosing call. Borrowed calls retain their own proof.
    operands_.clear();
    std::size_t predicate_roots = 0;
    const auto used = inline_calls.used.size();
    if (!Prefix(begin, end, call, selected.branch, predicate_roots, false, argument, {}, read,
                {}, enclosing_operand, &inline_calls) || predicate_roots) {
      inline_calls.used.resize(used);
      return false;
    }
    auto& operands = selected.operands;
    const auto count = operands.size() + operands_.size();
    if (count > operands.capacity()) {
      Require(count <= graph_.ops.size());
      const auto capacity = std::max(count, std::min(graph_.ops.size(), operands.capacity() * 2));
      const auto previous = operands.capacity();
      operands.reserve(capacity);
    }
    operands.insert(operands.end(), operands_.begin(), operands_.end());
    return true;
  }
  void Ancestors(PhaseSelectionOperand& selected, PhaseCallReference reference, InlineReferences& inline_calls) {
    if (ancestor_checked_.empty()) ancestor_checked_.resize(graph_.ops.size());
    auto child_call = reference.call, child_callee = reference.callee;
    bool staged = selected.StagedCall() && plan_.exception_stage_domain == ExceptionStageDomain::kUniform;
    // The actual consumer chain fixes each ancestor relation. Memoize that
    // relation once; selected records only partition storage of its union,
    // never infer ordering from selection counts or a greedy shared suffix.
    for (;;) {
      if (ancestor_checked_[child_call.value]) break;
      ancestor_checked_[child_call.value] = 1;
      const auto placement = BeforeLogicalFusion(graph_, plan_, child_call.value);
      if (placement.kind != EvaluationKind::kInline || !placement.consumer) break;
      auto input = *placement.consumer;
      std::optional<PrefixOperand> enclosing_operand;
      auto parent = std::get_if<OpId>(&graph_.uses[input.value].owner);
      if (staged) {
        // An eager expression already owned by this argument can run after
        // the staged invocation, subject to its original catch and order.
        while (parent && !std::holds_alternative<ValueInvoke>(graph_.ops[parent->value].operation)) {
          if (ancestor_checked_[parent->value]) return;
          ancestor_checked_[parent->value] = 1;
          const auto& op = graph_.ops[parent->value];
          const auto shape = DescribeEvaluation(op.operation);
          const auto next = BeforeLogicalFusion(graph_, plan_, parent->value);
          if (!shape || !shape->expression || shape->inputs != InputEvaluation::kEager ||
              (shape->source != SourceEvaluation::kDirect && shape->source != SourceEvaluation::kPure) ||
              (EvaluationMayThrow(graph_, plan_, *parent) && !corridors_.SameCatch(*parent, child_call)) ||
              next.kind != EvaluationKind::kInline || !next.consumer) return;
          // The argument's eager owner still evaluates its earlier siblings
          // before entering the staged call, even if their value was saved.
          enclosing_operand = PrefixOperand{*parent, input};
          input = *next.consumer;
          parent = std::get_if<OpId>(&graph_.uses[input.value].owner);
        }
      }
      if (!parent || graph_.uses[input.value].role != OperandRole::kArgument) break;
      const auto& call = graph_.ops[parent->value];
      const auto* invoke = std::get_if<ValueInvoke>(&call.operation);
      if (!invoke) break;
      const bool plain = invoke->receiver != InvokeReceiver::kExplicit;
      const auto operand = ResolveEvaluationOperand(plan_, graph_.uses[call.first_use.value].operand);
      const auto* value = std::get_if<ValueId>(&operand);
      const auto* source = value ? std::get_if<OpResult>(&graph_.values[value->value].origin) : nullptr;
      if (!source || !source->commit || UniqueUse(*value) != call.first_use) break;
      const auto& property = graph_.ops[source->op.value];
      if ((plain ? !BindingRead(property.operation) : !MemberRead(property.operation)) ||
          BeforeLogicalFusion(graph_, plan_, source->op.value).kind != EvaluationKind::kRoot ||
          corridors_.NeedsLocalStage(source->op) || corridors_.NeedsLocalStage(*parent) ||
          !corridors_.SameCatch(child_call, *parent)) break;
      const bool single_stage = input == *placement.consumer && corridors_.SameCatch(source->op, *parent);
      if (!single_stage) {
        if (!staged) break;
        const auto& child = graph_.ops[child_call.value];
        const auto* result = child.result ? std::get_if<OpResult>(&graph_.values[child.result->value].origin) : nullptr;
        if (!result || !result->commit || !corridors_.SameCatch(source->op, child_callee) ||
            !ReferenceInterval(*result->commit, call.block, *parent, *parent, true)) break;
      }
      if (!AncestorPrefix(selected, *parent, input, source->op, *source->commit, child_callee,
                          enclosing_operand ? &*enclosing_operand : nullptr, inline_calls)) break;
      if (!single_stage) ++selected.staged_ancestors;
      staged &= !single_stage;
      if (selected.ancestors.size() == selected.ancestors.capacity()) {
        Require(selected.ancestors.size() < graph_.ops.size());
        const auto capacity = selected.ancestors.empty() ? 1 : std::min(graph_.ops.size(), selected.ancestors.size() * 2);
        selected.ancestors.reserve(capacity);
      }
      selected.ancestors.push_back({source->op, *parent});
      child_call = *parent; child_callee = source->op;
    }
  }
  // `(a || b) || c`: the inner selection's value is read only by the outer
  // selection's truth conversion, so it is that test's left operand.
  bool ChainedTest(const SelectionRegion& region, OpId consumer, const OperandUse* use = nullptr) {
    const auto& op = graph_.ops[consumer.value];
    const auto* unary = std::get_if<ValueUnary>(&op.operation);
    const bool truth = unary && (unary->op == UnaryOperator::kToBoolean || unary->op == UnaryOperator::kLogicalNot) && Pure(op);
    // A nullish test reading the value itself (`??`, `?.`).
    if (!truth && !(use && std::holds_alternative<ValueBinary>(op.operation) && Test(consumer, *use))) return false;
    const auto placement = BeforeLogicalFusion(graph_, plan_, consumer.value);
    if (placement.kind != EvaluationKind::kInline || !placement.consumer) return false;
    const auto* branch = std::get_if<OpId>(&graph_.uses[placement.consumer->value].owner);
    return branch && *branch != region.branch && std::holds_alternative<ValueBranch>(graph_.ops[branch->value].operation) &&
        IsSelectionBranch(*branch);
  }
  // Diagnostics only; no caller's decision depends on what is recorded here.
  bool Refuse(OpId consumer, CallRouteGate gate, std::optional<OpId> at = {}) {
    if (!refusals_) return false;
    constexpr auto word_bits = std::numeric_limits<std::uint32_t>::digits;
    if (noted_refusals_.empty()) {
      const auto words = (graph_.ops.size() - 1) / word_bits + 1;
      noted_refusals_.resize(words);
    }
    auto& seen = noted_refusals_[consumer.value / word_bits];
    const auto mask = std::uint32_t{1} << (consumer.value % word_bits);
    if (seen & mask) return false;
    auto& rows = *refusals_;
    if (rows.size() == rows.capacity()) {
      const auto previous = rows.capacity();
      RequireTree(GrowSyntax(rows, 1), TreeStructureError::kResourceLimit);
    }
    rows.push_back({consumer, {gate, at,
        at ? std::optional{BeforeLogicalFusion(graph_, plan_, at->value).kind} : std::nullopt}});
    seen |= mask;
    return false;
  }
  // Find the sole original occurrence of a saved root. The consuming
  // expression still proves placement, order and exception correspondence.
  std::optional<UseId> SavedUse(OpId id, bool checked) {
    const auto& op = graph_.ops[id.value];
    const auto placement = BeforeLogicalFusion(graph_, plan_, id.value);
    if (placement.kind != EvaluationKind::kRoot || (!checked && placement.temporary != TemporaryReason::kCrossRegionValue) ||
        !op.result || corridors_.NeedsLocalStage(id)) return {};
    auto input = UniqueUse(*op.result);
    // The shared census excludes the verified guard dependency. The prefix
    // or suffix still visits the guard and proves its original throw state.
    if (std::holds_alternative<ValueModuleRead>(op.operation) || GuardedInput(plan_, id))
      input = corridors_.UniqueUse(*op.result);
    return input;
  }
  std::optional<UseId> ArgumentOccurrence(std::optional<UseId> input, std::optional<OpId> eager_consumer) const {
    if (!input) return {};
    const auto& use = graph_.uses[input->value];
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (!owner) return {};
    const auto& consumer = graph_.ops[owner->value];
    if (std::holds_alternative<ValueInvoke>(consumer.operation))
      return use.role == OperandRole::kArgument ? input : std::nullopt;
    if (eager_consumer != *owner || !PhaseCorridors::ConsumesOperands(consumer.operation)) return {};
    const auto shape = DescribeEvaluation(consumer.operation);
    return shape && !shape->NeedsSnapshot(plan_, *owner, use.role) &&
        !PredicateSnapshot(graph_, consumer, use.operand) ? input : std::nullopt;
  }
  std::optional<UseId> SavedArgument(OpId id, bool checked, std::optional<OpId> eager_consumer = {}) {
    return ArgumentOccurrence(SavedUse(id, checked), eager_consumer);
  }
  std::optional<UseId> EarlierOperand(OpId id, OpId call, std::optional<UseId> limit, bool checked = false,
      std::optional<OpId> dispatch = {}, bool eager_siblings = false) {
    if (!limit || operands_.size() >= graph_.ops.size()) return {};
    const auto argument = SavedArgument(id, checked, eager_siblings ? std::optional{call} : std::nullopt);
    if (!argument || *argument >= *limit || graph_.uses[argument->value].owner != decltype(OperandUse::owner){call})
      return {};
    return graph_.ops[id.value].exceptional == ExceptionalCompletion::kMayThrow &&
        !corridors_.SameCatch(id, dispatch.value_or(call)) ? std::nullopt : argument;
  }
  static std::pair<OpId, UseId> ArgumentStart(const PhaseArgumentOperand* argument) {
    return {*argument->first, argument->argument};
  }
  struct ComposedArgument { const PhaseArgumentOperand* operand; WorkBlockId commit; };
  std::optional<ComposedArgument> EarlierComposition(OpId first, OpId call, UseId limit,
      OpId dispatch, WorkBlockId end, bool eager_siblings) {
    const auto& consumer = graph_.ops[call.value];
    const auto entry = std::ranges::lower_bound(earlier_arguments_, std::pair{first, consumer.first_use},
        [&](const auto& row, const auto& key) { return row < key; }, ArgumentStart);
    for (auto match = entry; match != earlier_arguments_.end() && (*match)->first == first &&
        (*match)->argument < limit; ++match) {
      const auto& argument = **match;
      if (EarlierOperand(argument.producer, call, limit, true, dispatch, eager_siblings) != argument.argument)
        continue;
      const auto& producer = graph_.ops[argument.producer.value];
      if (!producer.result || !ValueAvailableAt(graph_, Availability(), *producer.result, end, 0)) continue;
      const auto& boundary = graph_.ops[first.value];
      if (ValueAvailableAt(graph_, Availability(), *producer.result, boundary.block, boundary.order)) continue;
      const auto& result = std::get<OpResult>(graph_.values[producer.result->value].origin);
      if (result.commit) return ComposedArgument{&argument, *result.commit};
    }
    return {};
  }
  // Attribute a raw update to its already-proved source evaluation when
  // that evaluation is inline. The corridor still visits the update and
  // checks its exception dispatch at the original site.
  OpId InlineEvaluationSite(OpId id) const {
    return InlinePostfixOwner(graph_, plan_, id).value_or(id);
  }
  OpId LaterOperandSite(OpId id) const {
    if (const auto read = corridors_.ModuleGuardRead(id)) return *read;
    return GuardedInput(plan_, id) ? id : GuardedPeer(plan_, id).value_or(InlineEvaluationSite(id));
  }

  struct CompletedCall { OpId call; WorkBlockId commit; EvaluationKind placement; };
  struct EagerSuffix {
    OpId producer;
    UseId input, ordered;
    OpId consumer;
    bool reference_argument;
    std::size_t events = 0;
    std::optional<std::size_t> group;
  };
  EagerSuffix* Suffix(OpId producer) {
    const auto suffix = std::lower_bound(eager_suffixes_.begin(), eager_suffixes_.end(), producer,
        [&](const EagerSuffix& item, OpId wanted) { return item.producer < wanted; });
    return suffix != eager_suffixes_.end() && suffix->producer == producer ? &*suffix : nullptr;
  }
  void IndexEagerSuffixes(std::span<const OperandSelection> operands) {
    struct Boundary { OpId consumer; UseId input; bool reference_argument; };
    std::vector<Boundary> boundaries;
    // Siblings have already been ordered by consumer and use. Only eager
    // groups need a suffix, beginning after their final selected operand.
    for (std::size_t first = 0; first < operands.size();) {
      const auto consumer = operands[first].consumer;
      auto end = first;
      bool eager = false;
      while (end < operands.size() && operands[end].consumer == consumer) {
        eager |= operands[end++].eager;
      }
      bool reference_argument = false;
      if (plan_.phase_prefix_domain == PhasePrefixDomain::kSelection &&
          plan_.receiver_uses == ReceiverUses::kMemberReference &&
          !EvaluationMayThrow(graph_, plan_, consumer)) {
        // A pure eager expression can be saved as one earlier argument. Its
        // remaining inputs must stay inside that expression, before the next
        // argument, when the enclosing Reference consumes it.
        if (const auto input = SavedArgument(consumer, true)) {
          const auto call = std::get<OpId>(graph_.uses[input->value].owner);
          reference_argument = NeedsMemberReference(graph_, plan_, call) &&
              ReferenceArguments::PendingProperty(graph_, plan_, call).has_value();
        }
      }
      if (eager || reference_argument) {
        boundaries.push_back({consumer, operands[end - 1].input, reference_argument});
      }
      first = end;
    }
    if (boundaries.empty()) return;
    const auto boundary_for = [&](OpId consumer, UseId input) -> const Boundary* {
      const auto at = std::lower_bound(boundaries.begin(), boundaries.end(), consumer,
          [&](const Boundary& item, OpId wanted) { return item.consumer < wanted; });
      return at != boundaries.end() && at->consumer == consumer && input > at->input ? &*at : nullptr;
    };
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      const OpId id{static_cast<std::uint32_t>(i)};
      const bool guarded = GuardedInput(plan_, id) && plan_.exception_stage_domain == ExceptionStageDomain::kUniform;
      const auto observed = SavedUse(id, guarded);
      if (!observed) continue;
      const auto input = *observed;
      const auto& occurrence = graph_.uses[input.value];
      const auto* consumer = std::get_if<OpId>(&occurrence.owner);
      if (!consumer) continue;
      const auto& owner = graph_.ops[consumer->value];
      const auto* boundary = boundary_for(*consumer, input);
      auto ordered = input;
      if (!boundary && guarded && std::holds_alternative<ValueNamedRead>(owner.operation)) {
        // In (test ? a : b) == capture.key the getter already occupies
        // the later operand. Keep the checked capture at its sole use in
        // the getter, while ordering both original sites at that operand.
        const auto place = BeforeLogicalFusion(graph_, plan_, consumer->value);
        if (place.kind != EvaluationKind::kInline || !place.consumer) continue;
        const auto* outer = std::get_if<OpId>(&graph_.uses[place.consumer->value].owner);
        if (!outer) continue;
        ordered = *place.consumer;
        boundary = boundary_for(*outer, ordered);
        if (!boundary || boundary->reference_argument) continue;
      } else if (!boundary || (guarded && !SavedUse(id, false))) continue;
      const auto shape = DescribeEvaluation(owner.operation);
      if (!shape || shape->inputs != InputEvaluation::kEager || shape->NeedsSnapshot(plan_, *consumer, occurrence.role) ||
          PredicateSnapshot(graph_, owner, occurrence.operand) || !corridors_.FuseSemantics(id, *consumer, input)) continue;
      eager_suffixes_.push_back({id, input, ordered, boundary->consumer, boundary->reference_argument});
    }
    if (eager_suffixes_.empty()) return;
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      const auto& op = graph_.ops[i];
      const auto site = LaterOperandSite(OpId{static_cast<std::uint32_t>(i)});
      if (op.life == ValueLife::kLive && !Pure(op))
        if (auto* suffix = Suffix(roots_[site.value])) ++suffix->events;
    }
  }
  struct EarlierSelectionStep {
    OpId root, argument;
    std::optional<WorkBlockId> join;
  };
  struct EarlierLink {
    enum class State : std::uint8_t { kUnseen, kActive, kResolved };
    std::optional<UseId> input;
    std::optional<OpId> argument;
    State state = State::kUnseen;
    bool published_by_argument = false;
  };
  // Both an eager sibling and its enclosing argument can cross the same
  // selection. Keep both corridor proofs through dependency closure, then
  // publish the exact use once with the surviving argument interval.
  void PublishArgumentOccurrences(std::span<PhaseSelectionOperand> selected) {
    if (earlier_links_.empty()) return;
    for (const auto& row : selected) {
      for (const auto& operand : row.operands) {
        earlier_links_[operand.producer.value].published_by_argument = false;
      }
    }
    for (const auto& row : selected) {
      std::optional<OpId> argument;
      for (auto it = row.operands.rbegin(); it != row.operands.rend(); ++it) {
        auto& link = earlier_links_[it->producer.value];
        if (it->composed_prefix) {
          argument = it->producer;
        } else if (argument && link.argument == argument && link.input == it->argument) {
          if (graph_.uses[it->argument.value].owner != decltype(OperandUse::owner){row.Consumer()})
            link.published_by_argument = true;
        } else {
          argument.reset();
        }
      }
    }
    for (auto& row : selected) {
      std::erase_if(row.operands, [&](const PhaseArgumentOperand& operand) {
        const auto& link = earlier_links_[operand.producer.value];
        return link.published_by_argument && link.input == operand.argument &&
            link.argument == row.execution && !operand.composed_prefix && !operand.first &&
            graph_.uses[operand.argument.value].owner == decltype(OperandUse::owner){row.Consumer()};
      });
    }
  }
  std::optional<UseId> SavedEagerInput(OpId root, bool checked) {
    const auto input = SavedUse(root, checked);
    if (!input) return {};
    const auto& use = graph_.uses[input->value];
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (!owner) return {};
    // A plain callee is evaluated before its arguments. Follow its sole
    // eager use to the completed argument. Member calls still require the
    // separate Reference proof that pairs the lookup with its receiver.
    if (const auto* call = std::get_if<ValueInvoke>(&graph_.ops[owner->value].operation)) {
      if (use.role != OperandRole::kCallee || call->receiver != InvokeReceiver::kUndefined) return {};
    }
    const auto& consumer = graph_.ops[owner->value];
    const auto shape = DescribeEvaluation(consumer.operation);
    if (!shape || shape->inputs != InputEvaluation::kEager || shape->NeedsSnapshot(plan_, *owner, use.role) ||
        use.role == OperandRole::kReceiver || PredicateSnapshot(graph_, consumer, use.operand) ||
        !corridors_.FuseSemantics(root, *owner, *input)) return {};
    return input;
  }
  // Follow the existing sole-use and inline-root indexes to an exact
  // argument. Resolve each saved-root link once, including failed routes.
  // These links propose placement; the original interval and composition
  // replay still check execution order and catch state.
  std::optional<OpId> EarlierArgumentRoot(OpId root) {
    const auto argument_root = [&](OpId id) {
      if (SavedArgument(id, true)) return true;
      const bool uniform = plan_.exception_stage_domain == ExceptionStageDomain::kUniform;
      if (!uniform && plan_.phase_prefix_domain != PhasePrefixDomain::kSelection) return false;
      const auto use = SavedEagerInput(id, true);
      if (!use) return false;
      const auto consumer = std::get<OpId>(graph_.uses[use->value].owner);
      const auto execution = roots_[consumer.value];
      // A nested member call owns its argument even when its result is
      // inline at a later execution root. Index the same occurrence as
      // CallPrefix. The prefix walk still checks each stage and catch.
      return (uniform && EnclosingArgument(consumer, execution)) ||
          PendingReferenceArgument(consumer, execution);
    };
    if (argument_root(root)) return root;
    if (earlier_links_.empty()) {
      if (!SavedEagerInput(root, true)) return {};
      earlier_links_.resize(graph_.ops.size());
    }
    const auto next = [&](UseId input) {
      return roots_[std::get<OpId>(graph_.uses[input.value].owner).value];
    };
    auto at = root;
    std::optional<OpId> argument;
    for (;;) {
      auto& link = earlier_links_[at.value];
      if (link.state != EarlierLink::State::kUnseen) {
        argument = link.argument;
        break;
      }
      if (argument_root(at)) {
        argument = at;
        link.argument = argument;
        link.state = EarlierLink::State::kResolved;
        break;
      }
      link.input = SavedEagerInput(at, true);
      if (!link.input) {
        link.state = EarlierLink::State::kResolved;
        break;
      }
      link.state = EarlierLink::State::kActive;
      at = next(*link.input);
    }
    at = root;
    while (earlier_links_[at.value].state == EarlierLink::State::kActive) {
      auto& link = earlier_links_[at.value];
      link.argument = argument;
      link.state = EarlierLink::State::kResolved;
      at = next(*link.input);
    }
    return argument;
  }
  void IndexLaterReference(PhaseCallReference reference, OpId execution, std::size_t group, LaterSelections& later) {
    auto input = argument_inputs_[reference.call.value];
    if (!input && execution == reference.call) input = SavedArgument(reference.call, true);
    if (!input) return;
    const auto binding = later.Bind(group, *input, reference.call);
    later.Record(reference.callee, binding, LaterSelections::Kind::kReference);
  }
  std::optional<LaterArgumentSlot> IndexLaterSelection(OpId consumer, std::size_t group,
      std::span<const PhaseSelectionOperand> selected, bool eager_arguments, LaterSelections& later) {
    const auto root = roots_[consumer.value];
    auto argument = argument_inputs_[consumer.value];
    std::optional<UseId> saved;
    if (!argument) {
      const auto occurrence = SavedUse(root, false);
      std::optional<OpId> eager_consumer;
      if (eager_arguments && occurrence && graph_.uses[occurrence->value].role == OperandRole::kArgument) {
        if (const auto* owner = std::get_if<OpId>(&graph_.uses[occurrence->value].owner)) eager_consumer = *owner;
      }
      saved = ArgumentOccurrence(occurrence, eager_consumer);
      argument = saved;
    }
    if (!argument && eager_arguments) {
      const auto placement = BeforeLogicalFusion(graph_, plan_, consumer.value);
      if (placement.kind == EvaluationKind::kInline) argument = placement.consumer;
    }
    if (!argument) return {};
    const auto binding = later.Bind(group, *argument, consumer);
    if (saved) later.Save(root, *saved);
    RecordLaterSelection(binding, selected, later);
    return binding;
  }
  void RecordLaterSelection(LaterArgumentSlot binding, std::span<const PhaseSelectionOperand> selected,
      LaterSelections& later) {
    // Predicate operands retain the exact argument and proof dependencies
    // of their enclosing selection. Branches in an arm are crossed by the
    // already checked outer decision, so they need no separate claim.
    for (const auto& selection : selected) {
      if (std::holds_alternative<PhaseSelectionArm>(selection.owner)) continue;
      later.Record(selection.branch, binding, LaterSelections::Kind::kDecision);
      for (const auto prefix : selection.prefix) {
        later.Record(prefix, binding, LaterSelections::Kind::kPrefix);
      }
    }
  }
  void IndexEarlierSelection(OpId root, std::size_t group,
      std::span<const PhaseSelectionOperand> selected,
      const SelectionScopeIndex& region_index) {
    const auto argument = EarlierArgumentRoot(root);
    if (!argument) return;
    if (earlier_steps_.empty()) {
      earlier_steps_.resize(graph_.ops.size());
      earlier_groups_.resize(graph_.ops.size());
      earlier_next_.resize(regions_.size());
    }
    earlier_next_[group] = earlier_groups_[root.value];
    earlier_groups_[root.value] = group;
    // These predicates and arms have their own selection proof. The caller
    // still has to reach the unique, complete argument and preserve its order.
    const auto record = [&](OpId step, std::optional<WorkBlockId> join = {}) {
      Require(!earlier_steps_[step.value] || earlier_steps_[step.value]->root == root);
      earlier_steps_[step.value] = EarlierSelectionStep{root, *argument, join};
    };
    for (const auto& selection : selected) {
      if (std::holds_alternative<PhaseSelectionArm>(selection.owner)) continue;
      record(selection.branch, regions_[region_index.At(selection.branch)].join);
      if (selection.transport) record(*selection.transport);
      for (const auto prefix : selection.prefix) record(prefix);
      for (const auto& operand : selection.operands) {
        const auto* suffix = Suffix(operand.producer);
        if (suffix && suffix->reference_argument && suffix->consumer == root && suffix->input == operand.argument)
          record(suffix->producer);
      }
    }
  }
  struct LiteralPrefix {
    enum class Owner { kEarlierOperand, kPrefixRoot };
    OpId allocation, root;
    UseId input;
    OpId last;
    std::size_t remaining_events;
    Owner owner;
    std::span<const OpId> staged_fields = {};
    bool Staged() const { return !staged_fields.empty(); }
  };
  void IndexLiteralArguments() {
    if (!literal_arguments_ && plan_.literals &&
        (!plan_.literals->objects.empty() || ArrayInitializations(plan_))) {
      literal_arguments_ = IndexLiteralReferences(graph_, plan_, &literal_members_,
          LiteralReferenceDomain::kNativeExpressions);
    }
  }
  std::optional<LiteralPrefix> StagedLiteralArgument(OpId allocation, OpId call, UseId limit) {
    if (!plan_.literals || RetainedLiteralAllocation(plan_, allocation)) return {};
    const auto& objects = plan_.literals->objects;
    const auto object = std::ranges::lower_bound(objects, allocation, {}, &ObjectInit::allocation);
    if (object == objects.end() || object->allocation != allocation ||
        object->form != LiteralForm::kStatements || !object->count) return {};
    const auto fields = std::span(plan_.literals->definitions).subspan(object->first, object->count);
    const auto value = graph_.ops[allocation.value].result;
    if (!value) return {};

    // Each published definition has exactly one base observation of this
    // allocation. Count those together with the invocation's exact argument
    // in the existing canonical use list. A second external observation
    // would make a source literal at the argument duplicate the allocation.
    std::size_t bases = 0;
    std::optional<UseId> argument;
    for (auto use = FirstUse(*value); use; use = NextUse(*use)) {
      const auto& occurrence = graph_.uses[use->value];
      const auto* owner = std::get_if<OpId>(&occurrence.owner);
      if (!owner) return {};
      if (occurrence.role == OperandRole::kBase && graph_.ops[owner->value].first_use == use &&
          IsStagedLiteral(&*plan_.literals, *owner)) {
        if (++bases > fields.size()) return {};
        continue;
      }
      if (argument || *owner != call || occurrence.role != OperandRole::kArgument || *use >= limit)
        return {};
      argument = use;
    }
    if (!argument || bases != fields.size()) return {};
    return LiteralPrefix{allocation, allocation, *argument, fields.back(), 0,
        LiteralPrefix::Owner::kEarlierOperand, fields};
  }
  void DeferStagedArgument(OpId field, OpId call, UseId limit) {
    if (!staged_arguments_ || !IsStagedLiteral(plan_.literals ? &*plan_.literals : nullptr, field)) return;
    const auto& op = graph_.ops[field.value];
    if (!op.use_count || graph_.uses[op.first_use.value].role != OperandRole::kBase) return;
    const auto allocation = EvaluationProducer(graph_, plan_, op.first_use);
    if (!allocation || (!plan_.logical_objects.empty() && plan_.logical_objects[allocation->value])) return;
    const auto literal = StagedLiteralArgument(*allocation, call, limit);
    if (!literal) return;
    auto& rows = *staged_arguments_;
    if (rows.size() == rows.capacity()) {
      RequireTree(GrowSyntax(rows, 1), TreeStructureError::kResourceLimit);
    }
    rows.push_back({*allocation, literal->last, literal->input});
  }
  std::optional<LiteralPrefix> LiteralPrefixAt(OpId allocation, OpId call, UseId limit, EvaluationKind kind) {
    IndexLiteralArguments();
    if (!literal_arguments_ || literal_arguments_->empty() || !(*literal_arguments_)[allocation.value]) {
      // The staged object's existing proof already owns its field sequence.
      // The caller will replay that sequence and its original throw sites.
      if (kind == EvaluationKind::kRoot && !plan_.logical_objects.empty() &&
          plan_.logical_objects[allocation.value]) {
        const auto staged = StagedLiteralArgument(allocation, call, limit);
        if (staged && staged->last == plan_.logical_objects[allocation.value]) return staged;
      }
      return {};
    }
    const auto& literal = (*literal_arguments_)[allocation.value];
    if (!literal->input || !literal->ordered_events) return {};
    auto root = allocation;
    auto owner = LiteralPrefix::Owner::kEarlierOperand;
    if (kind == EvaluationKind::kInline) {
      // The exact inline use can feed an earlier operand or a prefix root.
      // Walk the native literal's events before continuing to that root.
      if (BeforeLogicalFusion(graph_, plan_, allocation.value).consumer != literal->input) return {};
      root = roots_[allocation.value];
      if (!EarlierOperand(root, call, limit, true)) {
        if (root == allocation || BeforeLogicalFusion(graph_, plan_, root.value).kind != EvaluationKind::kRoot)
          return {};
        owner = LiteralPrefix::Owner::kPrefixRoot;
      }
    } else {
      const auto& occurrence = graph_.uses[literal->input->value];
      if (occurrence.owner != decltype(OperandUse::owner){call} ||
          occurrence.role != OperandRole::kArgument || *literal->input >= limit) return {};
    }
    return LiteralPrefix{allocation, root, *literal->input, literal->last, *literal->ordered_events, owner};
  }
  struct FieldArgument { UseId input; WorkBlockId commit; };
  const FieldArgument* CompletedFieldArgument(OpId first) {
    if (plan_.literal_fields.objects.empty() || plan_.logical_objects.empty()) return nullptr;
    if (field_arguments_.empty()) {
      Require(plan_.logical_objects.size() == graph_.ops.size());
      field_arguments_.resize(graph_.ops.size());
      // The forest checks every internal field, selection and catch state.
      // Index just its normal exit; the caller's corridor still proves entry,
      // argument order and continuation to the invocation.
      for (const auto& field : plan_.literal_fields.objects) {
        Require(field.allocation.value < graph_.ops.size() && field.last.value < graph_.ops.size() &&
            field.argument.value < graph_.uses.size());
        if (plan_.logical_objects[field.allocation.value] != field.last) continue;
        const auto& tail = graph_.ops[field.last.value];
        const auto& block = graph_.blocks[tail.block.value];
        const auto& phase = graph_.phases[tail.block.value];
        if (phase.phase != ExceptionPhase::kBefore || phase.operation != field.last) continue;
        for (std::uint32_t n = 0; n < block.edge_count; ++n) {
          const EdgeId edge{block.first_edge.value + n};
          const auto& successor = graph_.edges[edge.value];
          if (successor.kind == FlowEdgeKind::kException || copied_[edge.value]) continue;
          const auto& commit = graph_.phases[successor.target.value];
          if (commit.phase != ExceptionPhase::kCommit || commit.operation != field.last) continue;
          Require(!field_arguments_[field.allocation.value]);
          field_arguments_[field.allocation.value] = FieldArgument{field.argument, successor.target};
        }
      }
    }
    const auto& argument = field_arguments_[first.value];
    return argument ? &*argument : nullptr;
  }
  std::optional<OpId> CompletedReference(OpId callee) const {
    if (completed_operands_.empty() || !completed_operands_[callee.value].input) return {};
    const auto& input = graph_.uses[completed_operands_[callee.value].input->value];
    if (input.role != OperandRole::kCallee) return {};
    return std::get<OpId>(input.owner);
  }
  OpId InlinePrefixOwner(OpId site) const {
    const auto root = roots_[site.value];
    if (const auto call = CompletedReference(root)) return roots_[call->value];
    return root;
  }
  bool DischargedCellGuard(OpId id) const {
    return plan_.operations[id.value].kind == EvaluationKind::kCellGuard && plan_.cells &&
        IsInitializedCellGuard(graph_, *plan_.cells, id);
  }
  std::optional<CompletedCall> ReferenceCommit(OpId callee, OpId outer, WorkBlockId end,
      std::optional<EvaluationKind> expected,
      std::span<const std::optional<std::size_t>> pending = {}, std::optional<OpId> saved_call = {},
      std::optional<OpId> dispatch = {}) {
    auto completed = CompletedReference(callee);
    if (!completed) completed = saved_call;
    if (!completed && !pending.empty()) {
      // The group is only a dependency candidate until its own prefix check
      // publishes this same callee use. Reuse the original availability and
      // catch checks below to walk past its inline call on that premise.
      const auto result = graph_.ops[callee.value].result;
      const auto input = result ? UniqueUse(*result) : std::nullopt;
      if (input) {
        const auto& use = graph_.uses[input->value];
        const auto* call = std::get_if<OpId>(&use.owner);
        if (call && use.role == OperandRole::kCallee && pending[call->value] &&
            BeforeLogicalFusion(graph_, plan_, call->value).kind == expected.value_or(EvaluationKind::kInline))
          completed = *call;
      }
    }
    if (!completed) return {};
    const auto call = *completed;
    const auto& inner = graph_.ops[call.value];
    const auto& entry = graph_.phases[graph_.ops[callee.value].block.value];
    const auto placement = BeforeLogicalFusion(graph_, plan_, call.value).kind;
    // Replay consults the original placement even when a published argument
    // already owns the result. The inner call must have completed on every
    // normal route to the enclosing consumer.
    if (call == outer || entry.phase != ExceptionPhase::kBefore || entry.operation != callee ||
        (expected ? placement != *expected : placement != EvaluationKind::kRoot && placement != EvaluationKind::kInline) ||
        !inner.result || corridors_.NeedsLocalStage(call) || !corridors_.SameCatch(call, dispatch.value_or(outer))) return {};
    const auto& result = std::get<OpResult>(graph_.values[inner.result->value].origin);
    if (!result.commit || !ValueAvailableAt(graph_, Availability(), *inner.result, end, 0) ||
        ValueAvailableAt(graph_, Availability(), *inner.result, graph_.ops[callee.value].block,
            graph_.ops[callee.value].order)) return {};
    // The nested reference and selected arguments have their own complete
    // route. The caller must keep the result in its original evaluation slot.
    return CompletedCall{call, *result.commit, placement};
  }
  bool Prefix(WorkBlockId at, WorkBlockId end, OpId call, OpId branch, std::size_t& count, bool join_entry = false,
      std::optional<UseId> limit = {}, std::optional<UseId> previous_input = {},
      std::optional<OpId> exception_owner = {}, std::optional<std::size_t> sibling_predicates = {},
      const PrefixOperand* staged_operand = nullptr, InlineReferences* inline_calls = nullptr,
      std::optional<OpId> arm_root = {}, std::optional<OpId> entering_reference = {}) {
    const auto dispatch = exception_owner.value_or(call);
    // Use IDs are ordered within an individual consumer. Siblings in the
    // selected operation occupy the enclosing argument's position first.
    using OperandPosition = std::tuple<UseId, std::size_t, UseId>;
    constexpr auto kInnermost = std::numeric_limits<std::size_t>::max();
    const auto position = [&](UseId input, std::optional<std::size_t> depth = {}) -> OperandPosition {
      if (depth) {
        Require(limit.has_value());
        return {*limit, kInnermost - *depth, input};
      }
      if (arm_root || (staged_operand && graph_.uses[input.value].owner == decltype(OperandUse::owner){staged_operand->consumer})) {
        Require(limit.has_value());
        return {*limit, kInnermost, input};
      }
      return {input, 0, UseId{}};
    };
    auto last = previous_input ? std::optional{position(*previous_input)} : std::nullopt;
    bool chain_entry = false;
    bool ordered = true, checked_operand = false, predicate_started = false;
    bool composed_prefix = false;
    std::optional<LiteralPrefix> literal;
    std::optional<OpId> prefix_guard;
    std::optional<OpId> earlier_result, earlier_argument;
    const MemberUpdate* earlier_update = nullptr;
    std::optional<OpId> chained_consumer;
    std::optional<OpId> saved_root, inline_root;
    InlineOccurrences literal_occurrences;
    std::optional<UseId> literal_argument;
    const auto saved_roots = plan_.result_saved && plan_.result_saved->selection_prefixes
        ? std::span<const OpId>{plan_.result_saved->composition.roots} : std::span<const OpId>{};
    const bool has_composed_roots = !saved_roots.empty() || !plan_.phase_compositions.empty() ||
        !plan_.checked_compositions.empty();
    const auto composed_root = [&](OpId root) {
      if (std::binary_search(saved_roots.begin(), saved_roots.end(), root)) return true;
      if (plan_.phase_compositions.empty() && plan_.checked_compositions.empty()) return false;
      const auto property = MemberProperty(graph_, plan_, root);
      if (!property || !MemberReferenceInline(graph_, plan_, root, *property)) return false;
      return std::ranges::binary_search(plan_.phase_compositions, root) ||
          std::ranges::binary_search(plan_.checked_compositions, root);
    };
    const auto record = [&](OpId id, UseId input, bool checked, bool composed = false,
                            std::optional<OpId> first = {}, std::optional<std::size_t> depth = {}) {
      // The original corridor must visit complete earlier operands in source
      // order, before the first event owned by this selection's predicate.
      const auto current = position(input, depth);
      ordered &= (!last || *last < current) && !predicate_started && count == 0;
      last = current;
      checked_operand |= checked;
      AppendOperand({id, input, composed, first});
    };
    const auto add_prefix = [&](OpId id) {
      if (sibling_predicates) {
        if (count >= *sibling_predicates || prefix_[count] != id) return false;
      } else {
        if (count >= graph_.ops.size()) return false;
        StorePrefix(count, id);
      }
      ++count;
      return true;
    };
    const auto earlier = [&](OpId id, bool checked) {
      const auto outer = EarlierOperand(id, call, limit, checked, dispatch, sibling_predicates.has_value());
      if (outer || !staged_operand) return outer;
      return EarlierOperand(id, staged_operand->consumer, staged_operand->input, checked, dispatch, true);
    };
    // Earlier siblings execute from the outermost eager consumer inward.
    // Stop at the exact call argument or at the owning phi input of this
    // arm. Never extend an eager interval across the enclosing decision.
    struct EagerBoundary { UseId input; std::size_t depth; };
    std::optional<std::map<OpId, EagerBoundary>> eager_boundaries;
    const auto earlier_sibling = [&](OpId producer) -> std::optional<EagerBoundary> {
      if ((!staged_operand && !arm_root) || !limit || predicate_started || count || earlier_argument || earlier_result)
        return {};
      const auto input = SavedEagerInput(producer, false);
      if (!input) return {};
      const auto consumer = std::get<OpId>(graph_.uses[input->value].owner);
      if (!eager_boundaries) {
        auto& boundaries = eager_boundaries.emplace();
        auto current = arm_root ? call : staged_operand->consumer;
        const auto boundary_root = arm_root.value_or(call);
        bool complete = false;
        for (std::size_t depth = 1; current != boundary_root; ++depth) {
          const auto placement = BeforeLogicalFusion(graph_, plan_, current.value);
          if (placement.kind != EvaluationKind::kInline || !placement.consumer) break;
          const auto& use = graph_.uses[placement.consumer->value];
          const auto* owner = std::get_if<OpId>(&use.owner);
          if (!owner) break;
          if (!arm_root && *owner == call) {
            complete = placement.consumer == limit;
            break;
          }
          const auto& operation = graph_.ops[owner->value].operation;
          const auto shape = DescribeEvaluation(operation);
          if (std::holds_alternative<ValueInvoke>(operation) || !shape || shape->inputs != InputEvaluation::kEager ||
              shape->NeedsSnapshot(plan_, *owner, use.role) ||
              !boundaries.emplace(*owner, EagerBoundary{*placement.consumer, depth}).second) break;
          current = *owner;
        }
        if (arm_root) complete = current == boundary_root;
        if (!complete) boundaries.clear();
      }
      const auto boundary = eager_boundaries->find(consumer);
      if (boundary == eager_boundaries->end() || *input >= boundary->second.input) return {};
      return EagerBoundary{*input, boundary->second.depth};
    };
    const auto earlier_step = [&](OpId id) -> const EarlierSelectionStep* {
      if (earlier_steps_.empty() || !earlier_steps_[id.value]) return nullptr;
      const auto& step = *earlier_steps_[id.value];
      return earlier(step.argument, true) ? &step : nullptr;
    };
    const auto begin_earlier_selection = [&](OpId id, const EarlierSelectionStep& step) {
      if ((earlier_result && *earlier_result != step.root) ||
          (earlier_argument && *earlier_argument != step.argument) || corridors_.NeedsLocalStage(id) ||
          (EvaluationMayThrow(graph_, plan_, id) && !corridors_.SameCatch(id, dispatch))) return false;
      earlier_result = step.root;
      earlier_argument = step.argument;
      return true;
    };
    // Keep a proved evaluation in the exact earlier operand that consumes
    // it, including a nested Reference reached through its Commit.
    const auto compose_earlier_operand = [&](OpId producer) {
      if (!limit || predicate_started || count || prefix_guard || earlier_result) return false;
      const auto argument = EarlierArgumentRoot(producer);
      if (!argument || *argument == producer || (earlier_argument && earlier_argument != argument) ||
          !earlier(*argument, true)) return false;
      const auto input = earlier_links_[producer.value].input;
      if (!input || operands_.size() >= graph_.ops.size()) return false;
      AppendOperand({producer, *input});
      earlier_argument = argument;
      composed_prefix = true;
      return true;
    };
    const auto checked_root = [&](OpId id) {
      return std::binary_search(plan_.checked_compositions.begin(), plan_.checked_compositions.end(), id);
    };
    for (std::size_t visited = 0; visited < graph_.blocks.size(); ++visited) {
      if (at == end) return (!literal && !prefix_guard && !earlier_result && !earlier_argument && !earlier_update && !saved_root && !inline_root &&
          !literal_argument && (!checked_operand || ordered) &&
          (!sibling_predicates || (*sibling_predicates == count && ordered))) ||
          Refuse(call, CallRouteGate::kPrefixEvent);
      if ((incoming_[at.value] != 1 && !(join_entry && visited == 0) && !chain_entry) || graph_.phases[at.value].phase == ExceptionPhase::kCatch) return Refuse(call, CallRouteGate::kPrefixEntry);
      chain_entry = false;
      const auto& block = graph_.blocks[at.value];
      std::optional<WorkBlockId> chained, completed_argument;
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        const OpId id{block.first_op.value + i}; const auto& op = graph_.ops[id.value];
        if (op.life != ValueLife::kLive) continue;
        // The original guard remains anchored, but an initialized cell
        // supplies no event that could split a checked operand interval.
        if (DischargedCellGuard(id)) {
          if (corridors_.NeedsLocalStage(id)) return Refuse(call, CallRouteGate::kPrefixLocalStage, id);
          continue;
        }
        if (!earlier_arguments_.empty() && limit && ordered && !predicate_started && !count &&
            !literal && !earlier_result && !earlier_argument && !prefix_guard && !saved_root && !inline_root) {
          // Composition checked every event through the producer's Commit.
          // Consume that interval only at its exact earlier argument occurrence.
          auto argument = EarlierComposition(id, call, *limit, dispatch, end, sibling_predicates.has_value());
          if (!argument && staged_operand)
            argument = EarlierComposition(id, staged_operand->consumer, staged_operand->input, dispatch, end, true);
          if (argument) {
            record(argument->operand->producer, argument->operand->argument, true, true, id);
            completed_argument = argument->commit;
            break;
          }
        }
        const auto site = InlineEvaluationSite(id);
        // A completed lookup owns its checked receiver and the guard's
        // original throw site. Follow the same operand identity as the suffix
        // walk, keeping all event and dispatch checks at the physical site.
        const auto owner = InlinePrefixOwner(LaterOperandSite(id));
        const auto root = checked_root(owner) && composed_root(owner) ? owner : roots_[site.value];
        // No saved sibling may cross a receiver evaluation or computed key.
        if (entering_reference == root && !Pure(op)) predicate_started = true;
        // This selection's own branch leads to the phase where its prefix
        // ends. A completed child can advance to its join; a later use of
        // this same selection cannot advance this prefix past its boundary.
        const auto* child = id == branch ? nullptr : Chain(id);
        const bool child_prefix = ChildPrefix(branch, id, end);
        if (limit && plan_.literals && !literal && !earlier_result && !earlier_argument &&
            !prefix_guard && !saved_root && !inline_root && !earlier_update) {
          // The native literal already owns the earlier argument's operands.
          // Follow their exact uses without publishing a second placement.
          const auto event = LaterOperandSite(id);
          const auto argument_root = roots_[event.value];
          const auto use = NestedLiteralUse(plan_, argument_root);
          if (use) {
            const auto input = ArgumentOccurrence(InlineInput(event, call, literal_occurrences), {});
            if (input && *input < *limit) {
              const auto current = position(*input);
              if (predicate_started || count || child || child_prefix ||
                  (literal_argument ? literal_argument != input : (last && *last >= current)))
                return Refuse(call, CallRouteGate::kPrefixEvent, id);
              if (corridors_.NeedsLocalStage(id)) return Refuse(call, CallRouteGate::kPrefixLocalStage, id);
              if (op.exceptional == ExceptionalCompletion::kMayThrow && !corridors_.SameCatch(id, dispatch))
                return Refuse(call, CallRouteGate::kPrefixCatch, id);
              const auto completion = corridors_.ModuleReadGuard(argument_root).value_or(
                  EvaluationThrowSite(plan_, argument_root));
              literal_argument = input;
              if (*use == *input && id == completion) {
                last = current;
                literal_argument.reset();
              }
              continue;
            }
          }
        }
        if (literal_argument && (!Pure(op) || child || child_prefix))
          return Refuse(call, CallRouteGate::kPrefixEvent, id);
        const auto& member_owners = MemberUpdates(plan_).owned;
        const auto member = member_owners.empty() ? std::nullopt : member_owners[id.value];
        if (!earlier_update && member && limit && !literal && !prefix_guard &&
            !earlier_result && !earlier_argument && !saved_root && !inline_root) {
          const auto* update = MemberUpdateAt(plan_, *member);
          if (update && update->first == id && update->call == call && update->result &&
              *update->result < *limit &&
              ArgumentOccurrence(update->result, {}) == update->result &&
              graph_.uses[update->result->value].owner == decltype(OperandUse::owner){call}) {
            earlier_update = update;
          }
        }
        if (earlier_update) {
          if (member == earlier_update->write) {
            if (corridors_.NeedsLocalStage(id)) return Refuse(call, CallRouteGate::kPrefixLocalStage, id);
            if (EvaluationMayThrow(graph_, plan_, id) && !corridors_.SameCatch(id, dispatch))
              return Refuse(call, CallRouteGate::kPrefixCatch, id);
            if (id == earlier_update->write) {
              record(id, *earlier_update->result, true);
              earlier_update = nullptr;
            }
            continue;
          }
          if (child || child_prefix || !Pure(op)) return Refuse(call, CallRouteGate::kPrefixEvent, id);
        }
        if (inline_root == id) inline_root.reset();
        else if (inline_root && (!Pure(op) || child || child_prefix) &&
                 InlinePrefixOwner(site) != *inline_root) {
          // A checked selection can own an operand's prefix independently
          // of the inline expression tree. Its events still belong to the
          // earlier argument when the selection proves that exact execution.
          const auto owned = [&](OpId operation) {
            const auto* step = earlier_step(operation);
            return step && step->root == *inline_root;
          };
          if (!owned(root) && (root == id || !owned(id)))
            return Refuse(call, CallRouteGate::kPrefixEvent, id);
        }
        const auto placement = BeforeLogicalFusion(graph_, plan_, id.value);
        const auto kind = placement.kind;
        if (!literal && limit && !earlier_result && !prefix_guard) {
          if (const auto* field = CompletedFieldArgument(id); field && field->input < *limit &&
              graph_.uses[field->input.value].owner == decltype(OperandUse::owner){call}) {
            if (operands_.size() >= graph_.ops.size()) return Refuse(call, CallRouteGate::kPrefixEvent, id);
            record(id, field->input, true);
            completed_argument = field->commit;
            break;
          }
        }
        if (!literal && limit && (kind == EvaluationKind::kRoot || kind == EvaluationKind::kInline) &&
            PhaseCorridors::Aggregate(op.operation)) {
          literal = LiteralPrefixAt(id, call, *limit, kind);
          if (literal && earlier_result && (*earlier_result != literal->root ||
              literal->owner != LiteralPrefix::Owner::kEarlierOperand))
            return Refuse(call, CallRouteGate::kPrefixEvent, id);
        }
        if (literal) {
          // Walk the existing literal's original events on this no-copy
          // corridor. Staged fields keep their existing inline operand roots.
          const bool event = PhaseCorridors::Event(op, BeforeResultComposition(plan_, id.value));
          const bool staged = literal->Staged();
          const bool owned = staged ?
              (id == literal->allocation || root == literal->staged_fields.front()) :
              literal_members_[id.value] == literal->allocation;
          if (owned) {
            if (corridors_.NeedsLocalStage(id)) return Refuse(call, CallRouteGate::kPrefixLocalStage, id);
            if (EvaluationMayThrow(graph_, plan_, id) && !corridors_.SameCatch(id, dispatch))
              return Refuse(call, CallRouteGate::kPrefixCatch, id);
            if (staged) {
              if (id == literal->staged_fields.front()) {
                const auto& base = graph_.uses[op.first_use.value];
                const auto resolved = ResolveEvaluationOperand(plan_, base.operand);
                const auto* value = std::get_if<ValueId>(&resolved);
                if (base.role != OperandRole::kBase || !value ||
                    graph_.ops[literal->allocation.value].result != *value)
                  return Refuse(call, CallRouteGate::kPrefixEvent, id);
                literal->staged_fields = literal->staged_fields.subspan(1);
              }
            } else if (event) {
              if (!literal->remaining_events) return Refuse(call, CallRouteGate::kPrefixEvent, id);
              --literal->remaining_events;
            }
            if (id == literal->last) {
              if (!literal->staged_fields.empty() || literal->remaining_events || operands_.size() >= graph_.ops.size())
                return Refuse(call, CallRouteGate::kPrefixEvent, id);
              if (literal->owner == LiteralPrefix::Owner::kPrefixRoot) {
                if (inline_root && inline_root != literal->root)
                  return Refuse(call, CallRouteGate::kPrefixEvent, id);
                inline_root = literal->root;
              } else if (literal->root == literal->allocation) {
                record(literal->allocation, literal->input, true);
              } else earlier_result = literal->root;
              literal.reset();
            }
          } else if (event || child || child_prefix) {
            return Refuse(call, CallRouteGate::kPrefixEvent, id);
          }
          continue;
        }
        if (const auto* step = earlier_step(id)) {
          if (!begin_earlier_selection(id, *step)) return Refuse(call, CallRouteGate::kPrefixEvent, id);
          if (step->join) chained = step->join;
          continue;
        }
        if (earlier_result && id != *earlier_result && root != *earlier_result &&
            (!Pure(op) || child || child_prefix)) {
          // A checked earlier predicate also owns the eager operands of its
          // prefix roots. Check the same argument and dispatch at this exact
          // inline occurrence without advancing past the predicate branch.
          if (root != id && !child && !child_prefix) {
            const auto* step = earlier_step(root);
            const auto read = corridors_.ModuleGuardRead(id);
            const bool owned = kind == EvaluationKind::kInline || (read && roots_[read->value] == root);
            if (owned && step && !step->join && begin_earlier_selection(id, *step)) continue;
          }
          return Refuse(call, CallRouteGate::kPrefixEvent, id);
        }
        if (id == chained_consumer) chained_consumer.reset();
        if (child) {
          predicate_started |= sibling_predicates.has_value();
          chained = child->join;
          if (child->consumer) chained_consumer = child->consumer;
          continue;
        }
        if (child_prefix) {
          predicate_started |= sibling_predicates.has_value();
          continue;
        }
        // The dependency group checks these operations from the child join
        // to the exact operand use. They must stay after the child value,
        // rather than becoming an unconditional predicate prefix.
        if (chained_consumer && !eager_suffixes_.empty()) {
          const auto* suffix = Suffix(root);
          if (suffix && suffix->consumer == *chained_consumer) continue;
        }
        // Family receiver proof has discharged this check. Its VM anchor is
        // retained, but it supplies no throwing event to the call prefix.
        if (kind == EvaluationKind::kReceiverGuard && InitializedReceiverCheckInput(graph_, id)) continue;
        if (corridors_.NeedsLocalStage(id)) return Refuse(call, CallRouteGate::kPrefixLocalStage, id);
        // An edge-owned pure carrier contributes no action before the test.
        if (PhiCopyInput(id, placement))
          continue;
        // Liveness can also discharge an initialized cell read whose raw
        // lexical/environment effects would otherwise split this interval.
        // The original snapshots were checked above.
        if (kind == EvaluationKind::kElidedPure && CanElideEvaluation(graph_, plan_, id)) continue;
        // An eager predicate can consume a selection through a pure
        // register transport. That transport belongs to the predicate's
        // exact operand, just as in PredicatePrefix.
        const auto transport = TransportOwner(id);
        if (kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure ||
            IsForOfTransport(graph_, plan_, id) || IsForInTransport(graph_, plan_, id) ||
            id == branch || (transport && (*transport == call || PredicateOwns(branch, *transport))) ||
            std::holds_alternative<ValueJump>(op.operation) || std::holds_alternative<ValueNop>(op.operation)) {
          if (!Pure(op)) return Refuse(call, CallRouteGate::kPrefixImpure, id);
          continue;
        }
        if (op.exceptional == ExceptionalCompletion::kMayThrow && !corridors_.SameCatch(id, dispatch)) return Refuse(call, CallRouteGate::kPrefixCatch, id);
        // A composed call can supply the predicate. At its exact callee
        // occurrence borrow the verified interval through its Commit. The
        // adjacent events still use the prefix's dispatch and operand order.
        std::optional<CompletedCall> saved_reference;
        if (has_composed_roots && root != id && (!saved_root || saved_root == root) &&
            MemberReferenceInline(graph_, plan_, root, id) && MemberProperty(graph_, plan_, root) == id) {
          if (composed_root(root) && corridors_.SameCatch(root, dispatch)) {
            saved_reference = ReferenceCommit(id, call, end, EvaluationKind::kRoot, {}, root, dispatch);
          }
        }
        if (saved_reference || saved_root == id) saved_root.reset();
        else if (has_composed_roots) {
          if (saved_root && root != *saved_root && !Pure(op))
            return Refuse(call, CallRouteGate::kPrefixEvent, id);
          if (root != id && !Pure(op)) {
            if (composed_root(root)) {
              // The composed subtree already proves the exact first read and
              // internal event order. This corridor still has to reach its
              // root and match every original event's exception dispatch.
              saved_root = root;
              continue;
            }
          }
        }
        // The proved pair has one source evaluation. Its raw guard must be
        // visited on this same corridor, with the enclosing call's dispatch.
        if (prefix_guard == id) { prefix_guard.reset(); continue; }
        if (const auto peer = GuardedPeer(plan_, id)) {
          const auto read = GuardedInput(plan_, id) ? id : *peer;
          const auto root = roots_[read.value];
          if (checked_root(root)) {
            if (const auto input = earlier(root, true)) {
              if (root == read && read != id) record(root, *input, true);
              continue;
            }
            // The composed predicate owns this load and its original guard.
            // The corridor already checked the guard's dispatch and staging;
            // the guard contributes no second source operand.
            if (read != id && root != read && predicates_.Owner(root) == branch &&
                CheckedReadPlacement(plan_, read) == CheckedReadOwner::kComposition) continue;
          }
        }
        const auto expected = inline_calls ? std::nullopt : std::optional{EvaluationKind::kRoot};
        const auto pending = inline_calls ? inline_calls->groups : std::span<const std::optional<std::size_t>>{};
        const auto inner = saved_reference ? saved_reference : ReferenceCommit(id, call, end, expected, pending, {}, dispatch);
        if (inner) {
          if (inner->placement == EvaluationKind::kInline) {
            // The enclosing eager expression owns the invocation. Replay its
            // proven Reference interval, then reach that expression's root
            // without placing the invocation as a second prefix event.
            const auto root = roots_[inner->call.value];
            if (root == inner->call || (inline_root && inline_root != root) ||
                !corridors_.SameCatch(inner->call, dispatch)) return Refuse(call, CallRouteGate::kPrefixEvent, id);
            inline_root = root;
            inline_calls->used.push_back({id, inner->call});
            completed_argument = inner->commit;
            break;
          }
          // A completed nested call may be an earlier argument, whose result
          // is already needed before this selection runs. It must use the
          // exact earlier operand and the same order check as other roots.
          if (const auto* step = earlier_step(inner->call)) {
            if (!begin_earlier_selection(inner->call, *step))
              return Refuse(call, CallRouteGate::kPrefixEvent, inner->call);
          } else if (const auto input = earlier(inner->call, true)) {
            record(inner->call, *input, true);
          } else if (!ChildPrefix(branch, inner->call, end)) {
            // Jumping over a proved call still uses the prefix ownership
            // that would apply if this walk reached the call itself.
            if (!compose_earlier_operand(inner->call) && !add_prefix(inner->call))
              return Refuse(call, CallRouteGate::kPrefixEvent, inner->call);
          }
          completed_argument = inner->commit;
          break;
        }
        if (site != id || kind == EvaluationKind::kInline || kind == EvaluationKind::kModuleGuard) continue;
        if (earlier_result == id && earlier_argument && id != *earlier_argument) {
          const auto& link = earlier_links_[id.value];
          if (link.argument != earlier_argument || !link.input || operands_.size() >= graph_.ops.size())
            return Refuse(call, CallRouteGate::kPrefixEvent, id);
          AppendOperand({id, *link.input});
          earlier_result.reset();
          composed_prefix = true;
          continue;
        }
        // Earlier arguments, including guarded reads, keep their original
        // order before the selected operand.
        const bool guarded = GuardedInput(plan_, id);
        const bool checked = guarded || earlier_result == id || checked_root(id) ||
            std::holds_alternative<ValueModuleRead>(op.operation);
        if (const auto input = earlier(id, checked)) {
          if ((earlier_result && earlier_result != id) || (earlier_argument && earlier_argument != id))
            return Refuse(call, CallRouteGate::kPrefixEvent, id);
          // The selected call owns one operand. Its read and guard still
          // occupy two original sites, with catch and staging checked at the
          // guard before the walk can advance past it.
          if (guarded) {
            if (prefix_guard) return Refuse(call, CallRouteGate::kPrefixEvent, id);
            prefix_guard = GuardedPeer(plan_, id);
          }
          earlier_result.reset();
          earlier_argument.reset();
          record(id, *input, checked, composed_prefix);
          composed_prefix = false;
          continue;
        }
        if (kind == EvaluationKind::kRoot && !guarded && !prefix_guard) {
          if (const auto sibling = earlier_sibling(id)) {
            record(id, sibling->input, true, false, {}, sibling->depth);
            continue;
          }
        }
        if (OwnsGuardedPredicate(branch, id)) {
          // The guarded Reference's exact first test owns this read. The
          // preceding corridor checked dispatch and staging. Its implicit
          // evaluation must follow every ordinary prefix event.
          if (predicates_.order->after[id.value] != branch ||
              predicates_.order->before[branch.value] != EffectPredecessor{id})
            return Refuse(call, CallRouteGate::kPrefixEvent, id);
          predicate_started = true;
          continue;
        }
        if (kind == EvaluationKind::kRoot && compose_earlier_operand(id)) continue;
        if (kind != EvaluationKind::kRoot || !op.result ||
            (!PhaseCorridors::ArgumentExpression(op.operation) && !corridors_.ClosedLanguageValue(id) &&
             !corridors_.EmbeddableSuspension(id)) ||
            callees_[op.result->value] || !add_prefix(id)) {
          if (limit) DeferStagedArgument(id, call, *limit);
          return Refuse(call, CallRouteGate::kPrefixEvent, id);
        }
        if (GuardedInput(plan_, id)) {
          if (prefix_guard || CheckedReadPlacement(plan_, id) != CheckedReadOwner::kRoot)
            return Refuse(call, CallRouteGate::kPrefixEvent, id);
          prefix_guard = GuardedPeer(plan_, id);
        }
      }
      if (completed_argument) { at = *completed_argument; continue; }
      if (chained) { at = *chained; chain_entry = true; continue; }
      std::optional<EdgeId> normal;
      for (std::uint32_t i = 0; i < block.edge_count; ++i) {
        const EdgeId edge{block.first_edge.value + i};
        if (graph_.edges[edge.value].kind == FlowEdgeKind::kException) continue;
        if (normal || copied_[edge.value]) return Refuse(call, CallRouteGate::kPrefixEdge);
        normal = edge;
      }
      if (!normal) return Refuse(call, CallRouteGate::kPrefixEdge);
      at = graph_.edges[normal->value].target;
    }
    return Refuse(call, CallRouteGate::kPrefixUnfinished);
  }
  // The suffix from the last selected join to its consumer may evaluate only
  // that consumer's LATER operands (source left-to-right order), each wholly
  // owned by it and dispatching to the consumer's catch. Pure scaffolding
  // is transparent. This path may cross the join of a proved later argument.
  // Its selected subtree and any saved result publish with the Reference.
  struct InlineOccurrences {
    std::map<OpId, std::optional<UseId>> inputs;
    std::vector<OpId> pending;
  };
  std::optional<UseId> LaterInput(OpId id, OpId consumer, UseId last, InlineOccurrences& occurrences) {
    if (roots_[id.value] == roots_[consumer.value] && IsLaterArgument(argument_inputs_[id.value], consumer, last))
      return argument_inputs_[id.value];
    if (roots_[id.value] != roots_[consumer.value]) {
      // InlineInput proves the exact occurrence in this consumer. Later
      // eager operands include computed keys as well as call arguments.
      // The literal already owns their evaluation and exception order.
      if (NestedLiteralUse(plan_, roots_[id.value])) {
        const auto input = InlineInput(id, consumer, occurrences);
        if (input && *input > last) return input;
      }
      // Definitions and nested operands belong to the verified literal
      // allocation. Follow that allocation's existing inline argument edge.
      // The corridor still checks every original event and exception.
      IndexLiteralArguments();
      if (literal_members_.empty() || !literal_members_[id.value]) return {};
      id = *literal_members_[id.value];
      const auto& literal = (*literal_arguments_)[id.value];
      if (!literal || !literal->input || BeforeLogicalFusion(graph_, plan_, id.value).consumer != literal->input)
        return {};
    }
    if (roots_[consumer.value] == consumer) {
      const auto input = root_inputs_[id.value];
      return roots_[id.value] == consumer && input && *input > last ? input : std::nullopt;
    }
    if (roots_[id.value] != roots_[consumer.value]) return {};
    auto cursor = corridors_.ModuleGuardRead(id).value_or(id);
    if (const auto peer = GuardedPeer(plan_, id); peer && !GuardedInput(plan_, id))
      cursor = *peer;
    const auto input = InlineInput(cursor, consumer, occurrences);
    return input && *input > last ? input : std::nullopt;
  }
  // An eager consumer has its own operand boundary inside the final root.
  // Follow verified inline and literal occurrences to its exact input.
  std::optional<UseId> InlineInput(OpId cursor, OpId consumer, InlineOccurrences& occurrences) {
    std::optional<UseId> input;
    occurrences.pending.clear();
    while (cursor != consumer) {
      const auto cached = occurrences.inputs.find(cursor);
      if (cached != occurrences.inputs.end()) { input = cached->second; break; }
      occurrences.pending.push_back(cursor);
      const auto placement = BeforeLogicalFusion(graph_, plan_, cursor.value);
      if (!placement.consumer ||
          (placement.kind != EvaluationKind::kInline &&
           !(placement.kind == EvaluationKind::kNestedLiteral &&
             NestedLiteralUse(plan_, cursor) == placement.consumer))) break;
      const auto* owner = std::get_if<OpId>(&graph_.uses[placement.consumer->value].owner);
      if (!owner) break;
      if (*owner == consumer) { input = placement.consumer; break; }
      cursor = *owner;
    }
    // The route has one unchanged target. Share successes and refusals along
    // its existing functional inline-use chain; no edge or path is retained.
    for (auto operation : occurrences.pending) {
      occurrences.inputs.try_emplace(operation, input);
    }
    return input;
  }
  bool IsLaterArgument(std::optional<UseId> input, OpId consumer, UseId last) const {
    if (!input || *input <= last) return false;
    const auto& occurrence = graph_.uses[input->value];
    return occurrence.role == OperandRole::kArgument && occurrence.owner == decltype(occurrence.owner){consumer};
  }
  void SaveLaterArgument(std::vector<PhaseArgumentOperand>& saved, OpId root, UseId argument) {
    if (saved.size() == saved.capacity()) {
      const auto capacity = std::min(graph_.ops.size(), std::max<std::size_t>(1, 2 * saved.size()));
      Require(capacity > saved.size());
      saved.reserve(capacity);
    }
    saved.push_back({root, argument});
  }
  bool LaterOperands(WorkBlockId at, OpId consumer, OpId execution, UseId last, std::size_t group,
      const LaterSelections& later, GroupDependencies& dependencies, std::vector<PhaseArgumentOperand>& saved) {
    const auto& target = graph_.ops[consumer.value];
    const auto end = target.block;
    const bool invoke = std::holds_alternative<ValueInvoke>(target.operation);
    const bool selection_domain = plan_.phase_prefix_domain == PhasePrefixDomain::kSelection;
    const bool eager_argument = later.Enabled() && selection_domain &&
        graph_.uses[last.value].role == OperandRole::kArgument &&
        PhaseCorridors::ConsumesOperands(target.operation);
    // A pure consumer such as strict equality supplies operand order but
    // has no throw dispatch. Its proved execution owner supplies the scope
    // for throwing later operands inside the enclosing expression.
    const auto dispatch = EvaluationMayThrow(graph_, plan_, consumer) ? consumer : execution;
    InlineOccurrences occurrences;
    bool selected_join = false;
    auto ordered = last;
    std::optional<OpId> pending_argument;
    std::optional<OpId> checked_reference;
    std::optional<UseId> reference_input;
    std::optional<std::size_t> selection_group;
    std::optional<UseId> selection_argument;
    std::optional<OpId> pending_predicate;
    std::size_t eager_events = 0;
    const auto follows = [&](UseId argument) {
      if (argument < ordered || (pending_argument && argument != ordered)) return false;
      ordered = argument;
      return true;
    };
    for (std::size_t visited = 0; visited < graph_.blocks.size(); ++visited) {
      if ((visited && !selected_join && incoming_[at.value] != 1) ||
          graph_.phases[at.value].phase == ExceptionPhase::kCatch) return Refuse(consumer, CallRouteGate::kLaterEntry);
      selected_join = false;
      std::optional<WorkBlockId> join, completed_argument;
      const auto& block = graph_.blocks[at.value];
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        const OpId id{block.first_op.value + i}; const auto& op = graph_.ops[id.value];
        if (id == consumer) return (at == end && !pending_argument && !pending_predicate) ||
            Refuse(consumer, CallRouteGate::kLaterUnfinished, id);
        if (op.life != ValueLife::kLive) continue;
        if (plan_.operations[id.value].kind == EvaluationKind::kReceiverGuard &&
            InitializedReceiverCheckInput(graph_, id)) continue;
        if (corridors_.NeedsLocalStage(id)) return Refuse(consumer, CallRouteGate::kLaterLocalStage, id);
        if (DischargedCellGuard(id) ||
            (plan_.operations[id.value].kind == EvaluationKind::kElidedPure &&
             CanElideEvaluation(graph_, plan_, id))) continue;
        if (const auto* field = CompletedFieldArgument(id)) {
          const auto owner = std::get<OpId>(graph_.uses[field->input.value].owner);
          const auto argument = owner == consumer ? std::optional{field->input} :
              InlineInput(owner, consumer, occurrences);
          if (IsLaterArgument(argument, consumer, last)) {
            if (pending_argument || !follows(*argument)) return Refuse(consumer, CallRouteGate::kLaterEvent, id);
            // The outer argument fixes order. The literal still belongs to
            // its exact inner argument, and only its field interval is skipped.
            SaveLaterArgument(saved, id, field->input);
            completed_argument = field->commit;
            break;
          }
        }
        // The checked read and its guard supply one operand, with both
        // original effects accounted for before that operand is published.
        const auto site = LaterOperandSite(id);
        const auto root = roots_[site.value];
        if (!eager_suffixes_.empty()) {
          const auto* suffix = Suffix(root);
          if (suffix && suffix->consumer == consumer && suffix->ordered > last) {
            if ((pending_argument && pending_argument != root) || !follows(suffix->ordered))
              return Refuse(consumer, CallRouteGate::kLaterEvent, id);
            if (EvaluationMayThrow(graph_, plan_, id) && !(suffix->reference_argument
                ? corridors_.PreservesCatchAt(id, dispatch) : corridors_.SameCatch(id, dispatch)))
              return Refuse(consumer, CallRouteGate::kLaterCatch, id);
            pending_argument = root;
            if (!Pure(op)) ++eager_events;
            if (id == corridors_.ModuleReadGuard(root).value_or(EvaluationThrowSite(plan_, root))) {
              if (eager_events != suffix->events) return Refuse(consumer, CallRouteGate::kLaterEvent, id);
              pending_argument.reset(); eager_events = 0;
              SaveLaterArgument(saved, root, suffix->input);
            }
            continue;
          }
        }
        // A later call already proved its own Reference and arguments. Its
        // callee's inline inputs still run on this corridor, then its normal
        // completion resumes the outer argument order. Depend on the whole
        // proof so a later scope rejection also invalidates this route.
        if (later.Enabled()) {
          const auto step = later.Find(root);
          if (step && step->kind == LaterSelectionStep::Kind::kReference &&
              (step->execution == roots_[consumer.value] || step->execution == step->consumer)) {
            if (checked_reference != root) {
              checked_reference = root;
              reference_input = std::nullopt;
              if (IsLaterArgument(step->argument, consumer, last)) reference_input = step->argument;
              else if (step->execution == roots_[consumer.value] && consumer != step->execution)
                reference_input = InlineInput(step->consumer, consumer, occurrences);
            }
            if (reference_input && *reference_input > last) {
              if (EvaluationMayThrow(graph_, plan_, id) && !corridors_.SameCatch(id, dispatch))
                return Refuse(consumer, CallRouteGate::kLaterCatch, id);
              if (!follows(*reference_input)) return Refuse(consumer, CallRouteGate::kLaterEvent, id);
              if (id != root) continue;
              const bool saved_call = step->execution == step->consumer;
              const auto inner = ReferenceCommit(id, consumer, end,
                  saved_call ? EvaluationKind::kRoot : EvaluationKind::kInline);
              if (!inner || (saved_call && pending_argument)) return Refuse(consumer, CallRouteGate::kLaterEvent, id);
              dependencies.Add(step->group, group);
              if (saved_call) SaveLaterArgument(saved, inner->call, *reference_input);
              completed_argument = inner->commit;
              break;
            }
          }
        }
        if (later.Enabled()) {
          auto selected = id;
          if (eager_argument && !later.HasClaim(id)) {
            selected = predicates_.Owner(site).value_or(root);
          }
          if (const auto step = later.Find(selected); step && step->kind != LaterSelectionStep::Kind::kReference) {
            auto argument = IsLaterArgument(step->argument, consumer, last) ? std::optional{step->argument} : std::nullopt;
            if (!argument && eager_argument && step->execution == roots_[consumer.value]) {
              // The same execution root can enclose several argument lists.
              // Resolve this completed selection's exact inner operand once
              // for the contiguous group, using the existing inline proof.
              if (selection_group != step->group) {
                selection_group = step->group;
                selection_argument = InlineInput(step->consumer, consumer, occurrences);
              }
              if (IsLaterArgument(selection_argument, consumer, last)) argument = selection_argument;
            }
            if (argument && (step->execution == roots_[consumer.value] ||
                (later.Saved(step->execution) == argument &&
                 corridors_.SameCatch(step->execution, dispatch)))) {
              if (EvaluationMayThrow(graph_, plan_, id) && !corridors_.SameCatch(id, dispatch))
                return Refuse(consumer, CallRouteGate::kLaterCatch, id);
              if (!follows(*argument)) return Refuse(consumer, CallRouteGate::kLaterEvent, id);
              // A predicate's owned events precede the decision. Only its
              // original branch can discharge the exact control interval.
              if (step->join && pending_predicate && *pending_predicate != selected)
                return Refuse(consumer, CallRouteGate::kLaterEvent, id);
              if (step->join && selected != id) pending_predicate = selected;
              if (selected == id && step->join) {
                if (step->execution != roots_[consumer.value]) {
                  if (pending_argument && pending_argument != step->execution)
                    return Refuse(consumer, CallRouteGate::kLaterEvent, id);
                  pending_argument = step->execution;
                }
                pending_predicate.reset();
                dependencies.Add(step->group, group);
                join = step->join;
              }
              continue;
            }
          }
        }
        if (const auto saved_argument = later.Saved(root); IsLaterArgument(saved_argument, consumer, last)) {
          const auto argument = *saved_argument;
          if (!corridors_.SameCatch(root, dispatch) ||
              (EvaluationMayThrow(graph_, plan_, id) && !corridors_.SameCatch(id, dispatch)))
            return Refuse(consumer, CallRouteGate::kLaterCatch, id);
          if (!follows(argument)) return Refuse(consumer, CallRouteGate::kLaterEvent, id);
          if (id == root) {
            // Moving a saved result requires the original selected
            // subtree to have been covered in this same argument interval.
            if (pending_argument != root) return Refuse(consumer, CallRouteGate::kLaterEvent, id);
            pending_argument.reset();
            SaveLaterArgument(saved, id, argument);
          }
          continue;
        }
        if (Pure(op) && pending_argument != id) continue;
        if (EvaluationMayThrow(graph_, plan_, id) && !corridors_.SameCatch(id, dispatch))
          return Refuse(consumer, CallRouteGate::kLaterCatch, id);
        const auto owned_input = pending_argument ? std::nullopt : LaterInput(site, consumer, last, occurrences);
        if (owned_input) {
          if (IsLaterArgument(owned_input, consumer, last) && !follows(*owned_input))
            return Refuse(consumer, CallRouteGate::kLaterEvent, id);
          continue;
        }
        // A complete eager argument can have a saved root across a later
        // argument's control or suspension. Visit its existing inline
        // subtree in order and publish only its sole original occurrence.
        auto operand = selection_domain || !invoke ? SavedArgument(root, false, consumer) : std::nullopt;
        auto argument = operand;
        if (!operand && invoke && selection_domain) {
          if (const auto input = SavedEagerInput(root, false)) {
            const auto owner = std::get<OpId>(graph_.uses[input->value].owner);
            // Order the whole argument at its original call occurrence, but
            // place the retained value at its precise eager use within it.
            argument = argument_inputs_[owner.value];
            operand = input;
          }
        }
        if (!IsLaterArgument(argument, consumer, last) ||
            (pending_argument && pending_argument != root) || !follows(*argument))
          return Refuse(consumer, CallRouteGate::kLaterEvent, id);
        if (id == EvaluationThrowSite(plan_, root)) {
          SaveLaterArgument(saved, root, *operand);
          pending_argument.reset();
        } else pending_argument = root;
      }
      if (completed_argument) { at = *completed_argument; continue; }
      if (join) { at = *join; selected_join = true; continue; }
      if (at == end) return Refuse(consumer, CallRouteGate::kLaterUnfinished);
      std::optional<EdgeId> normal;
      for (std::uint32_t i = 0; i < block.edge_count; ++i) {
        const EdgeId edge{block.first_edge.value + i};
        if (graph_.edges[edge.value].kind == FlowEdgeKind::kException) continue;
        if (normal || copied_[edge.value]) return Refuse(consumer, CallRouteGate::kLaterEdge);
        normal = edge;
      }
      if (!normal) return Refuse(consumer, CallRouteGate::kLaterEdge);
      at = graph_.edges[normal->value].target;
    }
    return Refuse(consumer, CallRouteGate::kLaterUnfinished);
  }
  bool SiblingPrefix(WorkBlockId at, WorkBlockId end, std::span<const OpId> prefix) {
    if (prefix.empty()) return false;
    IndexReferences();
    const auto& begin = reference_positions_[at.value];
    if (!begin.head) return false;
    const auto& finish = ReferenceFinish(*begin.head, end);
    if (begin.head != finish.head || begin.order >= finish.order) return false;
    // Consecutive operands may have an effectful predicate between their
    // joins. Replay only the next operand's proved roots and their actual
    // inline inputs on the indexed, copy-free corridor. Each corridor ends
    // at its branch, so sibling gaps do not revisit one another.
    std::size_t next = 0;
    for (auto order = begin.order; order < finish.order; ++order) {
      const auto& block = graph_.blocks[at.value];
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        const OpId id{block.first_op.value + i};
        const auto& op = graph_.ops[id.value];
        if (op.life != ValueLife::kLive) continue;
        if (corridors_.NeedsLocalStage(id)) return false;
        if (next < prefix.size() && id == prefix[next]) ++next;
        else if (!Pure(op) && (next == prefix.size() || roots_[id.value] != prefix[next])) return false;
      }
      for (std::uint32_t i = 0; i < block.edge_count; ++i) {
        const auto& edge = graph_.edges[block.first_edge.value + i];
        if (edge.kind == FlowEdgeKind::kException) continue;
        at = edge.target;
        break;
      }
    }
    return at == end && next == prefix.size();
  }
  bool Inert(WorkBlockId at, WorkBlockId end, bool join_entry = false) {
    if (at == end) return true;
    if ((incoming_[at.value] != 1 && !join_entry) || graph_.phases[at.value].phase == ExceptionPhase::kCatch) return false;
    IndexReferences();
    const auto& begin = reference_positions_[at.value];
    if (!begin.head) return false;
    const auto& finish = ReferenceFinish(*begin.head, end);
    // The shared normal-interval index excludes edge/catch copies and cycles.
    // Comparing effect positions proves an inert suffix in O(1), even when
    // many different consumers share it; no per-selection graph walk.
    return begin.head == finish.head && begin.order < finish.order && begin.effects == finish.effects;
  }

  const ValueProgram& graph_;
  const EvaluationPlan& plan_;
  // Both proofs consult the same untouched plan and share its use index.
  std::vector<std::optional<UseId>> root_inputs_, argument_inputs_;
  std::vector<OpId> roots_;
  PhasePredicatePrefixes predicates_;
  PhaseCorridors corridors_;
  const DominatorTree& Availability() {
    if (!predicates_.order->Dominators().nodes.empty()) return predicates_.order->Dominators();
    // Pure predicates have no effect-prefix index. Build their common
    // availability proof once, lazily; an absent index is not a negative fact.
    if (const auto* shared = PhasedAvailabilityScope::Dominators(graph_)) return *shared;
    if (!availability_) {
      auto checked = VerifyPhasedValueFlow(graph_);
      const auto* proof = std::get_if<PhasedValueFlowProof>(&checked);
      if (!proof) {
        const auto error = std::get<ValueAvailabilityError>(checked);
        if (error == ValueAvailabilityError::kWorkLimit) throw EvaluationError::kWorkLimit;
        if (error == ValueAvailabilityError::kResourceLimit) throw EvaluationError::kResourceLimit;
        throw EvaluationError::kInvalidGraph;
      }
      availability_ = std::move(std::get<PhasedValueFlowProof>(checked).dominators);
    }
    return *availability_;
  }
  std::optional<DominatorTree> availability_;
  std::vector<std::uint32_t> incoming_;
  std::vector<std::uint8_t> copied_, callees_, ancestor_checked_, reference_bad_catches_;
  std::vector<OpId> prefix_;
  std::vector<PhaseArgumentOperand> operands_;
  std::vector<const PhaseArgumentOperand*> earlier_arguments_;
  std::vector<ReferencePosition> reference_positions_;
  std::vector<ReferenceExit> reference_exits_;
  std::vector<std::uint32_t> reference_exit_indices_;
  // Original UseId plus one preserves the canonical observations and order.
  std::vector<std::uint32_t> heads_, next_;
  std::vector<std::optional<OpId>> transport_owners_;
  std::vector<CompletedOperand> completed_operands_;
  std::vector<OpId> trailing_;
  std::vector<std::optional<OpId>> literal_throwers_;
  std::vector<ArmCatchState> arm_catches_;
  std::optional<std::vector<std::optional<LiteralReferenceView>>> literal_arguments_;
  std::vector<std::optional<OpId>> literal_members_;
  std::vector<std::optional<FieldArgument>> field_arguments_;
  std::vector<CallRouteNote>* refusals_ = nullptr;
  std::vector<PhaseArgumentOperand>* repeat_candidates_ = nullptr;
  std::vector<StagedArgumentDemand>* staged_arguments_ = nullptr;
  std::vector<std::uint32_t> noted_refusals_;
  std::vector<SelectionBranch> selection_branches_;
  std::vector<std::uint8_t> chain_prefix_;
  std::span<const SelectionRegion> regions_;
  std::vector<std::uint32_t> headers_;  // region index + 1 by header block
  std::vector<ChainedSelection> chained_;
  std::vector<EagerSuffix> eager_suffixes_;
  std::vector<std::optional<EarlierSelectionStep>> earlier_steps_;
  std::vector<EarlierLink> earlier_links_;
  std::vector<std::optional<std::size_t>> earlier_groups_, earlier_next_;
};
}
std::vector<PhaseSelectionOperand> FindPhaseSelectionBindings(const ValueProgram& graph,
    const EvaluationPlan& plan, std::span<const SelectionRegion> regions, std::span<const OpId> literal_roots) {
  bool needed = false;
  for (const auto& region : regions) {
    needed |= region.parent ? (region.branch.value >= plan.phase_children.size() ||
        plan.phase_children[region.branch.value] != region.parent) : region.complete_phi &&
        plan.operations[region.branch.value].kind != EvaluationKind::kLogicalValue;
  }
  if (!needed) return {};
  OperandSelections proof(graph, plan, regions, literal_roots);
  return proof.Bindings(regions);
}
namespace {
// Result composition and selection own separate parts of the evaluation
// plan. Until their joint replay succeeds, journal only the touched slots.
class SelectionPublication {
 public:
  SelectionPublication(EvaluationPlan& plan)
      : plan_(plan) {}
  SelectionPublication(EvaluationPlan& plan, std::size_t saved_count)
      : SelectionPublication(plan) {
    std::vector<ValueId> saved;
    saved.reserve(saved_count);
    saved.assign(plan_.saved_selections.begin(), plan_.saved_selections.end());
    saved.swap(plan_.saved_selections); previous_saved_.emplace(std::move(saved));
    first_ = plan.phase_selections.empty();
  }
  ~SelectionPublication() {
    if (accepted_) return;
    for (auto at = undo_.rbegin(); at != undo_.rend(); ++at)
      std::visit([](const auto& edit) { *edit.slot = edit.original; }, *at);
    if (previous_rows_) plan_.phase_selections = std::move(*previous_rows_);
    if (previous_saved_) plan_.saved_selections = std::move(*previous_saved_);
    if (previous_composition_) plan_.result_saved->composition = std::move(*previous_composition_);
    if (derived_fields_) plan_.literal_fields = {};
    if (added_literal_ends_) plan_.logical_objects = {};
    if (first_) {
      plan_.logical_values = decltype(plan_.logical_values){};
      plan_.phase_transports = decltype(plan_.phase_transports){};
      plan_.phase_prefixes = decltype(plan_.phase_prefixes){};
      plan_.phase_references = decltype(plan_.phase_references){};
      plan_.phase_children = decltype(plan_.phase_children){};
    }
  }
  template <class Slot> void Assign(Slot& slot, Slot value) {
    if (slot == value) return;
    if (undo_.size() == undo_.capacity()) {
      const auto capacity = undo_.empty() ? 1 : undo_.capacity() * 2;
      Require(capacity > undo_.size());
      undo_.reserve(capacity);
    }
    undo_.emplace_back(Edit<Slot>{&slot, slot});
    slot = value;
  }
  void Rows(std::vector<PhaseSelectionOperand>&& rows) {
    previous_rows_.emplace(std::move(plan_.phase_selections));
    plan_.phase_selections = std::move(rows);
  }
  void Composition(ResultSavedComposition&& composition) {
    previous_composition_.emplace(std::move(plan_.result_saved->composition));
    plan_.result_saved->composition = std::move(composition);
  }
  void DeriveLiteralFields(const ValueProgram& graph) {
    Require(!derived_fields_ && plan_.literal_fields == LiteralFields{});
    derived_fields_ = true;
    BuildLiteralFieldForests(graph, plan_);
  }
  void ProjectLiteralFields(const ValueProgram& graph) {
    if (!derived_fields_ || plan_.literal_fields.objects.empty()) return;
    Require(plan_.literals.has_value());
    if (plan_.logical_objects.empty()) {
      added_literal_ends_ = true;
      plan_.logical_objects.resize(graph.ops.size());
    }
    auto outer = plan_.literal_fields.objects.begin();
    auto nested = plan_.literal_fields.nested.begin();
    for (const auto& object : plan_.literals->objects) {
      const auto allocation = object.allocation;
      const bool root = outer != plan_.literal_fields.objects.end() && outer->allocation == allocation;
      const bool child = nested != plan_.literal_fields.nested.end() && *nested == allocation;
      if (!root && !child) continue;
      Require(object.count && root != child);
      const auto definitions = std::span(plan_.literals->definitions).subspan(object.first, object.count);
      if (root) {
        Require(outer->last == definitions.back());
        ++outer;
      } else ++nested;
      Assign(plan_.logical_objects[allocation.value], std::optional{definitions.back()});
      // Transfer the already-proved private definitions to object syntax.
      // The enclosing Reference still replays against the original events.
      for (const auto definition : definitions) {
        auto& placement = plan_.operations[definition.value];
        auto& original = plan_.result_saved->original[definition.value];
        Require(placement == original);
        const OpEvaluation initializer{EvaluationKind::kInitializer};
        Assign(placement, initializer);
        Assign(original, initializer);
      }
    }
    Require(outer == plan_.literal_fields.objects.end() && nested == plan_.literal_fields.nested.end());
  }
  void Accept() {
    accepted_ = true;
  }
 private:
  template <class Slot> struct Edit { Slot* slot; Slot original; };
  using Undo = std::variant<Edit<OpEvaluation>, Edit<OpId>, Edit<std::optional<OpId>>, Edit<std::optional<UseId>>>;
  EvaluationPlan& plan_;
  bool first_ = false, accepted_ = false, derived_fields_ = false, added_literal_ends_ = false;
  std::vector<Undo> undo_;
  std::optional<std::vector<ValueId>> previous_saved_;
  std::optional<ResultSavedComposition> previous_composition_;
  std::optional<std::vector<PhaseSelectionOperand>> previous_rows_;
};
}

static void ApplyPhaseSelections(const ValueProgram& graph, EvaluationPlan& plan,
    std::vector<PhaseSelectionOperand> operands, SelectionPublication* publication = nullptr) {
  if (operands.empty()) return;
  if (plan.phase_selections.empty()) {
    plan.logical_values.resize(graph.values.size());
    plan.phase_transports.resize(graph.ops.size());
    plan.phase_prefixes.resize(graph.ops.size());
    plan.phase_references.resize(graph.ops.size());
    plan.phase_children.resize(graph.ops.size());
  }
  const auto assign = [&]<class T>(T& slot, std::type_identity_t<T> value) {
    if (publication) publication->Assign(slot, value);
    else slot = value;
  };
  const auto place = [&](OpId op, OpEvaluation placement) {
    if (publication && plan.result_saved) {
      auto& original = plan.result_saved->original[op.value];
      // A slot already replaced by result composition retains that owner.
      Require(original == plan.operations[op.value]);
      assign(original, placement);
    }
    assign(plan.operations[op.value], placement);
  };
  const auto place_reference_operands = [&](std::span<const PhaseArgumentOperand> arguments,
                                            std::span<const PhaseCallReference> ancestors) {
    for (const auto& operand : arguments) {

      const auto id = operand.producer.value;
      Require(!plan.phase_references[id] && !plan.phase_prefixes[id]);
      assign(plan.phase_references[id], operand.argument);
      place(operand.producer, {EvaluationKind::kInline, operand.argument, {}});
    }
    for (const auto& ancestor : ancestors) {
      Require(!plan.phase_references[ancestor.callee.value] ||
          plan.phase_references[ancestor.callee.value] == graph.ops[ancestor.call.value].first_use);
      const auto input = graph.ops[ancestor.call.value].first_use;
      assign(plan.phase_references[ancestor.callee.value], input);
      place(ancestor.callee, {EvaluationKind::kInline, input, {}});
    }
  };
  auto existing = plan.phase_selections.begin();
  for (std::size_t i = 0; i < operands.size(); ++i) {
    const auto& selected = operands[i];
    Require(!i || operands[i - 1].branch < selected.branch);
    if (existing != plan.phase_selections.end() && existing->branch == selected.branch) {
      // Replay may extend the Reference interval without placing this
      // selection's original operand or prefix a second time.
      Require(existing->operands.size() <= selected.operands.size() &&
          existing->ancestors.size() <= selected.ancestors.size());
      place_reference_operands(std::span(selected.operands).subspan(existing->operands.size()),
          std::span(selected.ancestors).subspan(existing->ancestors.size()));
      ++existing;
      continue;
    }
    if (selected.saved) {
      plan.saved_selections.push_back(selected.value);
    }
    if (const auto* reference = std::get_if<PhaseCallReference>(&selected.owner)) {
      const auto callee = reference->callee.value;
      const auto input = graph.ops[reference->call.value].first_use;
      Require(!plan.phase_prefixes[callee]);
      Require(!plan.phase_references[callee] || plan.phase_references[callee] == input);
      assign(plan.phase_references[callee], input);
      place(reference->callee, {EvaluationKind::kInline, input, {}});
    }
    place_reference_operands(selected.operands, selected.ancestors);
    for (const auto prefix : selected.prefix) {
      Require(!plan.phase_prefixes[prefix.value] && plan.operations[prefix.value].kind == EvaluationKind::kRoot);
      assign(plan.phase_prefixes[prefix.value], selected.branch);
    }
    for (const auto tail : selected.trailing) {
      Require(!plan.phase_prefixes[tail.value] && plan.operations[tail.value].kind == EvaluationKind::kRoot);
      assign(plan.phase_prefixes[tail.value], selected.branch);
    }
    for (const auto& prefix : selected.condition_prefixes) {
      const auto id = prefix.operation.value;
      Require(!plan.phase_prefixes[id] && plan.operations[id].kind == EvaluationKind::kRoot);
      assign(plan.phase_prefixes[id], prefix.branch);
    }
    if (const auto* arm = std::get_if<PhaseSelectionArm>(&selected.owner)) {
      Require(!selected.transport && !plan.phase_children[selected.branch.value]);
      assign(plan.phase_children[selected.branch.value], arm->parent);
      if (!selected.input) continue;
      Require(graph.uses[selected.input->value].role == OperandRole::kPhiInput);
    }
    Require(selected.input && !plan.logical_values[selected.value.value]);
    assign(plan.logical_values[selected.value.value], selected.branch);
    const auto input = selected.transport ? graph.ops[selected.transport->value].first_use : selected.input;
    place(selected.branch, {EvaluationKind::kLogicalValue, input, {}});
    if (selected.transport) {
      Require(!plan.phase_transports[selected.transport->value]);
      assign(plan.phase_transports[selected.transport->value], selected.input);
      place(*selected.transport, {EvaluationKind::kInline, selected.input, {}});
    }
  }
  std::sort(plan.saved_selections.begin(), plan.saved_selections.end());
  if (publication) publication->Rows(std::move(operands));
  else plan.phase_selections = std::move(operands);
}
std::vector<OpId> ProposeRepeatedArgumentImmediates(const ValueProgram& graph, const EvaluationPlan& plan,
    OpId call) {
  std::vector<OpId> repeats;
  {
    enum class Observation : std::uint8_t { kOther, kCandidate, kObserved, kCheckedScope };
    std::vector<Observation> observations;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      if (!IsRetainedImmediateCopy(graph, plan, {static_cast<std::uint32_t>(i)})) continue;
      if (observations.empty()) observations.resize(graph.ops.size());
      observations[i] = Observation::kCandidate;
    }
    if (observations.empty()) return {};
    for (const auto& proposal : plan.repeated_argument_immediates) {
      const auto& argument = graph.uses[proposal.argument.value];
      // Scope discovery already witnessed this immediate inside an argument.
      // Carry every pending Reference's checked proposals into the same replay.
      // Restricting them to the first failure strands later independent calls.
      const auto* owner = std::get_if<OpId>(&argument.owner);
      if (!owner || argument.role != OperandRole::kArgument ||
          observations[proposal.producer.value] != Observation::kCandidate) continue;
      const auto property = MemberProperty(graph, plan, *owner);
      if (property && !PhasedMemberReferencePlaced(graph, plan, *owner, *property))
        observations[proposal.producer.value] = Observation::kCheckedScope;
    }
    PhaseArena reference_rows;
    const ReferenceArguments references(reference_rows, graph, plan, {},
        ReferenceArgumentCalls::kUnplaced, {}, plan.phase_selections);
    // Require an original observation in this member's argument before trying
    // to spell the immediate at its reads. A predicate that selects the argument
    // may have no data-flow owner until selection discovery succeeds. Its use
    // still reads the same effect-free immediate. Another call may observe
    // that same value without owning its evaluation. The argument forest
    // assigns nested calls and their operands to the enclosing Reference.
    // Only propose repeats in this domain. Replay checks every original use.
    const auto enclosing = references.ArgumentCall(call);
    for (const auto& use : graph.uses) {
      if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use)) continue;
      const auto* consumer = std::get_if<OpId>(&use.owner);
      if (consumer && plan.operations[consumer->value].kind == EvaluationKind::kAlias) continue;
      const auto operand = ResolveEvaluationOperand(plan, use.operand);
      const auto* value = std::get_if<ValueId>(&operand);
      const auto* result = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
      if (!result) continue;
      auto& observation = observations[result->op.value];
      if (observation != Observation::kCandidate) continue;
      const auto owner = references.ArgumentCall(use);
      if (owner == call || (enclosing && owner == enclosing))
        observation = Observation::kObserved;
    }
    const auto admitted = [](Observation observation) {
      return observation == Observation::kObserved || observation == Observation::kCheckedScope;
    };
    const auto count = std::count_if(observations.begin(), observations.end(), admitted);
    repeats.resize(static_cast<std::size_t>(count));
    auto at = repeats.begin();
    for (std::size_t i = 0; i < observations.size(); ++i) {
      if (admitted(observations[i])) *at++ = {static_cast<std::uint32_t>(i)};
    }
  }
  return repeats;
}
std::variant<InitialPhaseSelections, EvaluationError> BuildPhaseSelectionOperands(const ValueProgram& graph, EvaluationPlan& plan,
    bool& guarded_argument, std::span<const OpId> repeated_immediates) {
  // Forward labels own the transfers and their edge copies. Retain them
  // until control can expose a nested expression region with the same owners.
  if (plan.phase_selection_placement == PhaseSelectionPlacement::kStatements) return {};
  for (const auto id : repeated_immediates) {
    if (IsRetainedImmediateCopy(graph, plan, id))
      plan.operations[id.value] = {EvaluationKind::kElidedPure, {}, {}, LogicalObservations::kOrdinary, true};
  }
  std::vector<PhaseSelectionOperand> operands;
  InitialPhaseSelections initial;
  {
    std::optional<ReferenceArguments> arguments;
    std::vector<OpId> literal_roots;
    std::vector<std::uint8_t> repeated;
    const bool staged_fields = plan.phase_prefix_domain == PhasePrefixDomain::kSelection &&
        plan.literals && !plan.literals->staged.empty();
    const auto regions = FindPhasedPhiSelections(graph, plan, &arguments,
        staged_fields ? &repeated : nullptr, &literal_roots);
    if (!repeated.empty()) {
      // Discovery found an otherwise blocked predicate corridor. Publish
      // only those immediate operands through the existing literal plan.
      auto& literals = *plan.literals;
      if (literals.nested.empty()) {
        literals.nested.resize(graph.ops.size());
      }
      for (std::size_t i = 0; i < repeated.size(); ++i) {
        if (!repeated[i]) continue;
        literals.nested[i].reset();
        plan.operations[i] = {EvaluationKind::kElidedPure, {}, {}};
        if (!literals.repeated_immediates.empty()) literals.repeated_immediates[i] = 1;
      }
      if (literals.repeated_immediates.empty()) {
        literals.repeated_immediates = std::move(repeated);
      }
      if (!literal_roots.empty()) {
        // Removing a retained immediate also removes its former ownership.
        // Re-index only this edited plan before checking the region proposal.
        std::vector<OpId>{}.swap(literal_roots);
        literal_roots = IndexPhaseInlineRootsWithLiteralFields(graph, plan);
      }
    }
    if (!regions.empty()) {
      OperandSelections proof(graph, plan, regions, literal_roots, arguments ? &*arguments : nullptr);
      proof.Record(plan.call_route_refusals);
      proof.RetainImmediateCandidates(plan.repeated_argument_immediates);
      proof.RetainStagedArgumentDemands(initial.staged_arguments);
      operands = proof.CheckAll(regions, arguments);
      guarded_argument = (!operands.empty() || !initial.staged_arguments.empty()) &&
          arguments && proof.HasGuardedArgument(*arguments);
    }
    if (staged_fields && arguments && !operands.empty())
      initial.member_arguments = std::move(arguments->value_roots);
  }
  std::sort(plan.call_route_refusals.begin(), plan.call_route_refusals.end(),
      [&](const CallRouteNote& left, const CallRouteNote& right) {
        return left.call < right.call;
      });
  try {
    if (operands.size() == 1) RetainSelectedBase(graph, plan, operands.front());
    ApplyPhaseSelections(graph, plan, std::move(operands));
  } catch (EvaluationError error) {
    return error;
  }
  return initial;
}
static void IncludeSealedJoins(const EvaluationPlan& plan, std::span<std::optional<WorkBlockId>> joins) {
  for (const auto& selected : plan.phase_selections) {
    if (!selected.composed_join) continue;
    Require(selected.input && selected.input->value < joins.size());
    joins[selected.input->value] = selected.composed_join->block;
  }
}
// When a field's last prefix becomes its exact RHS, its evaluation keeps the
// same position and forest membership. Remove the old statement occurrence
// before publishing the selection. Earlier prefixes must keep their order.
static bool AdoptLiteralFieldSelections(const ValueProgram& graph, LiteralFields& fields,
    std::span<const PhaseSelectionOperand> selections) {
  if (fields.prefixes.empty()) return true;
  bool transferred = false;
  for (const auto& selection : selections) {
    const auto* use = selection.input ? &graph.uses[selection.input->value] : nullptr;
    const auto* field = use && use->role == OperandRole::kStoredValue
        ? std::get_if<OpId>(&use->owner) : nullptr;
    const auto range = field ? fields.fields[field->value] : LiteralFieldRange{};
    auto next = range.first + range.count;
    const auto adopt = [&](OpId id) {
      const auto prior = fields.prefix_fields[id.value];
      if (!prior) return true;
      if (!field || *prior != *field || next == range.first ||
          fields.prefixes[next - 1] != id) return false;
      --next;
      transferred = true;
      return true;
    };
    // The exact field RHS may absorb its last selection or a contiguous
    // suffix of roots feeding that selection. Earlier field prefixes stay
    // in their original order and must not execute a second time.
    if (!adopt(selection.branch)) return false;
    for (const auto id : selection.prefix | std::views::reverse)
      if (!adopt(id)) return false;
  }
  if (!transferred) return true;
  for (const auto& selection : selections) {
    fields.prefix_fields[selection.branch.value].reset();
    for (const auto id : selection.prefix) {
      fields.prefix_fields[id.value].reset();
    }
  }
  std::ranges::fill(fields.fields, LiteralFieldRange{});
  std::size_t retained = 0;
  for (const auto prefix : fields.prefixes) {
    const auto field = fields.prefix_fields[prefix.value];
    if (!field) continue;
    auto& range = fields.fields[field->value];
    if (!range.count) range.first = retained;
    ++range.count;
    fields.prefixes[retained++] = prefix;
  }
  fields.prefixes.resize(retained);
  return true;
}
bool AdoptComposedSelectionOperands(const ValueProgram& graph, EvaluationPlan& plan, std::span<std::optional<WorkBlockId>> joins, std::span<const OpId> suffix_calls,
    std::span<const OpId> earlier_operands) {
  if (plan.phase_selection_placement == PhaseSelectionPlacement::kStatements) return false;
  Require(!joins.empty());
  IncludeSealedJoins(plan, joins);
  std::optional<ReferenceArguments> arguments;
  std::vector<OpId> literal_roots;
  const auto regions = FindPhasedPhiSelections(graph, plan, &arguments, nullptr, &literal_roots);
  OperandSelections proof(graph, plan, regions, literal_roots, arguments ? &*arguments : nullptr);
  auto operands = proof.CheckAll(regions, arguments, joins);
  if (operands.size() <= plan.phase_selections.size()) return false;
  auto existing = plan.phase_selections.begin();
  struct Adoption { bool suffix = false; bool earlier = false; };
  std::vector<Adoption> sealed;
  if (!earlier_operands.empty()) sealed.resize(graph.ops.size());
  bool adopted = false;
  for (const auto& operand : operands) {
    if (operand.composed_join) {
      const auto* reference = operand.ComposedReference();
      if (sealed.empty()) sealed.resize(graph.ops.size());
      if (!reference || sealed[reference->call.value].suffix) return false;
      sealed[reference->call.value].suffix = true;
    }
    if (existing == plan.phase_selections.end() || operand.branch < existing->branch) {
      adopted |= operand.composed_join.has_value();
      if (!earlier_operands.empty()) for (const auto& earlier : operand.operands) {
        sealed[earlier.producer.value].earlier = true;
      }
      continue;
    }
    if (operand != *existing) return false;
    ++existing;
  }
  if ((!adopted && earlier_operands.empty()) || existing != plan.phase_selections.end()) return false;
  for (const auto call : suffix_calls) {
    if (sealed.empty() || !sealed[call.value].suffix) return false;
  }
  for (const auto root : earlier_operands) { if (!sealed[root.value].earlier) return false; }
  if (!AdoptLiteralFieldSelections(graph, plan.literal_fields, operands)) return false;
  ApplyPhaseSelections(graph, plan, std::move(operands));
  return true;
}
void BuildComposedSelectionOperands(const ValueProgram& graph, EvaluationPlan& plan) {
  if (plan.phase_selection_placement == PhaseSelectionPlacement::kStatements) return;
  auto joins = IndexComposedArgumentJoins(graph, plan);
  if (!joins.empty()) AdoptComposedSelectionOperands(graph, plan, joins, {}, {});
}
// A composition can expose another valid, still-uncommitted selection (for
// example after a checked member base becomes one expression). Discovery is
// not an obligation to migrate every candidate. Recheck exactly the sealed
// choices; the independent placement census below still rejects every owned
// logical branch, prefix or phi without its certificate.
static bool RetainSealedSelections(const EvaluationPlan& plan,
    std::vector<PhaseSelectionOperand>& candidates, std::size_t* mismatch = nullptr) {
  std::size_t next = 0;
  for (std::size_t i = 0; i < candidates.size(); ++i) {
    if (next == plan.phase_selections.size()) break;
    const auto wanted = plan.phase_selections[next].branch;
    if (candidates[i].branch < wanted) continue;
    if (candidates[i].branch != wanted) break;
    if (i != next) candidates[next] = std::move(candidates[i]);
    ++next;
  }
  if (next != plan.phase_selections.size()) {
    if (mismatch) *mismatch = next;
    return false;
  }
  candidates.resize(next);
  return true;
}
// Composition can bring the uses of an earlier producer into the same
// checked predicate. Extend the prefix only through unowned roots.
static bool ExtendsSelectionPrefix(const EvaluationPlan& plan,
    std::span<const OpId> old_prefix, std::span<const OpId> new_prefix) {
  if (new_prefix.size() <= old_prefix.size() ||
      !std::equal(old_prefix.rbegin(), old_prefix.rend(), new_prefix.rbegin())) return false;
  return std::ranges::all_of(new_prefix.first(new_prefix.size() - old_prefix.size()), [&](OpId id) {
    return !plan.phase_prefixes[id.value] && plan.operations[id.value].kind == EvaluationKind::kRoot;
  });
}
static void AdoptSelectionPrefix(EvaluationPlan& plan, const PhaseSelectionOperand& old_row,
    const PhaseSelectionOperand& row) {
  for (const auto prefix : std::span(row.prefix).first(row.prefix.size() - old_row.prefix.size())) {
    Require(!plan.phase_prefixes[prefix.value]);
    plan.phase_prefixes[prefix.value] = row.branch;
  }
}
// Replay the original selection proofs on the composed operand plan.
bool RefreshPhaseSelectionExecutions(const ValueProgram& graph, EvaluationPlan& plan,
    bool discover, std::span<const StagedPhiArm> required_arms,
    std::span<const PhaseCallReference> required_references,
    std::span<const PhaseArgumentOperand> earlier_arguments) {
  const bool requires_discovery = !required_arms.empty() || !required_references.empty() || !earlier_arguments.empty();
  Require(discover || !requires_discovery);
  if (plan.phase_selection_placement == PhaseSelectionPlacement::kStatements)
    return plan.phase_selections.empty();
  if (plan.phase_selections.empty() && !discover) return true;
  std::optional<ReferenceArguments> arguments;
  std::vector<OpId> literal_roots;
  const auto regions = FindPhasedPhiSelections(graph, plan, &arguments, nullptr, &literal_roots);
  std::vector<std::optional<WorkBlockId>> joins;
  for (const auto& selected : plan.phase_selections) {
    if (!selected.composed_join) continue;
    joins.resize(graph.uses.size());
    IncludeSealedJoins(plan, joins);
    break;
  }
  const auto replay = [&](OperandSelections::Mode mode) {
    OperandSelections proof(graph, plan, regions, literal_roots,
        arguments ? &*arguments : nullptr, earlier_arguments);
    auto candidates = proof.CheckAll(regions, arguments, joins, mode);
    return candidates;
  };
  const auto keeps_sealed = [&](std::span<const PhaseSelectionOperand> candidates) {
    auto candidate = candidates.begin();
    for (const auto& b : plan.phase_selections) {
      while (candidate != candidates.end() && candidate->branch < b.branch) {
        ++candidate;
      }
      if (candidate == candidates.end() || candidate->branch != b.branch) return false;
      // Field-wise, without copying the prefix/ancestor containers.
      const auto& a = *candidate++;
      if (a.owner != b.owner || a.value != b.value || a.input != b.input || a.saved != b.saved ||
          a.transport != b.transport || a.transport_origin != b.transport_origin || a.composed_join != b.composed_join ||
          a.prefix_dispatch != b.prefix_dispatch || a.copy_arms != b.copy_arms || a.separate_stages != b.separate_stages ||
          a.stages_literal_operand != b.stages_literal_operand ||
          a.staged_ancestors != b.staged_ancestors || a.trailing != b.trailing ||
          // Replay can expose an earlier unowned prefix after composition.
          // Its order and ownership were checked without discovering new arms.
          (a.prefix != b.prefix && (requires_discovery ||
              !ExtendsSelectionPrefix(plan, b.prefix, a.prefix))) ||
          a.condition_prefixes != b.condition_prefixes ||
          a.ancestors != b.ancestors || a.operands != b.operands) return false;
    }
    return true;
  };
  const auto refresh_sealed = [&](std::vector<PhaseSelectionOperand>& operands) {
    Require(RetainSealedSelections(plan, operands));
    for (std::size_t i = 0; i < operands.size(); ++i) {
      auto& existing = plan.phase_selections[i];
      auto& replayed = operands[i];
      existing.execution = replayed.execution;
      if (existing.prefix.size() != replayed.prefix.size()) {
        AdoptSelectionPrefix(plan, existing, replayed);
        existing.prefix = std::move(replayed.prefix);
      }
    }
  };
  const auto covers_arms = [&](std::span<const PhaseSelectionOperand> operands) {
    if (required_arms.empty()) return true;
    if (operands.size() <= plan.phase_selections.size()) return false;
    std::vector<ValueId> adopted;
    adopted.resize(operands.size() - plan.phase_selections.size());
    std::size_t next = 0;
    for (const auto& row : operands) {
      // CheckAll proved all exact incoming occurrences of this complete Phi.
      // A partial child or an already sealed Phi cannot justify a trial arm.
      if (row.input && !plan.logical_values[row.value.value]) adopted[next++] = row.value;
    }
    adopted.resize(next);
    std::sort(adopted.begin(), adopted.end());
    bool covered = true;
    for (const auto& arm : required_arms) {
      const auto phi = std::get<ValueId>(graph.uses[arm.input.value].owner);
      covered &= std::binary_search(adopted.begin(), adopted.end(), phi);
    }
    return covered;
  };
  const auto covers_references = [&](std::span<const PhaseSelectionOperand> operands) {
    if (required_references.empty()) return true;
    if (operands.size() <= plan.phase_selections.size()) return false;
    std::vector<std::uint8_t> found;
    found.resize(required_references.size());
    const auto record = [&](const PhaseCallReference& reference) {
      const auto at = std::ranges::lower_bound(required_references, reference.call, {}, &PhaseCallReference::call);
      if (at != required_references.end() && *at == reference)
        found[static_cast<std::size_t>(at - required_references.begin())] = 1;
    };
    for (const auto& operand : operands) {
      if (const auto* reference = std::get_if<PhaseCallReference>(&operand.owner)) record(*reference);
      for (const auto& ancestor : operand.ancestors) record(ancestor);
    }
    const bool complete = std::ranges::all_of(found, [](auto seen) { return seen != 0; });
    return complete;
  };
  const auto covers_arguments = [&](std::span<const PhaseSelectionOperand> operands) {
    if (earlier_arguments.empty()) return true;
    std::vector<UseId> adopted;
    for (const auto& row : operands) {
      for (const auto& argument : row.operands) {
        if (!argument.first) continue;
        if (adopted.size() == adopted.capacity()) {
          const auto previous = adopted.capacity();
          RequireTree(GrowSyntax(adopted, 1), TreeStructureError::kResourceLimit);
        }
        adopted.push_back(argument.argument);
      }
    }
    std::ranges::sort(adopted);
    const bool covered = std::ranges::all_of(earlier_arguments, [&](const auto& argument) {
      return std::binary_search(adopted.begin(), adopted.end(), argument.argument);
    });
    return covered;
  };
  if (discover) {
    {
      auto operands = replay(OperandSelections::Mode::kDiscover);
      // Repairing a checked call can expose both a private array input and
      // an unrelated selection that displaces an already sealed branch.
      // Rediscover just the required array inputs with the original branches.
      // The same scope, occurrence, dependency and replay checks still apply.
      bool compatible = keeps_sealed(operands);
      if (!compatible && !requires_discovery && HasArraySelections(plan) &&
          std::ranges::any_of(operands, [&](const PhaseSelectionOperand& row) {
            return row.input && SelectedArrayInput(plan, *row.input) == row.value &&
                (plan.logical_values.empty() || !plan.logical_values[row.value.value]);
          })) {
        std::vector<PhaseSelectionOperand>{}.swap(operands);
        operands = replay(OperandSelections::Mode::kArrayInputs);
        compatible = keeps_sealed(operands);
      }
      if (compatible && covers_arms(operands) && covers_references(operands) &&
          covers_arguments(operands) && AdoptLiteralFieldSelections(graph, plan.literal_fields, operands)) {
        // Publish the newly complete phi arms together with the refreshed
        // sealed executions from the same replay.
        if (operands.size() > plan.phase_selections.size()) {
          auto existing = plan.phase_selections.begin();
          for (const auto& operand : operands) {
            if (existing == plan.phase_selections.end() || existing->branch != operand.branch) continue;
            AdoptSelectionPrefix(plan, *existing++, operand);
          }
          ApplyPhaseSelections(graph, plan, std::move(operands));
        } else refresh_sealed(operands);
        return true;
      }
    }
    // Another group's ownership may rely on an uncommitted discovery. Drop
    // that proposal, reuse the CFG regions and keep the checked operand repair
    // whenever replay can still prove the previously sealed placements.
    if (requires_discovery) return false;
  }
  auto operands = replay(OperandSelections::Mode::kReplay);
  if (!keeps_sealed(operands) || !AdoptLiteralFieldSelections(graph, plan.literal_fields, operands)) return false;
  refresh_sealed(operands);
  return true;
}
bool RefreshPhaseSelectionExecutions(const ValueProgram& graph, EvaluationPlan& plan,
    bool discover, std::span<const StagedPhiArm> required_arms) {
  return RefreshPhaseSelectionExecutions(graph, plan, discover, required_arms, {});
}
bool RefreshPhaseSelectionExecutions(const ValueProgram& graph, EvaluationPlan& plan,
    bool discover) {
  return RefreshPhaseSelectionExecutions(graph, plan, discover, {});
}
static RetainedArmTrial VerifySelectionPublication(const ValueProgram& graph, EvaluationPlan& plan,
    SelectionPublication& publication, const ForOfEvaluationInput* for_of,
    const ExceptionRegions* exception_regions) {
  ExceptionCopyEmission emission;
  const auto verified = VerifyEvaluationForFlow(graph, plan,
      EvaluationFlow::kPhased, for_of, exception_regions, &emission);
  if (std::holds_alternative<std::uint64_t>(verified)) {
    plan.exception_emission = std::move(emission);
    publication.Accept();
    return RetainedArmTrial::kPublished;
  }
  return RetainedArmTrial::kRefused;
}
static RetainedArmTrial PublishVerifiedSelections(const ValueProgram& graph, EvaluationPlan& plan,
    std::vector<PhaseSelectionOperand> operands, std::size_t saved_count, const ForOfEvaluationInput* for_of, const ExceptionRegions* exception_regions,
    std::optional<OpId> retained_call = {}, bool require_complete_references = false) {
  SelectionPublication publication(plan, saved_count);
  if (retained_call) publication.Assign(plan.operations[retained_call->value],
      OpEvaluation{EvaluationKind::kRoot, {}, TemporaryReason::kCrossRegionValue});
  ApplyPhaseSelections(graph, plan, std::move(operands), &publication);
  if (require_complete_references) {
    // With a shared arm snapshot, keep the existing fallback unless this
    // single transaction resolves every native Reference placement.
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const OpId call{static_cast<std::uint32_t>(i)};
      if (!NeedsMemberReference(graph, plan, call)) continue;
      if (const auto property = MemberProperty(graph, plan, call);
          property && !PhasedMemberReferencePlaced(graph, plan, call, *property))
        return RetainedArmTrial::kDeferred;
    }
  }
  return VerifySelectionPublication(graph, plan, publication, for_of, exception_regions);
}
bool TryResultSavedSelections(const ValueProgram& graph, EvaluationPlan& plan, const ForOfEvaluationInput* for_of, const ExceptionRegions* exception_regions,
    SavedSelectionReplay mode, SavedSelectionExposure& exposure) {
  Require(plan.result_saved && plan.result_saved->selection_prefixes);
  if (plan.phase_selection_placement == PhaseSelectionPlacement::kStatements) return false;
  const auto& roots = plan.result_saved->composition.roots;
  const auto borrowed = [&](OpId op) {
    return std::binary_search(roots.begin(), roots.end(), op);
  };
  const auto borrows = [&](const PhaseSelectionOperand& row) {
    return borrowed(row.branch) || std::ranges::any_of(row.prefix, borrowed) ||
        std::ranges::any_of(row.operands, [&](const auto& operand) { return borrowed(operand.producer); }) ||
        std::ranges::any_of(row.ancestors, [&](const auto& ancestor) { return borrowed(ancestor.call); });
  };
  std::vector<PhaseSelectionOperand> operands;
  SavedSelectionExposure discovered;
  {
    std::optional<ReferenceArguments> arguments;
    std::vector<OpId> literal_roots;
    const auto regions = FindPhasedPhiSelections(graph, plan, &arguments, nullptr, &literal_roots);
    if (regions.empty()) return false;
    std::vector<std::optional<WorkBlockId>> joins;
    for (const auto& row : plan.phase_selections) {
      if (!row.composed_join) continue;
      joins.resize(graph.uses.size());
      IncludeSealedJoins(plan, joins);
      break;
    }
    OperandSelections proof(graph, plan, regions, literal_roots, arguments ? &*arguments : nullptr);
    operands = proof.CheckAll(regions, arguments, joins,
        mode == SavedSelectionReplay::kDiscover ? OperandSelections::Mode::kDiscover : OperandSelections::Mode::kReplay);
    if (arguments && mode == SavedSelectionReplay::kDiscover) {
      // Match newly covered calls to exact field-prefix occurrences. A test
      // can retain several observations even when its selected result has
      // one field use. The existing argument forest supplies the outer call.
      const bool unplanned_fields = plan.literals && !plan.literals->objects.empty() &&
          plan.literal_fields.objects.empty();
      std::vector<OpId> prefix_calls;
      const auto pending_eager_argument = [&](const PhaseSelectionOperand& row) {
        return row.input && std::holds_alternative<OpId>(row.owner) && row.Consumer() != row.execution &&
            arguments->PendingArgumentCall(graph, plan, graph.uses[row.input->value]) == row.execution;
      };
      const auto note = [&](const PhaseCallReference& reference) {
        if (PhasedMemberReferencePlaced(graph, plan, reference.call, reference.callee)) return;
        const auto owner = discovered.reference ? std::nullopt : arguments->ArgumentCall(reference.call);
        if (owner && *owner != reference.call) {
          const auto property = MemberProperty(graph, plan, *owner);
          discovered.reference = property && !PhasedMemberReferencePlaced(graph, plan, *owner, *property);
        }
        if (unplanned_fields || !discovered.reference) {
          const auto capacity = prefix_calls.capacity();
          RequireTree(GrowSyntax(prefix_calls, 1), TreeStructureError::kResourceLimit);
          prefix_calls.push_back(reference.call);
        }
      };
      for (const auto& row : operands) {
        if (const auto* reference = std::get_if<PhaseCallReference>(&row.owner)) note(*reference);
        for (const auto& ancestor : row.ancestors) note(ancestor);
        // A saved predicate operand can complete an eager argument even
        // when that selection did not itself place a call Reference.
        if (!discovered.reference && pending_eager_argument(row)) discovered.reference = borrows(row);
      }
      if (!prefix_calls.empty() && (!discovered.reference || unplanned_fields)) {
        const auto search = std::bit_width(prefix_calls.size());
        std::ranges::sort(prefix_calls);
        const auto repaired = [&](OpId operation) {
          return std::ranges::binary_search(prefix_calls, operation);
        };
        const auto has_repaired_prefix = [&](const PhaseSelectionOperand& row) {
          return std::ranges::any_of(row.prefix, repaired) ||
              std::ranges::any_of(row.condition_prefixes, [&](const auto& entry) { return repaired(entry.operation); });
        };
        // The value ancestry ends at a predicate. The checked prefix still
        // names the call whose newly placed Reference completes that test.
        if (!discovered.reference) discovered.reference = std::ranges::any_of(operands, [&](const auto& row) {
          return pending_eager_argument(row) && has_repaired_prefix(row);
        });
        discovered.literal_fields = unplanned_fields && std::ranges::any_of(operands, [&](const auto& row) {
          if (!row.input) return false;
          const bool direct_field = IsStagedLiteral(&*plan.literals, row.Consumer());
          if (!direct_field && !IsStagedLiteral(&*plan.literals, row.execution)) return false;
          const auto input = direct_field ? row.input : proof.ExecutionInput(row);
          if (!input) return false;
          const auto& use = graph.uses[input->value];
          if (use.role != OperandRole::kStoredValue || !arguments->PendingArgumentCall(graph, plan, use)) return false;
          // A newly placed call can supply the field through its existing
          // eager operands, just as a recovered test can supply its prefix.
          return repaired(row.Consumer()) || has_repaired_prefix(row);
        });
      }
    }
  }
  std::size_t matched = 0;
  auto sealed = plan.phase_selections.begin();
  auto saved_count = plan.saved_selections.size();
  bool uses_saved_root = false;
  const auto absorbed = [&](OpId id) {
    return plan.result_saved->original[id.value] != plan.operations[id.value];
  };
  std::vector<OpId> execution_roots;
  const auto retains_selection = [&](const PhaseSelectionOperand& old, const PhaseSelectionOperand& row) {
    if (old == row) return true;
    if (std::tie(old.owner, old.branch, old.value, old.input, old.transport,
                 old.prefix_dispatch, old.saved, old.transport_origin,
                 old.composed_join, old.copy_arms, old.separate_stages, old.stages_literal_operand,
                 old.staged_ancestors, old.trailing) !=
        std::tie(row.owner, row.branch, row.value, row.input, row.transport,
                 row.prefix_dispatch, row.saved, row.transport_origin,
                 row.composed_join, row.copy_arms, row.separate_stages, row.stages_literal_operand,
                 row.staged_ancestors, row.trailing)) return false;
    if (old.execution != row.execution) {
      // The saved composition already proved that this original result is
      // evaluated by its enclosing operand. Replay the selection under that
      // exact root while retaining its input and original dispatch checks.
      if (execution_roots.empty()) execution_roots = IndexPhaseInlineRoots(graph, plan);
      if (execution_roots[old.execution.value] != row.execution) return false;
      uses_saved_root = true;
      discovered.reference |= ReferenceArguments::PendingProperty(graph, plan, row.execution).has_value();
    }
    // A saved call can complete an earlier argument of an enclosing
    // Reference. Keep the existing selection and append its newly proved
    // ancestors and their operands in the same order as discovery.
    const auto keeps = [&](const auto& before, const auto& after) {

      return before.size() <= after.size() &&
          std::ranges::equal(before, std::span(after).first(before.size()));
    };
    if (!keeps(old.ancestors, row.ancestors) || !keeps(old.operands, row.operands)) return false;
    // The fresh selection replay must preserve the original order of all
    // roots except the ones already verified inside the saved expression.
    auto prefix = old.prefix | std::views::filter([&](OpId id) { return !absorbed(id); });
    auto conditions = old.condition_prefixes | std::views::filter(
        [&](const ConditionPrefix& entry) { return !absorbed(entry.operation); });
    if (!std::ranges::equal(prefix, row.prefix) || !std::ranges::equal(conditions, row.condition_prefixes)) return false;
    uses_saved_root |= old.prefix.size() != row.prefix.size() ||
        old.condition_prefixes.size() != row.condition_prefixes.size();
    return true;
  };
  for (const auto& row : operands) {
    while (sealed != plan.phase_selections.end() && sealed->branch < row.branch) ++sealed;
    if (sealed != plan.phase_selections.end() && sealed->branch == row.branch) {
      ++matched;
      if (!retains_selection(*sealed, row)) return false;
      // A published prefix or operand can extend its interval through a
      // verified first save while keeping the same operation and owner.
      uses_saved_root = uses_saved_root || borrows(row);
      ++sealed;
      continue;
    }
    saved_count += row.saved;
    uses_saved_root |= borrows(row);
  }
  if (!uses_saved_root) return false;
  if (matched != plan.phase_selections.size()) {
    if (mode != SavedSelectionReplay::kDiscover) return false;
    // Discovery groups all candidates, so an unrelated tentative owner
    // can hide an existing selection. Preserve omitted rows for the trial.
    // Only independent replay of the combined plan can commit them.
    std::vector<PhaseSelectionOperand> combined;
    combined.reserve(operands.size() + (plan.phase_selections.size() - matched));
    std::set_union(std::make_move_iterator(operands.begin()), std::make_move_iterator(operands.end()),
        plan.phase_selections.begin(), plan.phase_selections.end(), std::back_inserter(combined),
        [](const auto& a, const auto& b) { return a.branch < b.branch; });
    operands = std::move(combined);
  }
  SelectionPublication publication(plan, saved_count);
  if (!plan.phase_prefixes.empty()) for (const auto& operand : plan.result_saved->composition.operands) {
    publication.Assign(plan.phase_prefixes[operand.producer.value], std::optional<OpId>{});
  }
  ApplyPhaseSelections(graph, plan, std::move(operands), &publication);
  const bool published = VerifySelectionPublication(graph, plan, publication, for_of, exception_regions) == RetainedArmTrial::kPublished;
  if (published) exposure = discovered;
  return published;
}
bool ExtendResultSavedSelections(const ValueProgram& graph, EvaluationPlan& plan, const ForOfEvaluationInput* for_of, const ExceptionRegions* exception_regions, SavedSelectionExposure exposure) {
  Require(plan.result_saved && plan.result_saved->selection_prefixes);
  // Discovery can have just admitted a complete inner Reference, leaving
  // its invocation root available to a previously unplaced enclosing call.
  const auto has_enclosing_reference = [&] {
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const OpId call{static_cast<std::uint32_t>(i)};
      if (!NeedsMemberReference(graph, plan, call)) continue;
      const auto property = MemberProperty(graph, plan, call);
      if (!property || PhasedMemberReferencePlaced(graph, plan, call, *property)) continue;
      const auto& op = graph.ops[i];
      for (std::uint32_t ordinal = 0; ordinal < op.use_count; ++ordinal) {
        const UseId input{op.first_use.value + ordinal};
        if (graph.uses[input.value].role != OperandRole::kArgument) continue;
        const auto inner = EvaluationProducer(graph, plan, input);
        if (!inner || plan.operations[inner->value].kind != EvaluationKind::kRoot) continue;
        const auto callee = MemberProperty(graph, plan, *inner);
        if (callee && plan.phase_references[callee->value] == graph.ops[inner->value].first_use) return true;
      }
    }
    return false;
  };
  if (!exposure.reference && !exposure.literal_fields && !has_enclosing_reference()) return false;
  auto& saved = *plan.result_saved;
  SelectionPublication publication(plan);
  // A completed test can now supply a field's full interval. Reuse the field
  // forest exactly once on that changed premise, then verify the proposed
  // enclosing Reference with the new forest in the same transaction.
  if (exposure.literal_fields) {
    publication.DeriveLiteralFields(graph);
    if (plan.literal_fields.objects.empty() && !exposure.reference && !has_enclosing_reference()) return false;
  }
  {
    const auto extension = PlanResultSavedExpressions(graph, plan, saved.stages);
    if (extension.roots.empty()) return false;
    const auto count = saved.composition.roots.size() + extension.roots.size();
    ResultSavedComposition combined;
    combined.roots.resize(count);
    // A root can already own earlier saved operands. Replay its extended
    // tree once, with the original and new placements in the same proof.
    const auto roots = std::ranges::set_union(saved.composition.roots, extension.roots, combined.roots.begin());
    combined.roots.erase(roots.out, combined.roots.end());
    const auto old = std::span(saved.composition.operands);
    combined.operands.resize(old.size() + extension.operands.size());
    std::ranges::copy(old, combined.operands.begin());
    std::ranges::copy(extension.operands, combined.operands.begin() + old.size());
    for (const auto& edge : extension.operands) {
      auto& placement = plan.operations[edge.producer.value];
      if (placement != saved.original[edge.producer.value]) return false;
      publication.Assign(placement, edge.placement);
    }
    publication.Composition(std::move(combined));
  }
  publication.ProjectLiteralFields(graph);
  SavedLiteralFieldPrefixes fields(plan.literal_fields);
  fields.Absorb(plan);
  {
    // Remap just the execution anchors using the new operand ownership.
    // The independent replay below rederives the complete selection rows.
    const auto roots = IndexPhaseInlineRoots(graph, plan);
    for (auto& row : plan.phase_selections) {
      publication.Assign(row.execution, roots[row.execution.value]);
    }
  }
  if (VerifySelectionPublication(graph, plan, publication, for_of, exception_regions) != RetainedArmTrial::kPublished) return false;
  fields.Accept();
  return true;
}
RetainedArmTrial TryRetainedCopyArms(const ValueProgram& graph, EvaluationPlan& plan, OpId missing_call, const ForOfEvaluationInput* for_of, const ExceptionRegions* exception_regions,
    RetainedArmStage stage) {
  if (!plan.phis || plan.phase_prefix_domain != PhasePrefixDomain::kSelection ||
      plan.exception_stage_domain != ExceptionStageDomain::kUniform ||
      plan.phase_selection_placement == PhaseSelectionPlacement::kStatements) return RetainedArmTrial::kRefused;
  // Most unresolved methods have no retained producer in any normal
  // parallel copy bundle. Use the existing schedules before walking arms.
  const bool has_copy_source = std::any_of(plan.phis->bundles.begin(), plan.phis->bundles.end(),
      [&](const PhiBundle& bundle) {
        const auto* edge = std::get_if<EdgeId>(&bundle.incoming);
        if (!edge || graph.edges[edge->value].kind == FlowEdgeKind::kException)
          return false;
        return std::any_of(bundle.schedule.steps.begin(), bundle.schedule.steps.end(), [&](const CopyStep& step) {
          const auto* source = std::get_if<ValueOperand>(&step.source);
          if (!source) return false;
          const auto resolved = ResolveEvaluationOperand(plan, *source);
          const auto* value = std::get_if<ValueId>(&resolved);
          const auto* origin = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
          return origin && plan.operations[origin->op.value].kind == EvaluationKind::kRoot &&
              HasRetainedEvaluationValue(graph, plan, *value);
        });
      });
  if (!has_copy_source) return RetainedArmTrial::kRefused;
  Require(!plan.retained_copy_arms);
  struct RetainedCopyPlacement {
    bool& mode;
    bool adopted = false;
    ~RetainedCopyPlacement() { mode = adopted; }
  } placement{plan.retained_copy_arms};
  plan.retained_copy_arms = true;
  OperandSelections::StagedArmRequest independent_arm{missing_call};
  const auto staged = stage == RetainedArmStage::kIndependent ? &independent_arm : nullptr;
  std::vector<PhaseSelectionOperand> operands;
  {
    std::optional<ReferenceArguments> arguments;
    std::vector<OpId> literal_roots;
    const auto regions = FindPhasedPhiSelections(graph, plan, &arguments, nullptr, &literal_roots);
    if (std::none_of(regions.begin(), regions.end(), [&](const SelectionRegion& region) {
          return region.copy_arms && !region.arm_effects.empty();
        })) return RetainedArmTrial::kRefused;
    std::vector<std::optional<WorkBlockId>> joins;
    for (const auto& row : plan.phase_selections) {
      if (!row.composed_join) continue;
      joins.resize(graph.uses.size());
      IncludeSealedJoins(plan, joins);
      break;
    }
    OperandSelections proof(graph, plan, regions, literal_roots, arguments ? &*arguments : nullptr);
    operands = proof.CheckAll(regions, arguments, joins, OperandSelections::Mode::kDiscover, staged);
  }
  if (operands.size() <= plan.phase_selections.size()) return RetainedArmTrial::kRefused;
  auto sealed = plan.phase_selections.begin();
  auto saved_count = plan.saved_selections.size();
  bool covers = false;
  std::optional<OpId> retained_call;
  const auto& emission = plan.exception_emission;
  const auto stage_group = !plan.result_saved && missing_call.value < emission.entries.size() &&
      plan.operations[missing_call.value].kind == EvaluationKind::kInline ?
      emission.entries[missing_call.value] : std::nullopt;
  for (auto& row : operands) {
    if (sealed != plan.phase_selections.end() && sealed->branch <= row.branch) {
      if (*sealed != row) return RetainedArmTrial::kRefused;
      ++sealed;
      continue;
    }
    saved_count += row.saved;
    if (!row.copy_arms) continue;
    const auto* direct = std::get_if<PhaseCallReference>(&row.owner);
    covers |= (direct && direct->call == missing_call) ||
        std::ranges::any_of(row.ancestors, [&](const auto& ancestor) {
          return ancestor.call == missing_call;
        });
    const auto* reference = row.StagedCall();
    if (!reference || reference->call != missing_call || !stage_group || !direct) continue;
    const auto& stage = emission.groups[*stage_group];
    if (stage.root == missing_call || stage.root != row.execution ||
        stage.position != StagePosition::kPrefix || !stage.count) continue;
    // A certified ancestor can carry the later snapshot inside this
    // expression. Otherwise the enclosing root would stage before the
    // selected arguments. Retain the invocation result at its original
    // Commit and recheck the selected execution owner in the same replay.
    Require(row.staged_ancestors <= row.ancestors.size());
    const auto ancestors = std::span(row.ancestors).first(row.staged_ancestors);
    if (std::any_of(ancestors.begin(), ancestors.end(), [&](const auto& ancestor) {
          return ancestor.call == stage.root;
        })) continue;
    retained_call = missing_call;
    row.execution = missing_call;
  }
  if (!covers || sealed != plan.phase_selections.end()) return RetainedArmTrial::kRefused;
  const bool require_complete_references = staged && !staged->proved;
  const auto result = PublishVerifiedSelections(graph, plan, std::move(operands), saved_count, for_of, exception_regions, retained_call, require_complete_references);
  if (result != RetainedArmTrial::kPublished) return result;
  placement.adopted = true;
  return RetainedArmTrial::kPublished;
}
[[noreturn]] static void RejectSelection(const ValueProgram& graph, const EvaluationPlan& plan,
                                         std::size_t index) {
  const auto branch = plan.phase_selections[index].branch;
  Require(branch.value < graph.ops.size());
  throw EvaluationFailure{EvaluationError::kOwnership,
      EvaluationAt(graph, plan, branch, EvaluationObligation::kLogicalInput)};
}
static void VerifySelectionPlacement(const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const PhaseSelectionOperand> expected_operands) {
  enum class BranchPlacement : std::uint8_t { kNone, kValue, kArm, kForwardedArm };
  std::vector<BranchPlacement> branches;
  std::vector<std::uint8_t> values, transports, prefixes;
  values.resize(graph.values.size());
  transports.resize(graph.ops.size()); branches.resize(graph.ops.size());
  prefixes.resize(graph.ops.size());
  std::vector<std::uint8_t> references; references.resize(graph.ops.size());
  for (std::size_t index = 0; index < expected_operands.size(); ++index) {
    const auto* expected = &expected_operands[index];
    if (plan.phase_selections[index] != *expected) RejectSelection(graph, plan, index);
    const auto reference = [&](PhaseCallReference binding) {
      const auto callee = binding.callee.value;
      Require(plan.phase_references[callee] == graph.ops[binding.call.value].first_use &&
          plan.operations[callee].kind == EvaluationKind::kInline &&
          plan.operations[callee].consumer == plan.phase_references[callee] && !plan.operations[callee].temporary);
      references[callee] = 1;
    };
    if (const auto* binding = std::get_if<PhaseCallReference>(&expected->owner)) reference(*binding);
    for (const auto& ancestor : expected->ancestors) reference(ancestor);
    for (const auto& operand : expected->operands) {
      const auto id = operand.producer.value;
      Require(plan.phase_references[id] == operand.argument && !references[id] &&
          plan.operations[id] == OpEvaluation{EvaluationKind::kInline, operand.argument, {}});
      references[id] = 1;
    }
    const auto* arm = std::get_if<PhaseSelectionArm>(&expected->owner);
    if (expected->input) {
      Require(!values[expected->value.value]); values[expected->value.value] = 1;
      Require(plan.logical_values[expected->value.value] == expected->branch);
    }
    const auto& branch = plan.operations[expected->branch.value];
    const auto input = expected->transport ? graph.ops[expected->transport->value].first_use : expected->input;
    branches[expected->branch.value] = arm
        ? (input ? BranchPlacement::kForwardedArm : BranchPlacement::kArm) : BranchPlacement::kValue;
    for (const auto prefix : expected->prefix) {
      Require(!prefixes[prefix.value] && plan.phase_prefixes[prefix.value] == expected->branch &&
          plan.operations[prefix.value].kind == EvaluationKind::kRoot);
      prefixes[prefix.value] = 1;
    }
    for (const auto tail : expected->trailing) {
      Require(!prefixes[tail.value] && plan.phase_prefixes[tail.value] == expected->branch &&
          plan.operations[tail.value].kind == EvaluationKind::kRoot);
      prefixes[tail.value] = 1;
    }
    for (const auto& prefix : expected->condition_prefixes) {
      const auto id = prefix.operation.value;
      Require(!prefixes[id] && plan.phase_prefixes[id] == prefix.branch && plan.operations[id].kind == EvaluationKind::kRoot);
      prefixes[id] = 1;
    }
    if (expected->transport) {
      const auto op = expected->transport->value;
      Require(!transports[op] && plan.phase_transports[op] == expected->input &&
          plan.operations[op].kind == EvaluationKind::kInline &&
          plan.operations[op].consumer == expected->input && !plan.operations[op].temporary);
      transports[op] = 1;
    }
    if (arm) Require(plan.phase_children[expected->branch.value] == arm->parent && !expected->transport);
    else Require(!plan.phase_children[expected->branch.value] && input);
    Require(branch.kind == (input ? EvaluationKind::kLogicalValue : EvaluationKind::kRoot) &&
        branch.consumer == input && !branch.temporary);
  }
  for (std::size_t i = 0; i < values.size(); ++i) { Require(plan.logical_values[i].has_value() == (values[i] != 0)); }
  for (std::size_t i = 0; i < transports.size(); ++i) {
    Require(plan.phase_transports[i].has_value() == (transports[i] != 0));
    Require(plan.phase_prefixes[i].has_value() == (prefixes[i] != 0));
    Require(plan.phase_references[i].has_value() == (references[i] != 0));
    const bool forwarded = branches[i] == BranchPlacement::kForwardedArm;
    Require((plan.operations[i].kind == EvaluationKind::kLogicalValue) ==
        (forwarded || branches[i] == BranchPlacement::kValue));
    Require(plan.phase_children[i].has_value() == (forwarded || branches[i] == BranchPlacement::kArm));
  }
}
void VerifyPhaseSelectionOperands(const ValueProgram& graph, const EvaluationPlan& plan) {
  Require(plan.phase_selection_placement != PhaseSelectionPlacement::kStatements ||
      (plan.phase_selections.empty() && plan.phase_selection_controls.empty()));
  std::optional<WorkBlockId> previous;
  for (const auto& control : plan.phase_selection_controls) {
    Require(control.header.value < graph.blocks.size() && (!previous || *previous < control.header));
    Require(!control.join || (plan.phase_selection_placement == PhaseSelectionPlacement::kValueRegions &&
        control.join->value < graph.blocks.size()));
    previous = control.header;
  }
  Require(plan.logical_values.empty() || plan.logical_values.size() == graph.values.size());
  {
    std::vector<ValueId> saved;
    for (const auto& selected : plan.phase_selections) {
      Require(selected.transport_origin.has_value() == selected.transport.has_value());
      if (selected.saved) saved.push_back(selected.value);
    }
    std::sort(saved.begin(), saved.end());
    Require(saved == plan.saved_selections);
  }
  if (plan.phase_selections.empty()) {
    Require(plan.logical_values.empty() && plan.phase_transports.empty() && plan.phase_prefixes.empty() && plan.phase_references.empty() && plan.phase_children.empty());
    for (const auto& op : plan.operations) { Require(op.kind != EvaluationKind::kLogicalValue); }
    return;
  }
  Require(!plan.logical_values.empty() && plan.phase_transports.size() == graph.ops.size() &&
      plan.phase_prefixes.size() == graph.ops.size() && plan.phase_references.size() == graph.ops.size() && plan.phase_children.size() == graph.ops.size());
  std::vector<PhaseSelectionOperand> expected_operands;
  {
    std::optional<ReferenceArguments> arguments;
    std::vector<OpId> literal_roots;
    const auto regions = FindPhasedPhiSelections(graph, plan, &arguments, nullptr, &literal_roots);
    std::vector<std::optional<WorkBlockId>> joins;
    for (const auto& selected : plan.phase_selections) {
      if (!selected.composed_join) continue;
      Require(selected.ComposedReference() && selected.input && selected.input->value < graph.uses.size());
      if (joins.empty()) joins.resize(graph.uses.size());
      Require(!joins[selected.input->value]);
      joins[selected.input->value] = selected.composed_join->block;
    }
    OperandSelections proof(graph, plan, regions, literal_roots, arguments ? &*arguments : nullptr);
    expected_operands = proof.CheckAll(regions, arguments, joins, OperandSelections::Mode::kReplay);
    std::size_t mismatch = 0;
    if (!RetainSealedSelections(plan, expected_operands, &mismatch)) RejectSelection(graph, plan, mismatch);
  }
  // The independent placement check needs only the replayed operand rows.
  // Region, argument, join and search storage expire before its census.
  VerifySelectionPlacement(graph, plan, expected_operands);
  std::vector<PhaseSelectionOperand>{}.swap(expected_operands);
}
}  // namespace abcd::source
