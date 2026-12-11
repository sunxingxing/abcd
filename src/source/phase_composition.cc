// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phase_composition.h"

#include <algorithm>
#include <functional>

#include "assignment_values.h"
#include "call_plan.h"
#include "cell_evaluation.h"
#include "checked_read_event.h"
#include "literal_field_forest.h"
#include "literal_reference_view.h"
#include "logical_evaluation.h"
#include "logical_regions.h"
#include "phase_corridor.h"
#include "phase_snapshot_reads.h"
#include "exception_result_stages.h"
#include "for_of_evaluation.h"
#include "phase_predicate_prefix.h"
#include "recovery_scratch.h"
#include "reference_arguments.h"

namespace abcd::source {
namespace {
using namespace analysis;
void Require(bool condition) { if (!condition) throw EvaluationError::kOrder; }
// A backward scan position: ops [0, end) of block remain to be examined.
struct Cursor {
  WorkBlockId block;
  std::uint32_t end = 0;
};
// The first thing met when scanning backwards along single-entry, copy-free
// normal steps: an ordered event, the start of a committed selection's join,
// or anything else (a merge, a copy, a catch block), which blocks composition.
struct Stop {
  enum class Kind : std::uint8_t { kBlocked, kEvent, kJoin, kMerge } kind = Kind::kBlocked;
  OpId op;
  std::size_t region = 0;
  Cursor after;
};
struct Frame {
  OpId op;
  std::uint32_t ordinal = 0;
};
enum class Mode : std::uint8_t { kBuild, kVerify };
enum class ReferenceProof : std::uint8_t { kComplete, kArgumentSuffix, kEarlierOperand };
struct PendingCheckedArguments {
  std::vector<OpId> suffixes;
  std::vector<OpId> earlier;
};
struct ReferenceComposition {
  bool repaired : 1 = false;
  bool pending : 1 = false;
  bool needs_selection : 1 = false;
  bool checked_argument_selection : 1 = false;
};
struct DeferredArgumentReferences {
  std::vector<OpId> roots;
  std::vector<PhaseCallReference> calls;
  std::vector<PhaseArgumentOperand> earlier;
  bool has_independent_roots = false;
};
enum class CompositionCoverage : std::uint8_t { kNone, kRoot, kDeferred };
struct NativeLiteralField { OpId allocation, last; };
// Both regular and checked compositions can consume the same independently
// verified update as one operand. Cover its internal events only after the
// owning composition has been verified.
void MaskMemberUpdates(const EvaluationPlan& plan, std::span<std::uint8_t> mask,
    TreeCheckBudget& budget) {
  const auto& owners = MemberUpdates(plan).owned;
  for (std::size_t i = 0; i < owners.size(); ++i) {
    budget.Step();
    if (owners[i] && mask[owners[i]->value]) mask[i] = 1;
  }
}
void MarkCellPostfixMembers(const ValueProgram& graph, const EvaluationPlan& plan, OpId carrier,
    std::span<std::uint8_t> coverage, TreeCheckBudget& budget, bool allow_overlap = false) {
  const auto cell = AbsorbedCellPostfix(graph, plan, carrier);
  if (!cell) return;
  for (const auto part : {cell->load, cell->update, cell->store}) {
    budget.Step();
    Require((!coverage[part.value] || (allow_overlap && coverage[part.value] == kComposedCellPostfixMember)) &&
        (part == cell->update || !plan.operations[part.value].consumer));
    coverage[part.value] = kComposedCellPostfixMember;
  }
}
template <class T>
std::size_t Storage(const std::vector<T>& values) {
  return values.capacity() * sizeof(T);
}
class Composition {
 public:
  Composition(const ValueProgram& graph, const EvaluationPlan& plan, TreeCheckBudget& budget, bool checked = false, bool transitive = false, const ExceptionResultStages* normal = nullptr,
      bool propose_native_fields = false, bool checked_staged_arguments = false,
      std::optional<ReferenceArguments>* argument_ancestry = nullptr)
      : graph_(graph), plan_(plan), budget_(budget), phase_budget_(budget.Remaining()),
        corridors_(normal ? PhaseCorridors(graph, plan, phase_budget_, *normal, normal->entry,
            PhaseLiteralIntervals::kInclude, checked ? CheckedReadFusion::kCompose : CheckedReadFusion::kStandalone) :
            PhaseCorridors(graph, plan, phase_budget_, PhaseLiteralIntervals::kInclude,
            checked ? CheckedReadFusion::kCompose : CheckedReadFusion::kStandalone)), checked_mode_(checked), transitive_(transitive) {
    phase_budget_.AccountStorage(budget);
    if (transitive && !checked && !normal && (propose_native_fields ||
        std::any_of(plan.phase_compositions.begin(), plan.phase_compositions.end(), [&](OpId root) {
          budget.Step(); return IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, root);
        }))) IndexNativeFields(propose_native_fields);
    accounted_work_ = phase_budget_.Cost().work; budget.Step(accounted_work_);
    if (normal) {
      snapshot_reads_.emplace(graph, plan, normal->entry, budget);
      budget.Array(saved_, graph.ops.size());
    }
    std::optional<ReferenceArguments> saved_arguments;
    regions_ = FindPhasedPhiSelections(graph, plan, budget,
        normal && !plan.phase_selections.empty() ? &saved_arguments : argument_ancestry);
    if (!checked || transitive) {
      // The transitive pass repairs a retained member Reference across a
      // complete argument tree. The initial pass keeps its original schedule
      // for independent construction expressions.
      // Checked composition borrows a staged argument only after that
      // construction was published independently through its eager owner.
      // Saved-result composition already has an eager-argument interval
      // proof. Preserve its literal domain when also checking guarded reads.
      const auto domain = checked && !normal ? (checked_staged_arguments ?
          LiteralReferenceDomain::kNativeWithStagedArguments : LiteralReferenceDomain::kNativeExpressions) :
          transitive ? LiteralReferenceDomain::kEagerArguments : LiteralReferenceDomain::kMemberCalls;
      literal_atoms_ = IndexLiteralReferences(graph, plan, budget, &literal_members_, domain, &nested_literal_intervals_);
    }
    const auto roots = IndexPhaseInlineRoots(graph, plan, budget);
    budget.Array(region_of_, graph.ops.size()); budget.Array(join_of_, graph.blocks.size());
    budget.Array(shared_join_, graph.blocks.size());
    for (std::size_t i = 0; i < regions_.size(); ++i) {
      budget.Step(); const auto branch = regions_[i].branch;
      region_of_[branch.value] = i;
      if (!Committed(branch)) continue;
      auto& join = join_of_[regions_[i].join.value];
      if (join) shared_join_[regions_[i].join.value] = 1;
      join = i;
    }
    // A selected predicate input belongs to the actual inline/prefix owner,
    // independently of whether printing needs a saved temporary. Canonical
    // condition branches map back to their sealed selection certificate.
    std::vector<std::optional<std::size_t>> conditions;
    budget.Array(conditions, graph.ops.size());
    budget.Array(predicate_parent_, regions_.size());
    budget.Array(selection_spans_, regions_.size());
    budget.Array(span_stack_, regions_.size());
    for (std::size_t i = 0; i < regions_.size(); ++i) {
      budget.Step(); if (!Committed(regions_[i].branch)) continue;
      conditions[regions_[i].branch.value] = i;
      for (const auto& condition : regions_[i].conditions) {
        budget.Step(); conditions[condition.branch.value] = i;
      }
    }
    for (const auto& selected : plan.phase_selections) {
      budget.Step();
      if (!selected.input || std::holds_alternative<PhaseSelectionArm>(selected.owner) ||
          !region_of_[selected.branch.value]) continue;
      // A selected argument inherits its checked call's predicate owner,
      // just as a directly inlined comparison inherits its enclosing test.
      auto root = roots[selected.Consumer().value];
      if (root.value < plan.phase_prefixes.size() && plan.phase_prefixes[root.value])
        root = *plan.phase_prefixes[root.value];
      const auto region = *region_of_[selected.branch.value];
      predicate_parent_[region] = conditions[root.value];
      if (saved_arguments && std::holds_alternative<OpId>(selected.owner)) {
        const auto& use = graph.uses[selected.input->value];
        selection_spans_[region].saved_argument = saved_arguments->PendingArgumentCall(graph, plan, use);
      }
    }
    if (saved_arguments) {
      const auto bytes = saved_arguments->RetainedBytes();
      saved_arguments.reset();
      budget.Release(bytes);
    }
    budget.Array(incoming_, graph.blocks.size()); budget.Array(outgoing_, graph.blocks.size());
    budget.Array(predecessor_, graph.blocks.size()); budget.Array(copied_, graph.edges.size());
    budget.Array(visited_, graph.blocks.size());
    for (std::size_t e = 0; e < graph.edges.size(); ++e) {
      budget.Step(); const auto& edge = graph.edges[e];
      if (edge.kind == FlowEdgeKind::kException) continue;
      ++incoming_[edge.target.value];
      const EdgeId id{static_cast<std::uint32_t>(e)};
      // Keep the return-target entry separate. Only the certified NEXT
      // continuation supplies an ordinary operand predecessor.
      const auto* returned = YieldReturnCommit(graph, plan, edge.source);
      if (returned && returned->returned == id) continue;
      ++outgoing_[edge.source.value];
      predecessor_[edge.target.value] = id;
    }
    if (plan.phis) for (const auto& bundle : plan.phis->bundles) {
      budget.Step(); if (const auto* edge = std::get_if<EdgeId>(&bundle.incoming)) copied_[edge->value] |= !bundle.schedule.steps.empty();
    }
    // Literal intervals and phased object operands retain their own proofs.
    // The transitive repair may consume a verified module read, including
    // its paired guard, as part of an original constructor/argument tree.
    // Compose proves the original read/guard order and catch state; Eligible
    // proves the source read has one actual observation.
    budget.Array(excluded_, graph.ops.size());
    if (plan.literals) for (const auto& literal : plan.literals->objects) {
      budget.Step(); if (literal.allocation.value < excluded_.size()) excluded_[literal.allocation.value] = 1;
    }
    for (const auto& pair : plan.guarded_reads) { budget.Step(); excluded_[pair.read.value] = !checked_mode_; excluded_[pair.guard.value] = 1; }
    budget.Array(module_ends_, (checked_mode_ || transitive_) && !plan.modules.empty() ? graph.ops.size() : 0);
    for (const auto& module : plan.modules) {
      budget.Step();
      const auto placement = BeforeResultComposition(plan, module.pair.read.value);
      const bool retained = ((checked_mode_ || transitive_) && placement.kind == EvaluationKind::kInline) ||
          (transitive_ && placement.kind == EvaluationKind::kRoot);
      excluded_[module.pair.read.value] = !retained;
      if (retained) module_ends_[module.pair.read.value] = module.pair.guard;
      if (module.pair.guard) excluded_[module.pair.guard->value] = 1;
    }
    for (std::size_t i = 0; i < plan.logical_objects.size(); ++i) { budget.Step(); if (plan.logical_objects[i]) excluded_[i] = 1; }
    // Events owned by a committed selection include its retained prefix and
    // predicate subtrees. A predicate snapshot executes at its verified first
    // test even when its result is also read by another test or the call arm.
    budget.Array(owner_, graph.ops.size()); budget.Array(owned_count_, graph.ops.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); const auto root = roots[i];
      std::optional<OpId> owner;
      if (root.value < plan.phase_prefixes.size() && plan.phase_prefixes[root.value]) owner = plan.phase_prefixes[root.value];
      else if (region_of_[root.value] && Committed(root)) owner = root;
      else if (const auto test = plan.phase_selections.empty() ? root :
                   PhasePredicateExecutionRoot(graph, plan, roots, root);
               test != root && conditions[test.value]) owner = regions_[*conditions[test.value]].branch;
      else if (root.value < plan.phase_references.size() && plan.phase_references[root.value]) {
        // Use the published callee/operand occurrence to include its events
        // in the same interval as the call. SelectionSpan still checks catch
        // dispatch and order of each event before absorbing the interval.
        const auto& use = graph.uses[plan.phase_references[root.value]->value];
        if (const auto* call = std::get_if<OpId>(&use.owner))
          owner = plan.phase_prefixes[roots[call->value].value];
      }
      if (!owner || !Event(OpId{static_cast<std::uint32_t>(i)})) continue;
      owner_[i] = owner; ++owned_count_[owner->value];
    }
    budget.Array(latest_, graph.ops.size());
    for (const auto& work : graph.blocks) {
      std::optional<std::uint32_t> latest;
      for (std::uint32_t i = 0; i < work.op_count; ++i) {
        budget.Step(); const auto& item = graph.ops[work.first_op.value + i];
        if (item.life == ValueLife::kLive && Event(OpId{work.first_op.value + i})) latest = i;
        latest_[work.first_op.value + i] = latest;
      }
    }
    budget.Array(entry_state_, graph.blocks.size()); budget.Array(entry_stop_, graph.blocks.size());
    budget.Admit(graph.blocks.size(), sizeof(WorkBlockId)); chain_.reserve(graph.blocks.size());
    budget.Admit(chain_.capacity() - graph.blocks.size(), sizeof(WorkBlockId));
    budget.Array(reached_, graph.ops.size());
    budget.Array(overlay_, graph.ops.size()); budget.Array(added_, graph.ops.size());
    budget.Array(valid_, graph.ops.size()); budget.Array(events_, graph.ops.size());
    budget.Array(selection_, graph.ops.size()); budget.Array(fresh_, graph.ops.size());
    budget.Array(checked_tree_, checked_mode_ ? graph.ops.size() : 0);
    budget.Array(references_, (checked_mode_ || transitive_) ? graph.ops.size() : 0);
    budget.Array(seed_, (checked_mode_ || transitive_) ? graph.ops.size() : 0);
    // The saved-result replay can consume a checked read without replacing
    // the original builder's located refusal.
    budget.Array(checked_source_, checked_mode_ && !normal ? graph.ops.size() : 0);
    budget.Array(failures_, checked_mode_ && !normal ? graph.ops.size() : 0);
    if (checked_mode_ || transitive_) for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); const OpId call{static_cast<std::uint32_t>(i)};
      if (const auto property = MemberProperty(graph, plan, call);
          property && !MemberReferenceInline(graph, plan, call, *property)) seed_[i] = property;
    }
    budget.Array(thrower_, transitive_ ? graph.ops.size() : 0);
    budget.Array(begin_, graph.ops.size()); budget.Array(last_, graph.ops.size());
    budget.Admit(graph.ops.size(), sizeof(Frame)); stack_.reserve(graph.ops.size());
    budget.Admit(stack_.capacity() - graph.ops.size(), sizeof(Frame));
    budget.Admit(graph.ops.size(), sizeof(OpId)); nodes_.reserve(graph.ops.size());
    budget.Admit(nodes_.capacity() - graph.ops.size(), sizeof(OpId));
    budget.Admit(graph.edges.size() + 2, sizeof(WorkBlockId)); queue_.reserve(graph.edges.size() + 2);
    budget.Admit(queue_.capacity() - graph.edges.size() - 2, sizeof(WorkBlockId));
  }
  // Composes one node over its operands in reverse source order. Existing
  // owned children and committed selections must fit; in kBuild an eligible
  // root child is absorbed when it fits, otherwise it keeps its snapshot.
  // Returns whether the node has a proved span (kVerify throws instead).
  bool Compose(OpId consumer, Mode mode, std::span<std::optional<WorkBlockId>> argument_joins = {},
      bool replay_local_references = false) {
    budget_.Step();
    const auto& op = graph_.ops[consumer.value];
    const bool may_throw = EvaluationMayThrow(graph_, plan_, consumer);
    const auto fail = [&]() -> bool {
      Require(mode == Mode::kBuild);
      for (std::uint32_t ordinal = 0; ordinal < op.use_count; ++ordinal) {
        budget_.Step(); const UseId use{op.first_use.value + ordinal};
        const auto link = Edge(consumer, use, false);  // Canonical, alias-resolved operand.
        if (link.producer && added_[link.producer->value]) Undo(*link.producer);
      }
      return false;
    };
    const auto module_end = module_ends_.empty() ? std::optional<OpId>{} : module_ends_[consumer.value];
    if ((checked_mode_ && GuardedInput(plan_, consumer)) || module_end) {
      // Consume BOTH original events. Next proves execution count and no
      // intervening events/copies, independently of numeric OpId/PC adjacency.
      if (!module_end && !checked_source_.empty()) checked_source_[consumer.value] = consumer;
      const auto guard = module_end.value_or(GuardedPeer(plan_, consumer).value_or(consumer));
      if (module_end && (!corridors_.SameCatch(consumer, guard) || corridors_.NeedsLocalStage(guard))) return fail();
      const auto& end = graph_.ops[guard.value];
      const auto preceding = Next({end.block, end.order});
      if (preceding.kind != Stop::Kind::kEvent || preceding.op != consumer) return fail();
      valid_[consumer.value] = events_[consumer.value] = 1;
      if (checked_mode_) checked_tree_[consumer.value] = !module_end;
      if (transitive_) {
        if (corridors_.NeedsLocalStage(guard) || !corridors_.SameCatch(consumer, guard)) return fail();
        thrower_[consumer.value] = guard;
      }
      last_[consumer.value] = guard; begin_[consumer.value] = preceding.after;
      return true;
    }
    if (const auto cell = AbsorbedCellPostfix(graph_, plan_, consumer)) {
      const auto loaded = *graph_.ops[cell->load.value].result;
      const auto updated = *graph_.ops[cell->update.value].result;
      const auto old_use = corridors_.UniqueUse(*op.result);
      if (corridors_.UniqueUse(loaded) != op.first_use ||
          corridors_.UniqueUse(updated) != graph_.ops[cell->store.value].first_use || !old_use) return fail();
      // An atom accepted as its own root would no longer prove that its
      // one old-value observation follows the original write-back.
      if (mode == Mode::kVerify && (Placement(consumer).kind != EvaluationKind::kInline ||
          Placement(consumer).consumer != old_use)) return fail();
      const auto precedes = [&](OpId first, OpId next) {
        const auto& part = graph_.ops[next.value];
        const auto stop = Next({part.block, part.order});
        return stop.kind == Stop::Kind::kEvent && stop.op == first;
      };
      if (!precedes(cell->load, cell->conversion) || !precedes(cell->conversion, cell->update) ||
          !precedes(cell->update, cell->store)) return fail();
      std::optional<OpId> throwing;
      for (const auto part : {cell->load, cell->conversion, cell->update, cell->store}) {
        budget_.Step();
        if (!EvaluationMayThrow(graph_, plan_, part)) continue;
        if (corridors_.NeedsLocalStage(part) || (throwing && !corridors_.SameCatch(*throwing, part))) return fail();
        throwing = part;
      }
      if (!transitive_ && throwing && !may_throw) return fail();
      const auto& load = graph_.ops[cell->load.value];
      valid_[consumer.value] = events_[consumer.value] = selection_[consumer.value] = 1;
      begin_[consumer.value] = {load.block, load.order};
      last_[consumer.value] = cell->store;
      if (transitive_) thrower_[consumer.value] = throwing;
      return true;
    }
    if (const auto* mutation=MemberUpdateAt(plan_,consumer)) {
      valid_[consumer.value]=events_[consumer.value]=selection_[consumer.value]=1;
      begin_[consumer.value]={graph_.ops[mutation->first.value].block,graph_.ops[mutation->first.value].order};
      last_[consumer.value]=consumer;
      if(transitive_)thrower_[consumer.value]=consumer;
      return true;
    }
    if(MemberUpdateIntrinsic(plan_,consumer))return fail();
    if (const auto* atom = LiteralAtom(consumer)) {
      // Separate verified forest boundary. The ordinary allocation exclusion
      // below is unchanged: this span includes every conditional arm, Commit
      // and exception, independently rederived by IndexLiteralReferences.
      auto thrower = atom->thrower;
      if (atom->ordered_events) {
        const auto interval = LiteralSpan(consumer, *atom);
        if (!interval) return fail();
        thrower = *interval;
      }
      valid_[consumer.value] = events_[consumer.value] =
          selection_[consumer.value] = 1;
      begin_[consumer.value] = {op.block, op.order};
      last_[consumer.value] = atom->last;
      if (transitive_) thrower_[consumer.value] = thrower;
      return true;
    }
    if (op.life != ValueLife::kLive || excluded_[consumer.value] ||
        (!PhaseCorridors::Expression(op.operation) && !PhaseCorridors::ConsumesOperands(op.operation))) return fail();
    // A moved throw point keeps this consumer's handler and snapshot. Pending
    // uniform staging is closed only after final expression ownership is known.
    // A pure transport is not a throw site. Retain a representative of the
    // original subtree's catch-equivalent events until its execution root is
    // known; never invent an exception exit on the copy/binary operation.
    // Each insertion checks its real dispatch and pre-throw copy state.
    std::optional<OpId> subtree_thrower;
    const auto fits_catch = [&](OpId thrower) {
      if (!transitive_)
        return may_throw && corridors_.SameCatch(thrower, consumer) && !corridors_.NeedsLocalStage(thrower);
      if (corridors_.NeedsLocalStage(thrower) ||
          (subtree_thrower && !corridors_.SameCatch(thrower, *subtree_thrower)) ||
          (may_throw && !corridors_.SameCatch(thrower, consumer))) return false;
      subtree_thrower = thrower;
      return true;
    };
    auto cursor = Cursor{op.block, consumer.value - graph_.blocks[op.block.value].first_op.value};
    auto stop = Next(cursor);
    std::optional<OpId> last;
    bool events = false, selection = false, fresh = false, checked = false, repaired = false;
    bool pending_reference = false, composed_argument = false;
    bool checked_argument = false, checked_argument_selection = false;
    for (std::uint32_t ordinal = op.use_count; ordinal != 0; --ordinal) {
      budget_.Step(); const UseId use{op.first_use.value + ordinal - 1};
      const auto link = Edge(consumer, use, mode == Mode::kBuild);
      if (!argument_joins.empty() && (stop.kind == Stop::Kind::kJoin || stop.kind == Stop::Kind::kMerge)) {
        const auto& occurrence = graph_.uses[use.value];
        auto operand = ResolveEvaluationOperand(plan_, occurrence.operand);
        if (link.producer) {
          const auto& copy = graph_.ops[link.producer->value];
          if (std::holds_alternative<ValueCopy>(copy.operation) && copy.use_count == 1 &&
              valid_[link.producer->value] && !events_[link.producer->value])
            operand = ResolveEvaluationOperand(plan_, graph_.uses[copy.first_use.value].operand);
        }
        const auto* value = std::get_if<ValueId>(&operand);
        const auto* phi = value ? std::get_if<PhiDefinition>(&graph_.values[value->value].origin) : nullptr;
        // A nested eager operand can be the exact use of the join value.
        // Before publication, the owned inline copy may supply that value.
        // After publication the same edge directly names the selection.
        if (occurrence.role == OperandRole::kArgument || link.selection || (phi && phi->block == stop.after.block))
          argument_joins[use.value] = stop.after.block;
      }
      if (!checked_source_.empty() && !link.producer) {
        // Retain the rejected occurrence too: uniqueness/reference failures
        // must not lose their read/guard identity just because no edge was proposed.
        if (const auto producer = EvaluationProducer(graph_, plan_, use);
            producer && checked_source_[producer->value]) {
          const auto read = *checked_source_[producer->value];
          checked_source_[consumer.value] = read;
          failures_[consumer.value] = GuardedCallFailure{GuardedCallError::kUse, consumer, read,
              *GuardedPeer(plan_, read), use};
        }
      }
      if (link.selection) {
        const auto index = *region_of_[link.selection->value];
        if (stop.kind != Stop::Kind::kJoin || stop.region != index) return fail();
        const auto* span = SelectionSpan(index);
        if (!span || span->throws.prefix || (span->throws.site && !fits_catch(*span->throws.site))) return fail();
        const auto inner = span->begin;
        if (!last) last = *link.selection;
        events = selection = true; cursor = inner; stop = Next(cursor);
        continue;
      }
      if (!link.producer) continue;
      const auto producer = *link.producer;
      if (!checked_source_.empty() && checked_source_[producer.value]) {
        checked_source_[consumer.value] = checked_source_[producer.value];
        if (failures_[producer.value]) failures_[consumer.value] = failures_[producer.value];
        else {
          const auto read = *checked_source_[producer.value];
          failures_[consumer.value] = GuardedCallFailure{GuardedCallError::kOrder, consumer, read,
              *GuardedPeer(plan_, read), use};
        }
      }
      if ((!MemberUpdateAt(plan_,producer) && !LiteralAtom(producer) && excluded_[producer.value]) ||
          Owned(producer, use, replay_local_references ? std::optional{consumer} : std::nullopt) ||
          !valid_[producer.value] ||
          (!MemberUpdateAt(plan_,producer) && !LiteralAtom(producer) && !Transport(producer) &&
           !Fusable(producer, consumer, use))) {
        if (link.added) continue;  // An eligible root keeps its snapshot.
        return fail();
      }
      // Old spans use the child opcode's dispatch. Event summaries instead
      // retain its original throwing representative through pure transports;
      // every other throw was checked against that same dispatch/state.
      bool fits = !events_[producer.value];
      if (const auto end = last_[producer.value]) {
        fits |= stop.kind == Stop::Kind::kEvent && stop.op == *end;
        // A pure copy of a selection still ends at that selection's join,
        // not at an invented event on the copy. Keep the original boundary.
        if (transitive_ && region_of_[end->value] && Committed(*end))
          fits |= stop.kind == Stop::Kind::kJoin && stop.region == *region_of_[end->value];
      }
      const auto child_thrower = transitive_ ? thrower_[producer.value] :
          (LiteralAtom(producer) ? LiteralAtom(producer)->thrower :
             EvaluationMayThrow(graph_, plan_, producer) ? std::optional<OpId>{producer} : std::nullopt);
      if (fits && child_thrower) {
        fits = fits_catch(*child_thrower);
        if (!fits && !failures_.empty() && failures_[consumer.value]) failures_[consumer.value]->kind = GuardedCallError::kCatchState;
      }
      if (!fits) {
        if (link.added) continue;
        return fail();
      }
      if (checked_mode_) {
        checked |= checked_tree_[producer.value] != 0;
        checked_argument |= checked_tree_[producer.value] &&
            graph_.uses[use.value].role == OperandRole::kArgument;
      }
      // A reference repair belongs to the root that already evaluates the
      // call, which may be an await, comparison, or other enclosing operand.
      // Propagate only across edges accepted by the order and catch proof.
      if (!references_.empty()) {
        repaired |= references_[producer.value].repaired;
        pending_reference |= references_[producer.value].pending;
        checked_argument_selection |= references_[producer.value].checked_argument_selection;
        composed_argument |= propose_later_arguments_ && seed_[consumer.value] &&
            graph_.uses[use.value].role == OperandRole::kArgument && selection_[producer.value];
      }
      if (link.added) {
        overlay_[producer.value] = use; added_[producer.value] = 1; fresh = true;
        if (snapshot_reads_) saved_[producer.value] = NeedsSavedBinding(producer, consumer, use);
      }
      fresh |= fresh_[producer.value] != 0; selection |= selection_[producer.value] != 0;
      if (events_[producer.value]) {
        if (!last) last = last_[producer.value];
        events = true; cursor = begin_[producer.value]; stop = Next(cursor);
      }
    }
    if (Event(consumer)) { last = consumer; events = true; }
    if (const auto update = PostfixUpdateOf(graph_, plan_, consumer); update && Event(*update)) {
      // The old value belongs to this operand; its native postfix expression
      // also performs the paired update before the consumer runs. Use the
      // original effect corridor and catch state for both events.
      const auto& tail = graph_.ops[update->value];
      const auto preceding = Next({tail.block, tail.order});
      if (preceding.kind != Stop::Kind::kEvent || preceding.op != consumer ||
          (EvaluationMayThrow(graph_, plan_, *update) && !fits_catch(*update))) return fail();
      last = *update;
    }
    if (checked_mode_) {
      const auto property = MemberProperty(graph_, plan_, consumer);
      // A guarded read may be the retained base of an already saved member
      // Reference, not only an argument of that Reference. Canonical use
      // identity (including the explicit receiver) and the same ordered/catch
      // equations above prove the native base read is evaluated once.
      if (property && (checked || replay_references_ || snapshot_reads_) &&
          (!transitive_ || mode == Mode::kVerify || seed_[consumer.value])) {
        const auto placement = Placement(*property);
        repaired |= placement.kind == EvaluationKind::kInline && placement.consumer == op.first_use;
      }
      checked_tree_[consumer.value] = checked;
    } else if (transitive_ && (mode == Mode::kVerify || seed_[consumer.value])) {
      repaired |= RecoveredReference(consumer);
    }
    if (!references_.empty()) {
      const bool needs_selection = composed_argument && !RecoveredReference(consumer);
      // Closing a checked later argument can expose an earlier selection in
      // this call, even when its result is owned by a larger expression.
      checked_argument_selection |= checked_argument && seed_[consumer.value] &&
          (stop.kind == Stop::Kind::kMerge || stop.kind == Stop::Kind::kJoin) &&
          !RecoveredReference(consumer);
      references_[consumer.value] = {repaired, pending_reference || needs_selection,
          needs_selection, checked_argument_selection};
    }
    if (transitive_) {
      if (may_throw) {
        if (subtree_thrower && !corridors_.SameCatch(*subtree_thrower, consumer)) return fail();
        // The root itself has not moved: its own staging is allowed. Any
        // parent must prove the same snapshot and a supported staging placement.
        subtree_thrower = consumer;
      }
      thrower_[consumer.value] = subtree_thrower;
    }
    valid_[consumer.value] = 1; events_[consumer.value] = events; selection_[consumer.value] = selection;
    fresh_[consumer.value] = fresh; begin_[consumer.value] = cursor; last_[consumer.value] = last;
    return true;
  }
  // Builder: every node once in increasing order (producers precede their
  // consumers), then roots decide: a fresh tree with a selection is kept;
  // otherwise only the root's own new edges are withdrawn and its children are
  // reconsidered as roots. Each owned subtree is traversed as a unit.
  std::vector<OpId> Build(std::vector<std::pair<OpId, UseId>>& edges, PendingCheckedArguments* pending = nullptr,
      DeferredArgumentReferences* deferred = nullptr) {
    propose_later_arguments_ = deferred != nullptr;
    PrepareStagedFields();
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      budget_.Step(); const OpId id{static_cast<std::uint32_t>(i)};
      Compose(id, Mode::kBuild);
      if (!staged_fields_.empty() && staged_fields_[i]) SealStagedField(id, *staged_fields_[i]);
    }
    std::vector<OpId> roots;
    budget_.Admit(graph_.ops.size(), sizeof(OpId)); roots.reserve(graph_.ops.size());
    budget_.Admit(roots.capacity() - graph_.ops.size(), sizeof(OpId));
    for (std::size_t i = graph_.ops.size(); i-- > 0;) {
      budget_.Step(); const OpId id{static_cast<std::uint32_t>(i)};
      // Every final root decides, valid or not: a failed root may still hold
      // new edges below existing inline edges of its tree.
      if (Covers(id) || Placement(id).kind == EvaluationKind::kInline ||
          (snapshot_reads_ && Placement(id).kind == EvaluationKind::kPredicateSnapshot)) continue;
      // A complete later argument may already own all of its operands.
      // Keep the interval proof available for a retained member Reference
      // even when this pass did not need to add an inline edge.
      const bool ordinary = OwnsOrdinaryRoots();
      const bool suffix = valid_[i] && transitive_ && ordinary && seed_[i] &&
          selection_[i] && Next(begin_[i]).kind == Stop::Kind::kMerge;
      // Draft subtrees remain at their original execution sites until the
      // selection proof joins their ordered intervals into a native call.
      if (pending && valid_[i] && checked_tree_[i] && (fresh_[i] || GuardedInput(plan_, id)) &&
          CompositionRoot(id) && !Owned(id) &&
          !std::binary_search(plan_.phase_compositions.begin(), plan_.phase_compositions.end(), id)) {
        if (seed_[i] && !references_[i].repaired && Next(begin_[i]).kind == Stop::Kind::kMerge) {
          AddPending(pending->suffixes, id);
          continue;
        }
        if (FeedsUnplacedReference(id)) {
          AddPending(pending->earlier, id);
          continue;
        }
      }
      // An inline Reference may be consumed by a comparison, another
      // operand, or a phi input. Publish its verified execution root where
      // the propagated repair is owned, even when that root is not a call.
      const bool owns_reference = ordinary &&
          (transitive_ ? references_[i].repaired || (seed_[i] && selection_[i]) : selection_[i]);
      const auto saved_argument = SavedSelectionArgument(id);
      if (saved_argument && RecoveredReference(*saved_argument)) {
        // The enclosing Reference already has a complete candidate. Its
        // predicate needs no additional composition root in this pass.
        Withdraw(id);
        continue;
      }
      const bool owns_repair = NativeField(id) || SelectedArm(id) || saved_argument || owns_reference ||
          (checked_mode_ && !snapshot_reads_ && OwnsCheckedTree(id));
      // An earlier pass can already own every key/RHS operand. The missing
      // publication is then the native construction itself. StagedProjections
      // still submits its entire field interval to PublishStagedObjectOperands.
      const bool pending_field = NativeField(id) && (plan_.logical_objects.empty() ||
          !plan_.logical_objects[native_fields_[i]->allocation.value]);
      if (valid_[i] && (fresh_[i] || suffix || pending_field) && owns_repair && CompositionRoot(id)) {
        roots.push_back(id);
        if (!staged_objects_.empty()) Reach(id);
        continue;
      }
      if (deferred && valid_[i] && references_[i].pending && CompositionRoot(id)) {
        // The earlier composition pass may have already placed every operand
        // edge. Its interval still supplies the pending argument's proof.
        budget_.Step(1 + std::bit_width(plan_.phase_compositions.size()));
        if (fresh_[i] || std::binary_search(plan_.phase_compositions.begin(), plan_.phase_compositions.end(), id)) {
          roots.push_back(id);
          AppendDeferred(deferred->roots, id);
          if (!staged_objects_.empty()) Reach(id, CompositionCoverage::kDeferred);
          continue;
        }
      }
      if (deferred && valid_[i] && fresh_[i] && selection_[i] && CompositionRoot(id) && !Owned(id)) {
        const auto input = ArgumentUse(id);
        const auto first = CompletedArgumentFirst(id);
        if (input && first) {
          const auto call = std::get<OpId>(graph_.uses[input->value].owner);
          if (seed_[call.value] && !references_[call.value].repaired) {
            roots.push_back(id);
            AppendDeferred(deferred->roots, id);
            AppendDeferred(deferred->earlier, PhaseArgumentOperand{id, *input, true, first});
            AppendDeferred(deferred->calls, PhaseCallReference{*seed_[call.value], call});
            continue;
          }
        }
      }
      Withdraw(id);
    }
    if (pending) {
      if (roots.empty()) {
        std::merge(pending->suffixes.begin(), pending->suffixes.end(), pending->earlier.begin(),
            pending->earlier.end(), std::back_inserter(roots), std::greater<>{});
      } else {
        // A failed joint proof must never roll back an independent repair.
        for (const auto root : pending->suffixes) Withdraw(root);
        for (const auto root : pending->earlier) Withdraw(root);
        pending->suffixes.clear();
        pending->earlier.clear();
      }
      std::reverse(pending->suffixes.begin(), pending->suffixes.end());
      std::reverse(pending->earlier.begin(), pending->earlier.end());
    }
    // The ordinary roots keep their existing verification mode. Only a tree
    // with a deferred call needs to replay a newly published Reference.
    const bool needs_discovery = deferred && !deferred->roots.empty();
    if (needs_discovery) {
      deferred->has_independent_roots = roots.size() > deferred->roots.size();
      for (const auto root : deferred->roots)
        if (!Covers(root)) Reach(root, CompositionCoverage::kDeferred);
      std::reverse(deferred->roots.begin(), deferred->roots.end());
    }
    // Closure: every surviving new edge is reachable from a registered root.
    for (const auto root : roots) if (!Covers(root)) Reach(root);
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      budget_.Step(); const OpId id{static_cast<std::uint32_t>(i)};
      if (added_[i] && !Covers(id)) Undo(id);
    }
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      budget_.Step();
      const OpId id{static_cast<std::uint32_t>(i)};
      if (added_[i]) edges.push_back({id, *overlay_[i]});
      if (needs_discovery && reached_[i] == CompositionCoverage::kDeferred && references_[i].needs_selection)
        AppendDeferred(deferred->calls, PhaseCallReference{*seed_[i], id});
    }
    if (needs_discovery && !deferred->earlier.empty()) {
      auto& calls = deferred->calls;
      budget_.Step(calls.size() * (1 + std::bit_width(calls.size())));
      std::ranges::sort(calls, {}, &PhaseCallReference::call);
      calls.erase(std::unique(calls.begin(), calls.end()), calls.end());
    }
    Require(!needs_discovery || !deferred->calls.empty());
    std::reverse(roots.begin(), roots.end());
    return roots;
  }
  bool Covers(OpId operation) const { return reached_[operation.value] != CompositionCoverage::kNone; }
  bool FeedsUnplacedReference(OpId root) const {
    const auto input = ArgumentUse(root);
    if (!input) return false;
    const auto call = std::get<OpId>(graph_.uses[input->value].owner);
    if (!seed_.empty()) return seed_[call.value] && !references_[call.value].repaired;
    const auto property = MemberProperty(graph_, plan_, call);
    return property && !MemberReferenceInline(graph_, plan_, call, *property);
  }
  bool ExposesReferenceSelection(OpId root) const {
    // A completed Phi input can close a selection arm even when the
    // consuming call is reached through the merged value.
    return plan_.operations[root.value].kind == EvaluationKind::kPhiInput ||
        FeedsUnplacedReference(root);
  }
  bool ExposesNestedReferenceSelection(std::span<const OpId> roots,
      std::optional<ReferenceArguments>& ancestry) {
    if (plan_.phase_prefix_domain != PhasePrefixDomain::kSelection ||
        std::ranges::none_of(regions_, [&](const SelectionRegion& region) {
          budget_.Step(); return region.complete_phi && !Committed(region.branch);
        })) return false;
    // A checked call can be an earlier operand of a constructor or another
    // eager expression in a pending member argument. Use the original
    // argument ancestry to request selection replay. The result is only a
    // proposal: selection replay still proves the lookup and all operands.
    for (const auto root : roots) {
      budget_.Step();
      const auto input = ArgumentUse(root);
      if (!input) continue;
      if (!ancestry) ancestry.emplace(graph_, plan_, budget_,
          std::span<const std::uint8_t>{}, ReferenceArgumentCalls::kAllMembers,
          std::span<const SelectionRegion>{}, plan_.phase_selections);
      if (ancestry->PendingArgumentCall(graph_, plan_, graph_.uses[input->value])) return true;
    }
    return false;
  }
  bool ExposesReferencePredicate(std::span<const OpId> roots) {
    // A repaired call may still supply a saved value to a test. Follow the
    // test's exact inline operands before asking the existing selection
    // replay to adopt the complete call interval.
    ++stamp_;
    const auto exposes = [&](OpId branch) {
      auto& visit = visited_[graph_.ops[branch.value].block.value];
      if (visit == stamp_) return false;
      visit = stamp_;
      stack_.clear();
      stack_.push_back({branch});
      while (!stack_.empty()) {
        budget_.Step();
        auto& frame = stack_.back();
        const auto& operation = graph_.ops[frame.op.value];
        if (frame.ordinal == operation.use_count) {
          stack_.pop_back();
          continue;
        }
        const UseId use{operation.first_use.value + frame.ordinal++};
        const auto producer = EvaluationProducer(graph_, plan_, use);
        if (!producer) continue;
        if (RecoveredReference(*producer)) {
          budget_.Step(1 + std::bit_width(roots.size()));
          if (std::ranges::binary_search(roots, *producer)) return true;
        }
        const auto placement = Placement(*producer);
        if (placement.kind == EvaluationKind::kInline && placement.consumer == use) {
          Require(stack_.size() < stack_.capacity());
          stack_.push_back({*producer});
        }
      }
      return false;
    };
    for (const auto& region : regions_) {
      budget_.Step();
      if (Committed(region.branch) || !region.complete_phi) continue;
      if (exposes(region.branch)) return true;
      for (const auto& condition : region.conditions) {
        budget_.Step();
        if (exposes(condition.branch)) return true;
      }
    }
    return false;
  }
  bool ExposesCheckedArgumentSelection(OpId root) const {
    return references_[root.value].checked_argument_selection;
  }
  std::vector<std::pair<OpId, OpId>> StagedProjections(
      std::span<const std::pair<OpId, UseId>> edges, std::span<const OpId> roots) {
    std::vector<std::pair<OpId, OpId>> result;
    const auto append = [&](OpId allocation, OpId last) {
      if (result.empty()) {
        const auto capacity = staged_count_ + (native_fields_.empty() ? 0 : roots.size());
        budget_.Admit(capacity, sizeof(std::pair<OpId, OpId>)); result.reserve(capacity);
        budget_.Admit(result.capacity() - capacity, sizeof(std::pair<OpId, OpId>));
      }
      result.emplace_back(allocation, last);
    };
    if (!staged_objects_.empty()) for (const auto& [producer, use] : edges) {
      budget_.Step();
      const auto& object = staged_objects_[producer.value];
      if (object && valid_[producer.value] && object->input == use) append(producer, object->last);
    }
    if (!native_fields_.empty()) {
      for (const auto root : roots) {
        budget_.Step();
        if (const auto& field = native_fields_[root.value]) append(field->allocation, field->last);
      }
      std::sort(result.begin(), result.end(), [&](const auto& left, const auto& right) {
        budget_.Step(); return left < right;
      });
      budget_.Step(result.size());
      result.erase(std::unique(result.begin(), result.end()), result.end());
    }
    return result;
  }
  // Retain earlier proofs only for roots outside the accepted inline trees.
  // Both inputs are sorted. A root re-proved in this pass also counts as
  // covered, so it is emitted exactly once from the new roots.
  std::vector<OpId> MergeRoots(std::span<const OpId> published, std::vector<OpId> roots,
      std::span<const OpId> preserve = {}) {
    if (published.empty()) return roots;
    std::vector<OpId> result;
    Require(roots.size() <= std::numeric_limits<std::size_t>::max() - published.size());
    const auto capacity = published.size() + roots.size();
    budget_.Admit(capacity, sizeof(OpId)); result.reserve(capacity);
    budget_.Admit(result.capacity() - capacity, sizeof(OpId));
    auto next = roots.begin();
    for (const auto old : published) {
      budget_.Step();
      if (Covers(old)) {
        budget_.Step(std::bit_width(preserve.size()));
        if (!std::binary_search(preserve.begin(), preserve.end(), old)) continue;
      }
      while (next != roots.end() && *next < old) { budget_.Step(); result.push_back(*next++); }
      result.push_back(old);
    }
    budget_.Step(static_cast<std::size_t>(roots.end() - next));
    result.insert(result.end(), next, roots.end());
    return result;
  }
  // Verifier: expands the listed root's actual tree, then requires every node
  // to compose with all of its owned children. Returns the tree's members.
  void ReplayReferences(bool reuse) { replay_references_ = reuse; }
  std::span<const OpId> Verify(OpId root, std::span<std::optional<WorkBlockId>> argument_joins = {},
      std::optional<UseId> prefix_end = {}, ReferenceProof reference = ReferenceProof::kComplete,
      bool reuse_verified = false, std::span<const std::optional<UseId>> verified_cuts = {}) {
    Require(root.value < graph_.ops.size() && !valid_[root.value]);
    if (reference == ReferenceProof::kEarlierOperand) {
      // A staged Reference can adopt an already composed result as an
      // eager suboperand. Replay its original interval at that exact use.
      const auto value = graph_.ops[root.value].result;
      const auto input = value ? corridors_.UniqueUse(*value) : std::nullopt;
      Require(input && root.value < plan_.phase_references.size() &&
          plan_.phase_references[root.value] == input && Placement(root).consumer == input);
      const auto& use = graph_.uses[input->value];
      const auto* owner = std::get_if<OpId>(&use.owner);
      Require(owner && use.role != OperandRole::kCallee && Fusable(root, *owner, *input));
    } else Require(CompositionRoot(root));
    if (prefix_end) {
      prefix_root_ = root;
      prefix_end_ = *prefix_end;
    }
    nodes_.clear(); stack_.clear(); stack_.push_back({root});
    while (!stack_.empty()) {
      budget_.Step();
      auto& frame = stack_.back();
      const auto& op = graph_.ops[frame.op.value];
      if (MemberUpdateAt(plan_,frame.op) || AbsorbedCellPostfix(graph_, plan_, frame.op)) frame.ordinal=op.use_count;
      if (frame.ordinal == op.use_count) {
        if (!snapshot_visits_.empty() && saved_[frame.op.value]) {
          auto& visit = snapshot_visits_[frame.op.value];
          // Successful source completion saves the result. A sibling source
          // argument can read before this point even when its original raw
          // invocation reads after the producer's Commit.
          Require(visit != root);
          visit = root;
        }
        Require(nodes_.size() < nodes_.capacity()); nodes_.push_back(frame.op); stack_.pop_back();
        continue;
      }
      const UseId use{op.first_use.value + frame.ordinal++};
      const auto link = Edge(frame.op, use, false);
      if (!link.producer) {
        if (!snapshot_visits_.empty() && !link.selection) {
          const auto producer = EvaluationProducer(graph_, plan_, use);
          if (producer && saved_[producer->value] && !IsMemberReceiver(graph_, plan_, graph_.uses[use.value])) {
            snapshot_visits_[producer->value] = root;
          }
        }
        continue;
      }
      if (reuse_verified && valid_[link.producer->value]) {
        Require(verified_cuts.empty() || !verified_cuts[link.producer->value]);
        continue;
      }
      Require(!valid_[link.producer->value] && stack_.size() < stack_.capacity());
      stack_.push_back({*link.producer});
    }
    // An earlier argument can contain complete member calls with inputs
    // sealed by a selection. Replay the same exact-use proof as for a root.
    const bool replay_local_references =
        (reference == ReferenceProof::kComplete || reference == ReferenceProof::kEarlierOperand) &&
        transitive_ && (!checked_mode_ || snapshot_reads_) && !prefix_end;
    for (const auto node : nodes_) {
      Compose(node, Mode::kVerify, argument_joins, replay_local_references);
    }
    prefix_root_.reset();
    if (reference == ReferenceProof::kArgumentSuffix) {
      Require(checked_mode_ && !argument_joins.empty() && !prefix_end && seed_[root.value] &&
          checked_tree_[root.value] && Next(begin_[root.value]).kind == Stop::Kind::kMerge);
    } else if (reference == ReferenceProof::kEarlierOperand) {
      // The exact argument occurrence and every owned interval were checked
      // above. Only the checked-read mode also needs a checked read in it.
      Require(!checked_mode_ || checked_tree_[root.value]);
    } else {
      const bool ordinary = OwnsOrdinaryRoots();
      const bool owns_reference = ordinary &&
          (selection_[root.value] != 0 || (!references_.empty() && references_[root.value].repaired));
      Require(NativeField(root) || SelectedArm(root) || SavedSelectionArgument(root) || owns_reference ||
          (checked_mode_ && !snapshot_reads_ && OwnsCheckedTree(root)));
    }
    // The replay can follow a member Reference through its callee even when
    // the ordinary inline index stops at the lookup. Keep the original
    // literal owner for nodes reached by this verified incoming phi operand.
    if (const auto literal = LiteralOwner(root); literal && SelectedArm(root)) {
      if (verified_literal_arm_members_.empty())
        budget_.Array(verified_literal_arm_members_, graph_.ops.size());
      for (const auto node : nodes_) {
        budget_.Step();
        if (LiteralOwner(node) == literal) verified_literal_arm_members_[node.value] = 1;
      }
    }
    return nodes_;
  }
  void VerifyEarlierArgument(const PhaseArgumentOperand& argument,
      std::span<const std::optional<UseId>> verified_cuts = {}) {
    const auto root = argument.producer;
    Require(root.value < graph_.ops.size());
    if (valid_[root.value]) Require(verified_cuts.empty() || !verified_cuts[root.value]);
    else {
      // Replay every owned event and selection join inside the argument.
      ReplayReferences(true);
      (void)Verify(root, {}, {}, ReferenceProof::kEarlierOperand, true, verified_cuts);
    }
    if (argument.first)
      Require(ArgumentUse(root) == argument.argument && CompletedArgumentFirst(root) == argument.first);
  }
  void Failures(std::vector<GuardedCallFailure>& output) {
    if (failures_.empty()) return;
    std::size_t count = 0;
    const auto failed = [&](std::size_t i) {
      return seed_[i] && failures_[i] && !(Placement(*seed_[i]).kind == EvaluationKind::kInline &&
          Placement(*seed_[i]).consumer == graph_.ops[i].first_use);
    };
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) { budget_.Step(); count += failed(i); }
    output.clear();
    budget_.Admit(count, sizeof(GuardedCallFailure)); output.reserve(count);
    budget_.Admit(output.capacity() - count, sizeof(GuardedCallFailure));
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      budget_.Step(); if (!failed(i)) continue;
      auto failure = *failures_[i]; failure.call = OpId{static_cast<std::uint32_t>(i)};
      const auto& read = graph_.origins[graph_.ops[failure.read.value].origin.value];
      const auto& guard = graph_.origins[graph_.ops[failure.guard.value].origin.value];
      failure.read_pc = read.original.value_or(read.pc); failure.read_working_pc = read.pc;
      failure.guard_pc = guard.original.value_or(guard.pc); failure.guard_working_pc = guard.pc;
      output.push_back(failure);
    }
  }
  void MaskLiteralMembers(std::vector<std::uint8_t>& mask) {
    // Only forests reached from independently verified composition roots may
    // replace interval equations. Include their full original event membership,
    // especially implicit definition-base uses, not just the allocation token.
    std::vector<OpId> inline_roots;
    for (std::size_t i = 0; i < literal_members_.size(); ++i) {
      budget_.Step();
      const auto owner = literal_members_[i];
      if (!owner || !mask[owner->value]) continue;
      const bool verified_member = !verified_literal_arm_members_.empty() && verified_literal_arm_members_[i];
      if (mask[i] && i != owner->value && !verified_member &&
          !(i < plan_.literal_fields.members.size() && plan_.literal_fields.members[i] == owner)) {
        if (inline_roots.empty()) inline_roots = IndexPhaseInlineRoots(graph_, plan_, budget_);
        auto field = inline_roots[i];
        // Staged allocations retain their boundary in the ordinary index.
        // A covered child must transfer through its proved syntax operand.
        if (const auto* nested = LiteralAtom(field);
            nested && nested->input && Placement(field).kind == EvaluationKind::kInline &&
            Placement(field).consumer == nested->input) {
          const auto* consumer = std::get_if<OpId>(&graph_.uses[nested->input->value].owner);
          Require(consumer);
          field = inline_roots[consumer->value];
        }
        // A verified selected arm can own a field's RHS up to its incoming
        // edge. Its events are still part of this same literal interval.
        const bool verified_arm = mask[field.value] && valid_[field.value] && SelectedArm(field);
        Require(LiteralOwner(field) == owner && CompositionRoot(field) &&
            (IsStagedLiteral(plan_.literals ? &*plan_.literals : nullptr, field) || verified_arm));
      }
      mask[i] = 1;
    }
  }
  std::optional<OpId> LiteralOwner(OpId id) const {
    return id.value < literal_members_.size() ? literal_members_[id.value] : std::nullopt;
  }
  void VerifyArraySpans() {
    if (!HasArraySelections(plan_)) return;
    for (const auto& array : ArrayInitializations(plan_)->arrays) {
      budget_.Step(); if (!array.selected_inputs) continue;
      const auto* view = LiteralAtom(array.allocation);
      Require(view && view->ordered_events && view->selected_inputs == array.selected_inputs);
      if (!valid_[array.allocation.value])
        Require(LiteralSpan(array.allocation, *view).has_value());
    }
  }
  void BorrowVerifiedEmission(const ExceptionCopyEmission* emission) { verified_emission_ = emission; }
  OpEvaluation Proposed(OpId producer) const { return Placement(producer); }
  void Load(std::span<const ResultSavedOperand> operands) {
    Require(snapshot_reads_.has_value());
    for (const auto& operand : operands) {
      budget_.Step(); const auto producer = operand.producer; const auto placement = operand.placement;
      Require(producer.value < graph_.ops.size() && !overlay_[producer.value] && placement.consumer &&
          placement.consumer->value < graph_.uses.size());
      const auto* consumer = std::get_if<OpId>(&graph_.uses[placement.consumer->value].owner);
      Require(consumer != nullptr);
      // Recompute the candidate from the original occurrence. Edge also
      // admits proved literal arguments with their own execution interval.
      // Verify replays that interval before accepting the composition.
      const auto edge = Edge(*consumer, *placement.consumer, /*build=*/true);
      Require(edge.added && edge.producer == producer);
      const bool saved = NeedsSavedBinding(producer, *consumer, *placement.consumer);
      Require(placement.kind == (saved ? EvaluationKind::kPredicateSnapshot : EvaluationKind::kInline) &&
          placement.temporary == (saved ? std::optional{TemporaryReason::kMultipleUses} : std::nullopt));
      if (saved && snapshot_visits_.empty()) budget_.Array(snapshot_visits_, graph_.ops.size());
      overlay_[producer.value] = placement.consumer; saved_[producer.value] = saved;
    }
  }
  void Account() { budget_.Step(phase_budget_.Cost().work - accounted_work_); accounted_work_ = phase_budget_.Cost().work; }

 private:
  void IndexNativeFields(bool propose) {
    if (!plan_.literals) return;
    for (const auto& object : plan_.literals->objects) {
      budget_.Step();
      const auto allocation = object.allocation;
      const auto published = !plan_.logical_objects.empty() ? plan_.logical_objects[allocation.value] : std::nullopt;
      const bool pending = !published;
      if (pending != propose || !object.requires_native) continue;
      Require(object.count != 0);
      if (native_fields_.empty()) budget_.Array(native_fields_, graph_.ops.size());
      const auto last = plan_.literals->definitions[object.first + object.count - 1];
      Require(!published || published == last);
      for (const auto field : std::span(plan_.literals->definitions).subspan(object.first, object.count)) {
        budget_.Step();
        native_fields_[field.value] = NativeLiteralField{allocation, last};
      }
    }
  }
  bool NativeField(OpId id) const {
    return !native_fields_.empty() && native_fields_[id.value].has_value();
  }
  struct StagedField { OpId allocation, previous; };
  struct StagedOperand { OpId last; UseId input; };
  void PrepareStagedFields() {
    if (!transitive_ || checked_mode_ || snapshot_reads_ || !plan_.literals ||
        std::none_of(seed_.begin(), seed_.end(), [&](const auto& seed) { budget_.Step(); return seed.has_value(); })) return;
    const auto retained = budget_.ActiveBytes();
    std::size_t scratch = 0;
    {
      const auto candidates = IndexLiteralFieldCandidates(graph_, plan_, budget_);
      scratch = budget_.ActiveBytes() - retained;
      if (!candidates.objects.empty()) for (const auto& candidate : candidates.objects) {
        budget_.Step();
        if (LiteralAtom(candidate.allocation)) continue;
        if (staged_objects_.empty()) {
          budget_.Array(staged_fields_, graph_.ops.size());
          budget_.Array(staged_objects_, graph_.ops.size());
          if (literal_atoms_.empty()) budget_.Array(literal_atoms_, graph_.ops.size());
        }
        staged_objects_[candidate.allocation.value] = StagedOperand{candidate.last, candidate.argument};
        ++staged_count_;
      }
      if (!staged_objects_.empty()) for (const auto child : candidates.child_inputs) {
        budget_.Step();
        if (!child) continue;
        const auto allocation = EvaluationProducer(graph_, plan_, *child);
        Require(allocation.has_value());
        const auto root = candidates.roots[allocation->value];
        if (!root || !staged_objects_[root->value] || LiteralAtom(*allocation)) continue;
        staged_objects_[allocation->value] = StagedOperand{{}, *child};
        ++staged_count_;
      }
    }
    budget_.Release(scratch);
    if (staged_objects_.empty()) return;
    for (const auto& object : plan_.literals->objects) {
      budget_.Step();
      auto& staged = staged_objects_[object.allocation.value];
      if (!staged) continue;
      staged->last = plan_.literals->definitions[object.first + object.count - 1];
      auto previous = object.allocation;
      for (const auto field : std::span(plan_.literals->definitions).subspan(object.first, object.count)) {
        budget_.Step(); staged_fields_[field.value] = StagedField{object.allocation, previous};
        previous = field;
      }
    }
  }
  void SealStagedField(OpId field, StagedField staged) {
    // Compose has independently ordered the RHS. The predecessor of its
    // first event must be the previous private write (or the allocation).
    // The final field publishes a span for subsequent consumers in this pass.
    auto& object = staged_objects_[staged.allocation.value];
    if (!object) return;
    const auto before = valid_[field.value] ? Next(begin_[field.value]) : Stop{};
    auto& signature = thrower_[staged.allocation.value];
    if (staged.previous == staged.allocation && EvaluationMayThrow(graph_, plan_, staged.allocation))
      signature = staged.allocation;
    const auto thrown = thrower_[field.value];
    if (before.kind != Stop::Kind::kEvent || before.op != staged.previous ||
        (thrown && (corridors_.NeedsLocalStage(*thrown) ||
                    (signature && !corridors_.SameCatch(*signature, *thrown))))) {
      object.reset(); return;
    }
    if (!signature) signature = thrown;
    if (object->last != field) return;
    const auto id = staged.allocation;
    const auto& allocation = graph_.ops[id.value];
    literal_atoms_[id.value] = LiteralReferenceView{field, object->input, signature};
    valid_[id.value] = events_[id.value] = selection_[id.value] = 1;
    begin_[id.value] = {allocation.block, allocation.order};
    last_[id.value] = field;
  }
  void AddPending(std::vector<OpId>& values, OpId id) {
    if (values.empty()) {
      budget_.Admit(graph_.ops.size(), sizeof(OpId)); values.reserve(graph_.ops.size());
      budget_.Admit(values.capacity() - graph_.ops.size(), sizeof(OpId));
    }
    values.push_back(id);
  }
  template<class T>
  void AppendDeferred(std::vector<T>& values, T value) {
    if (values.size() == values.capacity()) {
      const auto previous = values.capacity();
      auto remaining = budget_.Remaining().bytes;
      budget_.Step(previous);
      if (!GrowSyntax(values, 1, remaining)) throw EvaluationError::kResourceLimit;
      budget_.Admit(values.capacity() - previous, sizeof(T));
    }
    values.push_back(value);
  }
  std::optional<OpId> CompletedArgumentFirst(OpId root) const {
    if (last_[root.value] != root) return {};
    const auto& op = graph_.ops[root.value];
    if (!op.result || !std::get<OpResult>(graph_.values[op.result->value].origin).commit) return {};
    const auto cursor = begin_[root.value];
    const auto& block = graph_.blocks[cursor.block.value];
    if (cursor.end >= block.op_count) return {};
    return OpId{block.first_op.value + cursor.end};
  }
  std::optional<UseId> ArgumentUse(OpId id) const {
    const auto result = graph_.ops[id.value].result;
    const auto input = result ? corridors_.UniqueUse(*result) : std::nullopt;
    if (!input) return {};
    const auto& use = graph_.uses[input->value];
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (!owner || use.role != OperandRole::kArgument || !Fusable(id, *owner, *input)) return {};
    return input;
  }
  bool Event(OpId id) const {
    const auto& op = graph_.ops[id.value];
    const auto shape = DescribeEvaluation(op.operation);
    // Input-free normal control contributes an edge, not a source effect.
    // Entry still proves that the traversed edge is single-entry, unconditional
    // and copy-free. This is not an opcode/adjacency exception for a split block.
    if ((checked_mode_ || snapshot_reads_) && shape && shape->control == ControlEvaluation::kNormal &&
        shape->Count() == 0 && !op.result && op.normal == LanguageEffect::kNone &&
        op.before_throw == LanguageEffect::kNone && !EvaluationMayThrow(graph_, plan_, id)) return false;
    return corridors_.IsEvent(id, BeforeResultComposition(plan_, id.value));
  }
  // An unregistered root keeps its original placements: walk its tree through
  // existing edges and undo every new edge met. Each child cut off this way is
  // a root again (a smaller OpId), decided later by the same loop.
  void Withdraw(OpId root) {
    stack_.clear(); stack_.push_back({root});
    while (!stack_.empty()) {
      budget_.Step(); const auto node = stack_.back().op; stack_.pop_back();
      const auto& op = graph_.ops[node.value];
      if(MemberUpdateAt(plan_,node) || AbsorbedCellPostfix(graph_, plan_, node))continue;
      for (std::uint32_t ordinal = 0; ordinal < op.use_count; ++ordinal) {
        budget_.Step(); const UseId use{op.first_use.value + ordinal};
        const auto link = Edge(node, use, false);
        if (!link.producer) continue;
        const auto producer = *link.producer;
        if (added_[producer.value]) { Undo(producer); continue; }
        Require(stack_.size() < stack_.capacity()); stack_.push_back({producer});
      }
    }
  }
  void Undo(OpId producer) { overlay_[producer.value].reset(); added_[producer.value] = 0; }
  void Reach(OpId root, CompositionCoverage coverage = CompositionCoverage::kRoot) {
    stack_.clear(); stack_.push_back({root});
    while (!stack_.empty()) {
      budget_.Step(); const auto node = stack_.back().op; stack_.pop_back();
      reached_[node.value] = coverage;
      if (!staged_objects_.empty() && staged_objects_[node.value] && LiteralAtom(node)) {
        // Operand ownership crosses the allocation's implicit definitions.
        // Keep their newly proved RHS edges before the root sweep can withdraw
        // them as independent statements. The original field chain is sealed.
        auto field = staged_objects_[node.value]->last;
        while (field != node) {
          budget_.Step();
          const auto& entry = staged_fields_[field.value];
          Require(entry && entry->allocation == node && stack_.size() < stack_.capacity());
          stack_.push_back({field});
          field = entry->previous;
        }
      }
      const auto& op = graph_.ops[node.value];
      if(MemberUpdateAt(plan_,node) || AbsorbedCellPostfix(graph_, plan_, node))continue;
      for (std::uint32_t ordinal = 0; ordinal < op.use_count; ++ordinal) {
        budget_.Step(); const auto link = Edge(node, UseId{op.first_use.value + ordinal}, false);
        if (!link.producer) continue;
        Require(stack_.size() < stack_.capacity()); stack_.push_back({*link.producer});
      }
    }
  }
  struct Link {
    std::optional<OpId> selection;
    std::optional<OpId> producer;
    bool added = false;
  };
  bool Committed(OpId branch) const {
    return BeforeResultComposition(plan_, branch.value).kind == EvaluationKind::kLogicalValue &&
        (branch.value >= plan_.phase_children.size() || !plan_.phase_children[branch.value]);
  }
  bool SelectedArm(OpId id) const {
    const auto placement = BeforeResultComposition(plan_, id.value);
    if (placement.kind != EvaluationKind::kPhiInput || !placement.consumer) return false;
    const auto& input = graph_.uses[placement.consumer->value];
    const auto* value = std::get_if<ValueId>(&input.owner);
    if (!value || value->value >= plan_.logical_values.size() || input.role != OperandRole::kPhiInput ||
        !input.incoming || !std::holds_alternative<EdgeId>(*input.incoming)) return false;
    const auto branch = plan_.logical_values[value->value];
    // A selected arm must complete its entire operand interval at its
    // original incoming copy. Its earlier operand can still be a root even
    // after the enclosing condition and member Reference have been proved.
    return branch && Committed(*branch);
  }
  bool CheckedField(OpId id) const {
    // A field may own a checked operand even if its member References
    // already have a valid callee and receiver. The order/dispatch equations
    // still prove the complete RHS up to its private definition.
    return checked_mode_ && transitive_ && IsStagedLiteral(plan_.literals ? &*plan_.literals : nullptr, id);
  }
  bool OwnsCheckedTree(OpId id) const {
    if (!checked_tree_[id.value]) return false;
    if (references_[id.value].repaired || CheckedField(id)) return true;
    // The original phi occurrence already owns this arm's RHS. Retain its
    // verified read/guard interval so the enclosing selection can discover
    // the complete argument. The arm still executes only on its own edge.
    const auto placement = BeforeResultComposition(plan_, id.value);
    if (placement.kind != EvaluationKind::kPhiInput || !placement.consumer) return false;
    const auto& input = graph_.uses[placement.consumer->value];
    return input.role == OperandRole::kPhiInput && std::holds_alternative<ValueId>(input.owner) &&
        input.incoming && std::holds_alternative<EdgeId>(*input.incoming);
  }
  bool PublishedStagedField(OpId id) const {
    if (plan_.logical_objects.empty() || !IsStagedLiteral(plan_.literals ? &*plan_.literals : nullptr, id)) return false;
    // The literal plan proves the definition's base. A published projection
    // can take over a statement root while the composition still owns its RHS.
    // Argument-atom membership is independent of the field's execution site.
    budget_.Step();
    const auto allocation = EvaluationProducer(graph_, plan_, graph_.ops[id.value].first_use);
    return allocation && plan_.logical_objects[allocation->value] &&
        std::holds_alternative<ValueObjectAllocation>(graph_.ops[allocation->value].operation);
  }
  std::optional<OpId> SavedSelectionArgument(OpId id) const {
    if (!snapshot_reads_) return {};
    const auto region = region_of_[id.value];
    // A committed selection owns its predicate's operand tree at the
    // original test. A first read in that tree can save a value for later
    // tests and arms without making a standalone expression.
    if (!region || !Committed(id) || !regions_[*region].complete_phi) return {};
    return selection_spans_[*region].saved_argument;
  }
  bool CompositionRoot(OpId id) const {
    const auto& op = graph_.ops[id.value];
    const auto& placement = BeforeResultComposition(plan_, id.value);
    return op.life == ValueLife::kLive &&
        (placement.kind == EvaluationKind::kRoot || placement.kind == EvaluationKind::kPhiInput ||
         SavedSelectionArgument(id) ||
         (placement.kind == EvaluationKind::kInitializer && (NativeField(id) || CheckedField(id) || RetainedLiteralCommitOwner(plan_, id) ||
          (LiteralOwner(id) && IsStagedLiteral(plan_.literals ? &*plan_.literals : nullptr, id)) ||
          (id.value < plan_.literal_fields.members.size() && plan_.literal_fields.members[id.value] &&
           IsStagedLiteral(plan_.literals ? &*plan_.literals : nullptr,id)) ||
          PublishedStagedField(id)))) &&
        (PhaseCorridors::Expression(op.operation) || PhaseCorridors::ConsumesOperands(op.operation));
  }
  bool RecoveredReference(OpId call) const {
    const auto property = MemberProperty(graph_, plan_, call);
    return property && Placement(*property).kind == EvaluationKind::kInline &&
        Placement(*property).consumer == graph_.ops[call.value].first_use;
  }
  bool OwnsOrdinaryRoots() const {
    return !checked_mode_ || replay_references_ || snapshot_reads_;
  }
  OpEvaluation Placement(OpId op) const {
    if (overlay_[op.value]) {
      if (!saved_.empty() && saved_[op.value])
        return {EvaluationKind::kPredicateSnapshot, overlay_[op.value], TemporaryReason::kMultipleUses};
      return {EvaluationKind::kInline, overlay_[op.value], {}};
    }
    return BeforeResultComposition(plan_, op.value);
  }
  // Transitive composition extends a completed selection schedule. It can
  // replay a sealed Reference at that exact use, subject to the same ordered
  // event and catch checks as any other operand. Prefix roots still execute
  // under the selection that owns them.
  bool Owned(OpId producer, std::optional<UseId> input = {}, std::optional<OpId> local_reference = {}) const {
    if (producer.value < plan_.phase_prefixes.size() && plan_.phase_prefixes[producer.value]) {
      // The initial saved-result proposal may transfer a prefix only into
      // an operand of that same predicate. Publication replays the prefix
      // after proving the original order, catches and all later reads.
      if (!snapshot_reads_ || plan_.result_saved || !input) return true;
      const auto* consumer = std::get_if<OpId>(&graph_.uses[input->value].owner);
      const auto owner = plan_.phase_prefixes[producer.value];
      return !consumer || (owner_[consumer->value] != owner && *consumer != *owner);
    }
    if (producer.value >= plan_.phase_references.size() || !plan_.phase_references[producer.value]) return false;
    if (plan_.phase_references[producer.value] != input) return true;
    if (replay_references_ || snapshot_reads_) return false;
    if (transitive_ && input) {
      const auto& occurrence = graph_.uses[input->value];
      const auto* consumer = std::get_if<OpId>(&occurrence.owner);
      // An eager consumer such as a constructor can own a selection's
      // trailing arguments. Recheck their order at their sealed occurrence.
      if (consumer && occurrence.role == OperandRole::kArgument &&
          !std::holds_alternative<ValueInvoke>(graph_.ops[consumer->value].operation)) return false;
    }
    // An argument selection may seal a literal after the composition has
    // proved its private interval. Replaying the atomic literal at that
    // same use preserves one evaluation and its original event boundaries.
    const auto* literal = LiteralAtom(producer);
    if (literal && literal->input == input) return false;
    // Selection publication can seal inputs after a call was composed.
    // A complete replay visits each nested call at its own occurrences.
    // Borrow only this call's exact sealed inputs and recheck their interval.
    if (!local_reference || !input) return true;
    const auto property = MemberProperty(graph_, plan_, *local_reference);
    if (!property || !MemberReferenceInline(graph_, plan_, *local_reference, *property)) return true;
    if (graph_.ops[local_reference->value].first_use == input) return *property != producer;
    const auto& occurrence = graph_.uses[input->value];
    const auto* call = std::get_if<OpId>(&occurrence.owner);
    return !call || *call != *local_reference || occurrence.role != OperandRole::kArgument;
  }
  bool Transport(OpId producer) const {
    return producer.value < plan_.phase_transports.size() && plan_.phase_transports[producer.value];
  }
  // Coordinate-free fusion semantics shared by builder and verifier: the one
  // canonical use, operand role/snapshot rules, and the producer semantics of
  // CanFuse. Order and catch obligations are checked by Compose.
  bool Fusable(OpId producer, OpId consumer, UseId use) const {
    const auto& parent = graph_.ops[consumer.value];
    const auto& occurrence = graph_.uses[use.value];
    const auto shape = DescribeEvaluation(parent.operation);
    return shape && !shape->NeedsSnapshot(plan_, consumer, occurrence.role) && occurrence.role != OperandRole::kReceiver &&
        !PredicateSnapshot(graph_, parent, occurrence.operand) &&
        (corridors_.FuseSemantics(producer, consumer, use).has_value() ||
         (snapshot_reads_ && !GuardedInput(plan_, producer) &&
          corridors_.SavedSemantics(producer, consumer, use, *snapshot_reads_).has_value()));
  }
  const LiteralReferenceView* LiteralAtom(OpId id) const {
    return id.value < literal_atoms_.size() && literal_atoms_[id.value]
               ? &*literal_atoms_[id.value]
               : nullptr;
  }
  bool NeedsSavedBinding(OpId producer, OpId consumer, UseId use) const {
    // A verified literal has one external occurrence and carries its original
    // definitions as one argument. Its own proof keeps the inline placement
    // stable when publishing those definitions as initializers.
    const auto* literal = LiteralAtom(producer);
    return !(literal && literal->input == use) &&
        !corridors_.FuseSemantics(producer, consumer, use).has_value();
  }
  bool OwnsLiteralEvent(OpId allocation, OpId event) const {
    return LiteralOwner(event) == allocation ||
        (!nested_literal_intervals_.empty() && nested_literal_intervals_[event.value] == allocation);
  }
  std::optional<std::optional<OpId>> LiteralSpan(OpId allocation, const LiteralReferenceView& atom) {
    const auto& last = graph_.ops[atom.last.value];
    auto stop = Next({last.block, last.order + 1});
    if (stop.kind != Stop::Kind::kEvent || stop.op != atom.last) return {};
    std::optional<OpId> thrower;
    auto selections = atom.selected_inputs;
    // Ownership and event count come from the literal's original forest.
    // Walk the original path across only the joins attached to its operands.
    for (auto remaining = *atom.ordered_events; remaining; --remaining) {
      budget_.Step();
      while (stop.kind == Stop::Kind::kJoin) {
        budget_.Step(); if (!selections) return {};
        const auto& region = regions_[stop.region];
        const auto* selected = FindPhaseSelectionOperand(graph_, plan_, region.branch);
        if (!selected || !selected->input || SelectedArrayInput(plan_, *selected->input) != region.merged ||
            !OwnsLiteralEvent(allocation, selected->Consumer())) return {};
        const auto* span = SelectionSpan(stop.region);
        if (!span || (span->throws.prefix && span->throws.prefix != allocation) ||
            (span->throws.site && thrower && !corridors_.SameCatch(*span->throws.site, *thrower))) return {};
        if (span->throws.site) thrower = span->throws.site;
        --selections;
        stop = Next(span->begin);
      }
      if (stop.kind != Stop::Kind::kEvent || !OwnsLiteralEvent(allocation, stop.op)) return {};
      const auto event = stop.op;
      if (EvaluationMayThrow(graph_, plan_, event)) {
        if (corridors_.NeedsLocalStage(event) && SharedPrefix(event) != allocation) return {};
        if (thrower && !corridors_.SameCatch(event, *thrower)) return {};
        thrower = event;
      }
      if (event == allocation) {
        if (remaining == 1 && !selections) return std::optional<std::optional<OpId>>{std::in_place, thrower};
        return {};
      }
      stop = Next(stop.after);
    }
    return {};
  }
  bool Eligible(OpId producer, OpId consumer, UseId use) const {
    const auto& placement = BeforeResultComposition(plan_, producer.value);
    // An extension can own a previously retained result. Already published
    // first saves keep their exact occurrence and exception staging.
    if (snapshot_reads_ && replay_references_ && plan_.result_saved &&
        placement != plan_.operations[producer.value]) return false;
    if (overlay_[producer.value] && overlay_[producer.value] != use) return false;
    // Keep the repaired invocation at its original execution root. A later
    // statement/decision is a separate obligation; do not extend this repair
    // into it or change unrelated selections' ownership.
    if (transitive_ && (seed_[producer.value] ||
        (propose_later_arguments_ && references_[producer.value].pending))) return false;
    // Initial scheduling counts raw guard uses. The uniform fallback may
    // revisit that conservative reason; Fusable still proves the sole actual
    // canonical occurrence, including receiver/guard ownership independently.
    const auto owned_prefix = producer.value < plan_.phase_prefixes.size() && plan_.phase_prefixes[producer.value];
    const auto& fields = plan_.literal_fields;
    const auto field = producer.value < fields.prefix_fields.size() ? fields.prefix_fields[producer.value] : std::nullopt;
    // A first save can absorb a prefix while staying in its original
    // literal construction. Compose still checks the complete event suffix
    // and catch state, including any intervening field definition.
    const bool same_literal = field && snapshot_reads_ && !fields.members.empty() && fields.members[field->value] &&
        fields.members[consumer.value] == fields.members[field->value];
    return placement.kind == EvaluationKind::kRoot &&
        (placement.temporary != TemporaryReason::kMultipleUses ||
         (checked_mode_ && (GuardedInput(plan_,producer) || GuardOnlyUses(producer, use))) ||
         snapshot_reads_ || plan_.exception_stage_domain == ExceptionStageDomain::kUniform) &&
        placement.temporary != TemporaryReason::kPredicateSnapshot && !excluded_[producer.value] &&
        (!field || same_literal) &&
        !region_of_[producer.value] && !Owned(producer, owned_prefix ? std::optional{use} : std::nullopt) &&
        !Transport(producer) && Fusable(producer, consumer, use);
  }
  // Phased scheduling counted the producer's proven cell guard (a TDZ check
  // the cell proof discharged, not an event) as a second use. Its only visible
  // use is `use`, reached through register aliases.
  bool GuardOnlyUses(OpId producer, UseId use) const {
    if (!plan_.cells || !graph_.ops[producer.value].result) return false;
    bool guard = false; std::size_t visible = 0;
    ValueId pending[8]; std::size_t count = 0, next = 0;
    pending[count++] = *graph_.ops[producer.value].result;
    while (next < count) {
      budget_.Step(); const auto value = pending[next++];
      for (auto at = graph_.values[value.value].first_use; at; at = graph_.uses[at->value].next) {
        budget_.Step(); const auto& occurrence = graph_.uses[at->value];
        if (occurrence.life != ValueLife::kLive) continue;
        const auto* owner = std::get_if<OpId>(&occurrence.owner);
        if (!owner) return false;
        const auto& op = graph_.ops[owner->value];
        const auto kind = BeforeResultComposition(plan_, owner->value).kind;
        if (kind == EvaluationKind::kAlias) {
          if (!op.result || count == std::size(pending)) return false;
          pending[count++] = *op.result; continue;
        }
        if (kind == EvaluationKind::kElidedPure) continue;
        if (kind == EvaluationKind::kCellGuard && IsInitializedCellGuard(graph_, *plan_.cells, *owner)) { guard = true; continue; }
        if (*at != use || ++visible > 1) return false;
      }
    }
    return guard && visible == 1;
  }
  // One operand occurrence of a node: a committed selection, an owned
  // producer (actual inline edge, or in kBuild a newly eligible root), or
  // external (receiver, snapshot, constant).
  Link Edge(OpId consumer, UseId use, bool build) const {
    if (BeforeResultComposition(plan_, consumer.value).kind == EvaluationKind::kGuardedCellRead) return {};
    const auto& occurrence = graph_.uses[use.value];
    if (IsMemberReceiver(graph_, plan_, occurrence)) return {};
    const auto operand = ResolveEvaluationOperand(plan_, occurrence.operand);
    const auto* value = std::get_if<ValueId>(&operand);
    if (!value) return {};
    const bool before_cut = prefix_root_ == consumer && use < prefix_end_;
    if (value->value < plan_.logical_values.size() && plan_.logical_values[value->value]) {
      const auto branch = *plan_.logical_values[value->value];
      if (Committed(branch) && region_of_[branch.value] && BeforeResultComposition(plan_, branch.value).consumer == use) {
        // The suffix observes its actual cut. Each earlier selected argument
        // already has a separate interval under this same call Reference.
        if (before_cut) {
          const auto* selected = FindPhaseSelectionOperand(graph_, plan_, branch);
          if (const auto* reference = selected ? std::get_if<PhaseCallReference>(&selected->owner) : nullptr;
              reference && reference->call == consumer && selected->input == use) return {};
        }
        return {branch};
      }
    }
    const auto result = EvaluationProducer(graph_, plan_, use);
    if (!result) return {};
    const auto producer = *result;
    if (transitive_ && producer.value < plan_.phase_transports.size() &&
        plan_.phase_transports[producer.value] == use) {
      if (before_cut) return {};
      // A proved phi transport can be assigned after later arguments finish.
      // Replay its original selected join in every transitive operand tree,
      // including constructors which have no member Reference of their own.
      // Compose still checks this exact join, effect order, and catch state.
      const auto& copy = graph_.ops[producer.value];
      Require(copy.use_count == 1);
      const auto carried = ResolveEvaluationOperand(plan_, graph_.uses[copy.first_use.value].operand);
      const auto* selected_value = std::get_if<ValueId>(&carried);
      Require(selected_value && selected_value->value < plan_.logical_values.size());
      const auto branch = plan_.logical_values[selected_value->value];
      Require(branch && region_of_[branch->value] && Committed(*branch) &&
          BeforeResultComposition(plan_, branch->value).consumer == copy.first_use);
      return {*branch};
    }
    // An execution root may already have its reference and earlier argument
    // snapshots assigned by the selection proof. That proof checks the
    // interval before each selected operand; this tree owns the later inputs.
    if (before_cut && producer.value < plan_.phase_references.size() &&
        plan_.phase_references[producer.value] == use) return {};
    const auto placement = Placement(producer);
    if ((placement.kind == EvaluationKind::kInline ||
         (snapshot_reads_ && placement.kind == EvaluationKind::kPredicateSnapshot)) && placement.consumer == use)
      return {std::nullopt, producer};
    if (const auto* atom = LiteralAtom(producer);
        atom && atom->input == use &&
        placement.kind == EvaluationKind::kRoot && build)
      return {std::nullopt, producer, true};
    if (build && Eligible(producer, consumer, use)) return {std::nullopt, producer, true};
    return {};
  }
  // Nearest stop at or before a cursor. Event status is static (composition
  // only turns roots into inline members), so per-block event prefixes and
  // memoized block-entry stops make every query O(1) amortized.
  Stop Next(Cursor at) {
    budget_.Step();
    if (at.end) {
      const auto& work = graph_.blocks[at.block.value];
      if (const auto index = latest_[work.first_op.value + at.end - 1])
        return {Stop::Kind::kEvent, OpId{work.first_op.value + *index}, 0, {at.block, *index}};
    }
    return Entry(at.block);
  }
  Stop Entry(WorkBlockId start) {
    // Resolve the chain of pass-through blocks once; all share one stop.
    chain_.clear();
    auto block = start;
    Stop stop;
    for (;;) {
      budget_.Step();
      if (entry_state_[block.value] == 2) { stop = entry_stop_[block.value]; break; }
      if (entry_state_[block.value] == 1) { stop = {}; break; }  // A pass-through cycle blocks.
      entry_state_[block.value] = 1; chain_.push_back(block);
      if (graph_.phases[block.value].phase == ExceptionPhase::kCatch) { stop = {}; break; }
      if (join_of_[block.value]) {
        stop = shared_join_[block.value] ? Stop{} : Stop{Stop::Kind::kJoin, {}, *join_of_[block.value], {block, 0}};
        break;
      }
      // An ordinary step: one normal entry, copy-free, whose source always
      // continues here. Exceptional edges are covered by the catch checks.
      if (incoming_[block.value] != 1 || !predecessor_[block.value]) {
        if (incoming_[block.value] > 1) stop = {Stop::Kind::kMerge, {}, 0, {block, 0}};
        break;
      }
      const auto edge = *predecessor_[block.value];
      const auto source = graph_.edges[edge.value].source;
      if (copied_[edge.value] || outgoing_[source.value] != 1) { stop = {}; break; }
      const auto& work = graph_.blocks[source.value];
      if (work.op_count) {
        if (const auto index = latest_[work.first_op.value + work.op_count - 1]) {
          stop = {Stop::Kind::kEvent, OpId{work.first_op.value + *index}, 0, {source, *index}};
          break;
        }
      }
      block = source;
    }
    for (const auto member : chain_) { budget_.Step(); entry_state_[member.value] = 2; entry_stop_[member.value] = stop; }
    return stop;
  }
  enum class SpanState : std::uint8_t { kUnseen, kActive, kReady, kRefused };
  struct SelectionThrows {
    std::optional<OpId> site, prefix;
  };
  struct SelectionInterval {
    SpanState state = SpanState::kUnseen;
    Cursor begin;
    SelectionThrows throws;
    std::size_t pending_events = 0;
    std::optional<OpId> saved_argument;
  };
  bool MergeThrows(SelectionThrows& current, const SelectionThrows& incoming) {
    if (current.site && incoming.site && !corridors_.SameCatch(*current.site, *incoming.site)) return false;
    if (current.prefix && incoming.prefix && current.prefix != incoming.prefix) return false;
    if (incoming.site) current.site = incoming.site;
    if (incoming.prefix) current.prefix = incoming.prefix;
    return true;
  }
  bool ObserveThrow(SelectionThrows& throws, OpId operation) {
    if (!corridors_.NeedsLocalStage(operation)) return MergeThrows(throws, {operation, {}});
    const auto prefix = SharedPrefix(operation);
    return prefix && MergeThrows(throws, {operation, prefix});
  }
  std::optional<OpId> SharedPrefix(OpId operation) const {
    return verified_emission_ ? corridors_.SharedPrefix(operation, *verified_emission_) : std::nullopt;
  }
  // Memoized source intervals include only certified predicate dependencies.
  // Each dependency is visited once, with no recursive C++ stack or repeated
  // ancestor walks. The caller checks the aggregate original throw scope.
  const SelectionInterval* SelectionSpan(std::size_t index) {
    std::size_t depth = 1; span_stack_[0] = index;
    while (depth) {
      budget_.Step(); const auto at = span_stack_[depth - 1];
      auto& span = selection_spans_[at]; const auto& region = regions_[at];
      if (span.state == SpanState::kReady || span.state == SpanState::kRefused) { --depth; continue; }
      if (span.state == SpanState::kUnseen) {
        span.state = SpanState::kActive;
        if (!region.complete_phi) { span.state = SpanState::kRefused; continue; }
        if (!CollectRegionThrows(region, span.throws)) {
          span.state = SpanState::kRefused; continue;
        }
        span.begin = {region.header, graph_.blocks[region.header.value].op_count};
        span.pending_events = owned_count_[region.branch.value];
      }
      const auto next = Next(span.begin);
      if (next.kind == Stop::Kind::kEvent && span.pending_events && owner_[next.op.value] == region.branch) {
        if (EvaluationMayThrow(graph_, plan_, next.op) && !ObserveThrow(span.throws, next.op)) {
          span.state = SpanState::kRefused; continue;
        }
        --span.pending_events; span.begin = next.after; continue;
      }
      if (next.kind != Stop::Kind::kJoin || predicate_parent_[next.region] != at) {
        span.state = span.pending_events ? SpanState::kRefused : SpanState::kReady; continue;
      }
      const auto& child = selection_spans_[next.region];
      if (child.state == SpanState::kUnseen) {
        Require(depth < span_stack_.size()); span_stack_[depth++] = next.region; continue;
      }
      if (child.state != SpanState::kReady || !MergeThrows(span.throws, child.throws)) {
        span.state = SpanState::kRefused; continue;
      }
      span.begin = child.begin;
    }
    return selection_spans_[index].state == SpanState::kReady ? &selection_spans_[index] : nullptr;
  }
  // All throws in the original arms must agree on catch state. If they
  // require a published prefix, record its entry so the consumer can prove
  // it owns that boundary. SelectionSpan memoizes this scan and its result.
  bool CollectRegionThrows(const SelectionRegion& region, SelectionThrows& throws) {
    ++stamp_; queue_.clear();
    // A complete selection may have nested arms feeding the same phi.
    // Count original edges to its join while checking every covered throw.
    // An incoming edge from outside the selection still forbids absorption.
    std::size_t join_entries = 0;
    const auto follow = [&](WorkBlockId target) {
      if (target == region.join) { ++join_entries; return true; }
      if (queue_.size() == queue_.capacity()) return false;
      queue_.push_back(target);
      return true;
    };
    const auto& header = graph_.blocks[region.header.value];
    for (std::uint32_t e = 0; e < header.edge_count; ++e) {
      budget_.Step(); const auto& edge = graph_.edges[header.first_edge.value + e];
      if (edge.kind == FlowEdgeKind::kException) continue;
      if (!follow(edge.target)) return false;
    }
    for (std::size_t at = 0; at < queue_.size(); ++at) {
      budget_.Step(); const auto block = queue_[at];
      if (visited_[block.value] == stamp_) continue;
      visited_[block.value] = stamp_;
      const auto& work = graph_.blocks[block.value];
      for (std::uint32_t i = 0; i < work.op_count; ++i) {
        budget_.Step(); const OpId id{work.first_op.value + i};
        const auto& op = graph_.ops[id.value];
        if (op.life != ValueLife::kLive || !EvaluationMayThrow(graph_, plan_, id)) continue;
        if (!ObserveThrow(throws, id)) return false;
      }
      bool exits = false;
      for (std::uint32_t e = 0; e < work.edge_count; ++e) {
        budget_.Step(); const auto& edge = graph_.edges[work.first_edge.value + e];
        if (edge.kind == FlowEdgeKind::kException) continue;
        if (!follow(edge.target)) return false;
        exits = true;
      }
      if (!exits) return false;
    }
    return join_entries == incoming_[region.join.value];
  }

  const ValueProgram& graph_;
  const EvaluationPlan& plan_;
  TreeCheckBudget& budget_;
  PhaseBudget phase_budget_;
  PhaseCorridors corridors_;
  const ExceptionCopyEmission* verified_emission_ = nullptr;
  std::optional<PhaseSnapshotReads> snapshot_reads_;
  std::vector<std::optional<OpId>> snapshot_visits_;
  std::vector<std::uint8_t> saved_;
  std::uint64_t accounted_work_ = 0;
  bool checked_mode_;
  bool transitive_;
  bool replay_references_ = false;
  std::optional<OpId> prefix_root_;
  UseId prefix_end_{};
  std::vector<std::optional<OpId>> thrower_;
  std::vector<std::uint8_t> checked_tree_;
  std::vector<ReferenceComposition> references_;
  bool propose_later_arguments_ = false;
  std::vector<std::optional<OpId>> seed_, checked_source_, module_ends_;
  std::vector<std::optional<GuardedCallFailure>> failures_;
  std::vector<SelectionRegion> regions_;
  std::vector<std::optional<LiteralReferenceView>> literal_atoms_;
  std::vector<std::optional<NativeLiteralField>> native_fields_;
  std::vector<std::optional<StagedField>> staged_fields_;
  std::vector<std::optional<StagedOperand>> staged_objects_;
  std::size_t staged_count_ = 0;
  std::vector<std::optional<OpId>> literal_members_, nested_literal_intervals_;
  std::vector<std::uint8_t> verified_literal_arm_members_;
  std::vector<std::optional<std::size_t>> region_of_, join_of_, predicate_parent_;
  std::vector<SelectionInterval> selection_spans_;
  std::vector<std::size_t> span_stack_;
  std::vector<std::uint32_t> incoming_, outgoing_, visited_;
  std::vector<std::optional<EdgeId>> predecessor_;
  std::vector<std::uint8_t> copied_, excluded_, shared_join_, added_, valid_, events_, selection_, fresh_,
      entry_state_;
  std::vector<CompositionCoverage> reached_;
  std::vector<std::optional<std::uint32_t>> latest_;
  std::vector<Stop> entry_stop_;
  std::vector<WorkBlockId> chain_;
  std::vector<std::optional<OpId>> owner_, last_;
  std::vector<std::size_t> owned_count_;
  std::vector<std::optional<UseId>> overlay_;
  std::vector<Cursor> begin_;
  std::vector<Frame> stack_;
  std::vector<OpId> nodes_;
  std::vector<WorkBlockId> queue_;
  std::uint32_t stamp_ = 0;
};
}  // namespace
OpEvaluation BeforeResultComposition(const EvaluationPlan& plan, std::size_t operation) {
  if (!plan.result_saved) return plan.operations[operation];
  Require(plan.result_saved->original.size() == plan.operations.size() && operation < plan.operations.size());
  return plan.result_saved->original[operation];
}
void ApplyResultSavedExpressions(const ValueProgram& graph, EvaluationPlan& plan,
    const ExceptionResultStages& stages, const ResultSavedComposition& proposal, TreeCheckBudget& budget) {
  Require(!plan.result_saved && !proposal.roots.empty());
  (void)VerifyResultSavedExpressions(graph, plan, stages, proposal, budget);
  ResultSavedEvaluation saved;
  saved.stages.revision = stages.revision; saved.stages.cfg_revision = stages.cfg_revision;
  saved.stages.entry = stages.entry;
  const auto copy = [&](auto& to, const auto& from) {
    budget.Array(to, from.size());
    for (std::size_t i = 0; i < from.size(); ++i) { budget.Step(); to[i] = from[i]; }
  };
  copy(saved.stages.slots, stages.slots); copy(saved.stages.writes, stages.writes);
  copy(saved.composition.roots, proposal.roots); copy(saved.composition.operands, proposal.operands);
  copy(saved.original, plan.operations);
  const auto storage = saved.stages.slots.capacity() * sizeof(ExceptionResultStageStatus) +
      saved.stages.writes.capacity() * sizeof(ExceptionResultStage) +
      saved.composition.roots.capacity() * sizeof(OpId) +
      saved.composition.operands.capacity() * sizeof(ResultSavedOperand) +
      saved.original.capacity() * sizeof(OpEvaluation);
  Require(storage <= std::numeric_limits<std::size_t>::max() - plan.allocated_bytes);
  // All allocations and verification precede the atomic schedule replacement.
  plan.result_saved.emplace(std::move(saved)); plan.allocated_bytes += storage;
  for (const auto& operand : plan.result_saved->composition.operands)
    plan.operations[operand.producer.value] = operand.placement;
}
std::vector<std::uint8_t> VerifyResultSavedEvaluation(const ValueProgram& graph,
    const EvaluationPlan& plan, TreeCheckBudget& budget) {
  if (!plan.result_saved) return {};
  const auto& saved = *plan.result_saved;
  Require(plan.flow == EvaluationFlow::kPhased && saved.original.size() == graph.ops.size() &&
      plan.operations.size() == graph.ops.size() && !saved.composition.roots.empty());
  std::vector<std::optional<OpEvaluation>> replacements;
  budget.Array(replacements, graph.ops.size());
  for (const auto& operand : saved.composition.operands) {
    budget.Step(); Require(operand.producer.value < graph.ops.size() && !replacements[operand.producer.value]);
    replacements[operand.producer.value] = operand.placement;
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step(); Require(plan.operations[i] == replacements[i].value_or(saved.original[i]));
  }
  return VerifyResultSavedExpressions(graph, plan, saved.stages, saved.composition, budget);
}
ResultSavedComposition PlanResultSavedExpressions(const ValueProgram& graph, const EvaluationPlan& plan,
    const ExceptionResultStages& normal, TreeCheckBudget& budget) {
  const auto* published = plan.result_saved ? &*plan.result_saved : nullptr;
  Require(plan.flow == EvaluationFlow::kPhased &&
      (!published || (published->selection_prefixes && &normal == &published->stages)));
  // Preserve a guarded capture inside the expression that produces a saved
  // value. The read/guard interval and every later read of the saved value
  // have separate checks in the same composition.
  Composition proof(graph, plan, budget, !plan.guarded_reads.empty(), true, &normal);
  proof.ReplayReferences(published != nullptr);
  std::vector<std::pair<OpId, UseId>> edges;
  budget.Admit(graph.ops.size(), sizeof(std::pair<OpId, UseId>)); edges.reserve(graph.ops.size());
  budget.Admit(edges.capacity() - graph.ops.size(), sizeof(std::pair<OpId, UseId>));
  ResultSavedComposition result; result.roots = proof.Build(edges);
  budget.Array(result.operands, edges.size());
  for (std::size_t i = 0; i < edges.size(); ++i) {
    budget.Step(); result.operands[i] = {edges[i].first, proof.Proposed(edges[i].first)};
  }
  proof.Account(); return result;
}
std::vector<std::uint8_t> VerifyResultSavedExpressions(const ValueProgram& graph, const EvaluationPlan& plan,
    const ExceptionResultStages& normal, const ResultSavedComposition& proposal, TreeCheckBudget& budget) {
  Require(plan.flow == EvaluationFlow::kPhased);
  Composition proof(graph, plan, budget, !plan.guarded_reads.empty(), true, &normal); proof.Load(proposal.operands);
  std::vector<std::uint8_t> covered; budget.Array(covered, graph.ops.size());
  for (std::size_t i = 0; i < proposal.roots.size(); ++i) {
    budget.Step(); Require(!i || proposal.roots[i - 1] < proposal.roots[i]);
    for (const auto op : proof.Verify(proposal.roots[i])) {
      budget.Step(); Require(!covered[op.value]); covered[op.value] = 1;
      MarkCellPostfixMembers(graph, plan, op, covered, budget);
      if (GuardedInput(plan, op)) {
        const auto guard = *GuardedPeer(plan, op);
        Require(!covered[guard.value]);
        covered[guard.value] = 1;
      }
    }
  }
  for (const auto& operand : proposal.operands) { budget.Step(); Require(covered[operand.producer.value]); }
  // The saved-call replay can consume the same complete literal interval as
  // regular composition. Keep its separately verified members in the mask.
  MaskMemberUpdates(plan, covered, budget);
  proof.MaskLiteralMembers(covered);
  proof.Account(); return covered;
}
static bool BuildAndPublishPhaseComposition(const ValueProgram& graph, EvaluationPlan& plan,
    TreeCheckBudget& budget, bool transitive, bool replay_references, bool native_fields,
    bool allow_deferred, bool& retry_independent) {
  if (plan.flow != EvaluationFlow::kPhased || (!transitive && plan.phase_selections.empty() && MemberUpdates(plan).updates.empty() && plan.literal_fields.objects.empty())) return false;
  std::vector<std::pair<OpId, UseId>> edges;
  budget.Admit(graph.ops.size(), sizeof(std::pair<OpId, UseId>)); edges.reserve(graph.ops.size());
  budget.Admit(edges.capacity() - graph.ops.size(), sizeof(std::pair<OpId, UseId>));
  std::vector<OpId> roots;
  std::vector<OpId> replays;
  DeferredArgumentReferences deferred;
  std::vector<std::pair<OpId, OpId>> staged;
  bool discover_selections = false;
  const auto before = budget.ActiveBytes();
  {
    Composition proof(graph, plan, budget, false, transitive, nullptr, native_fields);
    proof.ReplayReferences(replay_references);
    const bool propose_later_arguments = allow_deferred && transitive && !replay_references && !native_fields &&
        plan.phase_prefix_domain == PhasePrefixDomain::kSelection &&
        plan.phase_selection_placement != PhaseSelectionPlacement::kStatements;
    roots = proof.Build(edges, nullptr, propose_later_arguments ? &deferred : nullptr);
    retry_independent = deferred.has_independent_roots;
    const auto replay_roots = replay_references ? std::span(roots) : std::span(deferred.roots);
    if (!plan.checked_compositions.empty() &&
        std::any_of(replay_roots.begin(), replay_roots.end(), [&](OpId root) {
          budget.Step(std::bit_width(plan.checked_compositions.size()) + 1);
          return std::binary_search(plan.checked_compositions.begin(), plan.checked_compositions.end(), root);
        })) roots.clear();
    proof.Account();
    if (!roots.empty()) {
      // A completed call can supply a later predicate as well as an earlier
      // argument. Reuse selection replay to validate the newly exposed path.
      discover_selections = !deferred.calls.empty() ||
          std::any_of(roots.begin(), roots.end(), [&](OpId root) {
            budget.Step();
            return proof.ExposesReferenceSelection(root);
          }) || proof.ExposesReferencePredicate(roots);
      staged = proof.StagedProjections(edges, roots);
      if (replay_references) {
        budget.Array(replays, roots.size());
        budget.Step(roots.size());
        std::copy(roots.begin(), roots.end(), replays.begin());
      } else replays = std::move(deferred.roots);
      if (!plan.phase_reference_replays.empty())
        replays = proof.MergeRoots(plan.phase_reference_replays, std::move(replays), plan.checked_compositions);
      roots = proof.MergeRoots(plan.phase_compositions, std::move(roots));
    }
  }
  budget.Release(budget.ActiveBytes() - before - Storage(roots) - Storage(replays) - Storage(staged) -
      Storage(deferred.calls) - Storage(deferred.earlier));
  if (roots.empty()) {
    budget.Release(Storage(deferred.calls) + Storage(deferred.earlier));
    return false;
  }
  std::vector<OpEvaluation> original;
  std::vector<OpEvaluation> staged_original;
  if (!staged.empty()) {
    budget.Array(staged_original, graph.ops.size()); budget.Step(graph.ops.size());
    std::copy(plan.operations.begin(), plan.operations.end(), staged_original.begin());
  } else {
    budget.Admit(edges.size(), sizeof(OpEvaluation)); original.reserve(edges.size());
    budget.Admit(original.capacity() - edges.size(), sizeof(OpEvaluation));
  }
  for (const auto& [producer, use] : edges) {
    budget.Step(); if (staged.empty()) original.push_back(plan.operations[producer.value]);
    plan.operations[producer.value] = {EvaluationKind::kInline, use, {}};
  }
  auto previous = std::move(plan.phase_compositions);
  plan.phase_compositions = std::move(roots);
  std::vector<std::optional<OpId>> previous_objects;
  auto& immediate_scratch = *std::pmr::new_delete_resource();
  std::pmr::vector<OpId> immediates(&immediate_scratch);
  bool constructions_proved = true;
  if (!staged.empty()) {
    previous_objects = std::move(plan.logical_objects);
    budget.Array(plan.logical_objects, graph.ops.size()); budget.Step(previous_objects.size());
    std::copy(previous_objects.begin(), previous_objects.end(), plan.logical_objects.begin());
    for (const auto& [allocation, last] : staged) {
      budget.Step(); plan.logical_objects[allocation.value] = last;
    }
    const bool need_immediates = native_fields && plan.phase_prefix_domain == PhasePrefixDomain::kSelection;
    constructions_proved = PublishStagedObjectOperands(graph, plan, budget, staged, need_immediates ? &immediates : nullptr);
  }
  // Preserve the sealed selection rows except for their execution roots.
  // Newly exposed operands still need the original scope and interval proofs.
  const bool selected = constructions_proved && RefreshPhaseSelectionExecutions(
      graph, plan, budget, discover_selections, {}, deferred.calls, deferred.earlier);
  budget.Release(Storage(deferred.calls) + Storage(deferred.earlier));
  decltype(deferred.calls){}.swap(deferred.calls);
  decltype(deferred.earlier){}.swap(deferred.earlier);
  if (selected) {
    if (!immediates.empty()) {
      // Keep the established literal spelling and independent operand replay.
      // A failed construction/selection must leave the original saves intact.
      auto& literal = *plan.literals;
      if (literal.repeated_immediates.empty()) {
        budget.Array(literal.repeated_immediates, graph.ops.size());
        literal.allocated_bytes += literal.repeated_immediates.capacity();
      }
      if (literal.nested.empty()) {
        budget.Array(literal.nested, graph.ops.size());
        literal.allocated_bytes += Storage(literal.nested);
      }
      for (const auto id : immediates) {
        budget.Step();
        literal.nested[id.value].reset();
        literal.repeated_immediates[id.value] = 1;
        plan.operations[id.value] = {EvaluationKind::kElidedPure, {}, {}};
      }
    }
    if (!replays.empty() || !plan.phase_reference_replays.empty())
      plan.phase_reference_replays = std::move(replays);
    return true;
  }
  if (!staged.empty()) {
    plan.operations = std::move(staged_original);
    plan.logical_objects = std::move(previous_objects);
  } else for (std::size_t i = 0; i < edges.size(); ++i) { budget.Step(); plan.operations[edges[i].first.value] = original[i]; }
  if(previous.empty())plan.phase_compositions.clear();
  else plan.phase_compositions=std::move(previous);
  return false;
}
static bool ComposePhasePass(const ValueProgram& graph, EvaluationPlan& plan, TreeCheckBudget& budget,
    bool transitive, bool replay_references = false, bool native_fields = false) {
  bool retry_independent = false;
  const auto before = budget.ActiveBytes();
  if (BuildAndPublishPhaseComposition(graph, plan, budget, transitive, replay_references, native_fields,
          true, retry_independent)) return true;
  if (!retry_independent) return false;
  // A refused joint publication restored the old plan and released its
  // scratch. Recheck only the independently publishable composition.
  budget.Release(budget.ActiveBytes() - before);
  return BuildAndPublishPhaseComposition(graph, plan, budget, transitive, replay_references, native_fields,
      false, retry_independent);
}
static bool HasUnmetReference(const ValueProgram& graph, const EvaluationPlan& plan, TreeCheckBudget& budget,
    bool* checked_operand = nullptr) {
  bool unmet = false;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step(); const OpId call{static_cast<std::uint32_t>(i)};
    const auto property = MemberProperty(graph, plan, call);
    if (!property || MemberReferenceInline(graph, plan, call, *property)) continue;
    unmet = true;
    if (!checked_operand || *checked_operand) continue;
    const auto& operation = graph.ops[i];
    for (std::uint32_t offset = 0; offset < operation.use_count; ++offset) {
      budget.Step();
      const UseId use{operation.first_use.value + offset};
      const auto role = graph.uses[use.value].role;
      if (role != OperandRole::kArgument && role != OperandRole::kReceiver) continue;
      const auto producer = EvaluationProducer(graph, plan, use);
      if (producer && GuardedInput(plan, *producer)) { *checked_operand = true; break; }
    }
  }
  return unmet;
}
std::vector<std::optional<WorkBlockId>> IndexComposedArgumentJoins(const ValueProgram& graph,
    const EvaluationPlan& plan, TreeCheckBudget& budget) {
  const auto needed = [&](OpId call) {
    const auto property = MemberProperty(graph, plan, call);
    return property && !MemberReferenceInline(graph, plan, call, *property);
  };
  std::vector<std::optional<WorkBlockId>> joins;
  bool any = false;
  for (const auto root : plan.phase_compositions) { budget.Step(); any |= needed(root); }
  if (!any) return joins;
  budget.Array(joins, graph.uses.size());
  const auto retained = budget.ActiveBytes();
  {
    Composition proof(graph, plan, budget, false, true);
    for (const auto root : plan.phase_compositions) {
      budget.Step();
      if (!needed(root)) continue;
      budget.Step(std::bit_width(plan.phase_reference_replays.size()));
      proof.ReplayReferences(std::binary_search(plan.phase_reference_replays.begin(), plan.phase_reference_replays.end(), root));
      proof.Verify(root, joins);
    }
    proof.Account();
  }
  budget.Release(budget.ActiveBytes() - retained);
  return joins;
}
void ComposePhaseExpressions(const ValueProgram& graph, EvaluationPlan& plan, TreeCheckBudget& budget) {
  ComposePhasePass(graph, plan, budget, false);
  // A retained Reference may require a throwing RHS inside a nonthrowing
  // assignment. The common final-root catch/order proof applies regardless
  // of whether that expression also contains a selection or literal.
  if (plan.flow == EvaluationFlow::kPhased &&
      HasUnmetReference(graph, plan, budget)) ComposePhasePass(graph, plan, budget, true);
}
void ComposeNativeLiteralFields(const ValueProgram& graph, EvaluationPlan& plan, TreeCheckBudget& budget) {
  if (!plan.literals || plan.phase_selection_placement == PhaseSelectionPlacement::kStatements) return;
  for (const auto& object : plan.literals->objects) {
    budget.Step();
    if ((!plan.logical_objects.empty() && plan.logical_objects[object.allocation.value]) ||
        !object.requires_native) continue;
    // Field ownership is independent of the completed literal's consumer.
    // Publish only after the whole allocation-to-last-definition interval passes.
    ComposePhasePass(graph, plan, budget, true, false, true);
    break;
  }
}
static bool ComposeCheckedPass(const ValueProgram& graph, EvaluationPlan& plan, TreeCheckBudget& budget,
    bool transitive, bool replay_references = false, bool checked_staged_arguments = false);

// Demand for a checked staged argument follows only already published eager
// ownership. A guarded read in another expression cannot trigger this pass.
std::optional<OpId> PublishedEagerOwner(const ValueProgram& graph,
    const EvaluationPlan& plan, OpId producer, bool argument) {
  const auto placement = BeforeResultComposition(plan, producer.value);
  if (placement.kind != EvaluationKind::kInline || !placement.consumer ||
      placement.consumer->value >= graph.uses.size()) return {};
  const auto input = *placement.consumer;
  const auto& occurrence = graph.uses[input.value];
  const auto* owner = std::get_if<OpId>(&occurrence.owner);
  if (!owner || occurrence.life != ValueLife::kLive ||
      (argument && occurrence.role != OperandRole::kArgument) ||
      EvaluationProducer(graph, plan, input) != producer) return {};
  const auto shape = DescribeEvaluation(graph.ops[owner->value].operation);
  if (!shape || shape->inputs != InputEvaluation::kEager ||
      shape->NeedsSnapshot(plan, *owner, occurrence.role)) return {};
  return *owner;
}
static bool HasGuardedCallInput(const ValueProgram& graph, const EvaluationPlan& plan,
    OpId call, TreeCheckBudget& budget) {
  const auto guarded = [&](UseId use) {
    budget.Step();
    const auto producer = EvaluationProducer(graph, plan, use);
    return producer && GuardedInput(plan, *producer);
  };
  const auto member = MemberProperty(graph, plan, call);
  if (!member) return false;
  if (guarded(graph.ops[member->value].first_use)) return true;
  const auto& op = graph.ops[call.value];
  for (std::uint32_t i = 0; i < op.use_count; ++i) {
    budget.Step();
    const UseId input{op.first_use.value + i};
    if (graph.uses[input.value].role == OperandRole::kArgument && guarded(input)) return true;
  }
  return false;
}
template<class Accept>
static bool PublishedCheckedLiteralReference(const ValueProgram& graph, const EvaluationPlan& plan,
    TreeCheckBudget& budget, Accept accept) {
  if (plan.logical_objects.empty() || !plan.literals || plan.guarded_reads.empty()) return false;
  const auto before = budget.ActiveBytes();
  const auto found = [&] {
    enum class Visit : std::uint8_t { kUnseen, kNoGuardedInput, kSearched };
    std::vector<Visit> visited;
    for (const auto& object : plan.literals->objects) {
      budget.Step();
      if (object.form != LiteralForm::kStatements || !plan.logical_objects[object.allocation.value]) continue;
      auto owner = PublishedEagerOwner(graph, plan, object.allocation, true);
      if (!owner) continue;
      if (visited.empty()) budget.Array(visited, graph.ops.size());
      if (visited[owner->value] != Visit::kUnseen) continue;
      if (!HasGuardedCallInput(graph, plan, *owner, budget)) {
        visited[owner->value] = Visit::kNoGuardedInput;
        continue;
      }
      // Each original call's guard census and shared enclosing expression
      // are examined once, including a call with many literal arguments.
      while (owner && visited[owner->value] != Visit::kSearched) {
        budget.Step();
        visited[owner->value] = Visit::kSearched;
        if (accept(*owner)) return true;
        owner = PublishedEagerOwner(graph, plan, *owner);
      }
    }
    return false;
  }();
  budget.Release(budget.ActiveBytes() - before);
  return found;
}
bool ComposeNestedPhaseReferences(const ValueProgram& graph, EvaluationPlan& plan, TreeCheckBudget& budget,
    bool checked_operand) {
  // A nested call kept as a predicate prefix is just as much an operand of
  // the enclosing expression as an inline call. Replay its sealed interval.
  if (plan.phase_selection_placement == PhaseSelectionPlacement::kStatements) return false;
  bool selected_reference = false;
  std::optional<PhaseCallReference> enclosing;
  for (const auto& selection : plan.phase_selections) {
    budget.Step();
    const auto* reference = std::get_if<PhaseCallReference>(&selection.owner);
    if (!reference) continue;
    const auto placement = BeforeLogicalFusion(graph, plan, reference->call.value);
    selected_reference |= placement.kind == EvaluationKind::kInline ||
        plan.phase_prefixes[reference->call.value].has_value();
    if (enclosing || plan.phase_prefix_domain != PhasePrefixDomain::kSelection ||
        placement.kind != EvaluationKind::kPhiInput || !placement.consumer) continue;
    const auto* phi = std::get_if<ValueId>(&graph.uses[placement.consumer->value].owner);
    const auto* use = phi ? ReferenceArguments::SoleUse(graph, *phi, budget) : nullptr;
    if (!use || use->role != OperandRole::kArgument) continue;
    const auto* call = std::get_if<OpId>(&use->owner);
    const auto member = call ? MemberProperty(graph, plan, *call) : std::nullopt;
    if (member && !PhasedMemberReferencePlaced(graph, plan, *call, *member))
      enclosing = PhaseCallReference{*member, *call};
  }
  const bool checked_literal = PublishedCheckedLiteralReference(graph, plan, budget, [&](OpId call) {
    const auto property = MemberProperty(graph, plan, call);
    return property && !MemberReferenceInline(graph, plan, call, *property);
  });
  bool exposed_arm = false;
  if (enclosing) {
    // A completed Reference supplies an original arm of another call's
    // argument. Ask the existing replay to publish that exact Reference
    // together with the original selections.
    const auto before = budget.ActiveBytes();
    exposed_arm = RefreshPhaseSelectionExecutions(graph, plan, budget, true, {}, std::span(&*enclosing, 1));
    if (!exposed_arm) budget.Release(budget.ActiveBytes() - before);
  }
  if (!checked_literal && (!selected_reference ||
      !HasUnmetReference(graph, plan, budget, plan.guarded_reads.empty() ? nullptr : &checked_operand))) return exposed_arm;
  // This existing late traversal already replays the sealed nested calls.
  // It can check captured reads in the same event equations, while retaining
  // ordinary reference roots that consume no checked read.
  if (checked_operand || checked_literal) {
    const auto before = budget.ActiveBytes();
    if (ComposeCheckedPass(graph, plan, budget, true, true, checked_literal)) return true;
    // The failed proposal restores all placements. Its local scratch is
    // gone before legacy replay, but its already completed work still counts.
    budget.Release(budget.ActiveBytes() - before);
  }
  return (selected_reference && ComposePhasePass(graph, plan, budget, true, true)) || exposed_arm;
}
static bool ComposeCheckedPass(const ValueProgram& graph, EvaluationPlan& plan, TreeCheckBudget& budget,
    bool transitive, bool replay_references, bool checked_staged_arguments) {
  std::vector<std::pair<OpId, UseId>> edges;
  budget.Admit(graph.ops.size(), sizeof(std::pair<OpId, UseId>)); edges.reserve(graph.ops.size());
  budget.Admit(edges.capacity() - graph.ops.size(), sizeof(std::pair<OpId, UseId>));
  std::vector<OpId> roots, replays;
  std::optional<std::vector<OpId>> remaining_regular;
  PendingCheckedArguments pending;
  bool discover_selections = false;
  const auto before = budget.ActiveBytes();
  {
    std::optional<ReferenceArguments> argument_ancestry;
    const bool can_discover = plan.phase_prefix_domain == PhasePrefixDomain::kSelection;
    Composition proof(graph, plan, budget, true, transitive, nullptr, false, checked_staged_arguments,
        can_discover ? &argument_ancestry : nullptr);
    proof.ReplayReferences(replay_references);
    roots = proof.Build(edges, transitive && !replay_references ? &pending : nullptr);
    // An unsuccessful fallback keeps the earlier located refusal.
    if (!transitive) proof.Failures(plan.checked_failures);
    proof.Account();
    if (!roots.empty()) {
      // A newly closed checked argument can release the outer call's prefix
      // even when the argument already has an independent expression root.
      // Replay the original argument/selection intervals with that new proof.
      for (const auto root : roots) {
        budget.Step();
        const bool checked_argument_selection = proof.ExposesCheckedArgumentSelection(root);
        if (!discover_selections)
          discover_selections = checked_argument_selection || proof.ExposesReferenceSelection(root);
        // New Reference ownership must be rechecked by the complete expression
        // root. Replay uses the exact operand placements published below.
        if (replay_references || checked_argument_selection) {
          if (replays.empty()) {
            budget.Admit(roots.size(), sizeof(OpId)); replays.reserve(roots.size());
            budget.Admit(replays.capacity() - roots.size(), sizeof(OpId));
          }
          replays.push_back(root);
        }
      }
      // A checked call can also feed a predicate before its enclosing
      // member argument has any selection to retain.
      if (!discover_selections && can_discover)
        discover_selections = proof.ExposesReferencePredicate(roots) ||
            proof.ExposesNestedReferenceSelection(roots, argument_ancestry);
      if (!plan.phase_reference_replays.empty())
        replays = proof.MergeRoots(plan.phase_reference_replays, std::move(replays));
      roots = proof.MergeRoots(plan.checked_compositions, std::move(roots));
      if (std::any_of(plan.phase_compositions.begin(), plan.phase_compositions.end(), [&](OpId root) {
            budget.Step(); return proof.Covers(root);
          })) remaining_regular = proof.MergeRoots(plan.phase_compositions, {});
    }
  }
  // The completed proof's indexes no longer coexist with selection replay
  // or a subsequent pass. Candidate outputs and located refusals still do.
  const auto retained = (transitive ? 0 : Storage(plan.checked_failures)) +
      (remaining_regular ? Storage(*remaining_regular) : 0) +
      Storage(roots) + Storage(replays) + Storage(pending.suffixes) + Storage(pending.earlier);
  budget.Release(budget.ActiveBytes() - before - retained);
  if (roots.empty()) return false;
  std::vector<OpEvaluation> original;
  budget.Admit(edges.size(), sizeof(OpEvaluation)); original.reserve(edges.size());
  budget.Admit(original.capacity() - edges.size(), sizeof(OpEvaluation));
  for (const auto& [producer, use] : edges) {
    budget.Step(); original.push_back(plan.operations[producer.value]);
    plan.operations[producer.value] = {EvaluationKind::kInline, use, {}};
  }
  auto previous = std::move(plan.checked_compositions);
  plan.checked_compositions = std::move(roots);
  const auto before_replay = budget.ActiveBytes();
  bool accepted;
  if (pending.suffixes.empty() && pending.earlier.empty()) {
    accepted = RefreshPhaseSelectionExecutions(graph, plan, budget, discover_selections);
  } else {
    std::vector<std::optional<WorkBlockId>> joins;
    budget.Array(joins, graph.uses.size());
    if (!pending.suffixes.empty()) {
      const auto retained = budget.ActiveBytes();
      {
        Composition suffixes(graph, plan, budget, true, true);
        for (const auto call : pending.suffixes) suffixes.Verify(call, joins, {}, ReferenceProof::kArgumentSuffix);
        suffixes.Account();
      }
      budget.Release(budget.ActiveBytes() - retained);
    }
    accepted = AdoptComposedSelectionOperands(graph, plan, budget, joins, pending.suffixes, pending.earlier);
  }
  if (accepted) {
    // A checked composition replays every covered operand. Once the selection
    // proof accepts it, transfer the old roots it actually covers to that one
    // proof. Independent roots (including separately checked literal regions)
    // retain their ownership. No root is removed on a failed proposal.
    if (remaining_regular) plan.phase_compositions = std::move(*remaining_regular);
    if (!replays.empty() || !plan.phase_reference_replays.empty())
      plan.phase_reference_replays = std::move(replays);
    return true;
  }
  // Rejected selection replay publishes no replacement ownership or storage.
  budget.Release(budget.ActiveBytes() - before_replay);
  for (std::size_t i = 0; i < edges.size(); ++i) { budget.Step(); plan.operations[edges[i].first.value] = original[i]; }
  plan.checked_compositions = std::move(previous);
  return false;
}
void ComposeCheckedCalls(const ValueProgram& graph, EvaluationPlan& plan, TreeCheckBudget& budget) {
  if (plan.flow != EvaluationFlow::kPhased || plan.guarded_reads.empty()) return;
  const bool references = HasUnmetReference(graph, plan, budget);
  if (references) ComposeCheckedPass(graph, plan, budget, false);
  const bool fields = plan.literals && std::any_of(plan.literals->objects.begin(), plan.literals->objects.end(),
      [&](const ObjectInit& object) {
        budget.Step();
        return object.form == LiteralForm::kStatements &&
            (plan.logical_objects.empty() || !plan.logical_objects[object.allocation.value]);
      });
  if (fields || (references && HasUnmetReference(graph, plan, budget)))
    ComposeCheckedPass(graph, plan, budget, true);
}
std::vector<std::uint8_t> VerifyPhaseCompositions(const ValueProgram& graph, const EvaluationPlan& plan,
    TreeCheckBudget& budget, const ExceptionCopyEmission* verified_emission) {
  std::vector<std::uint8_t> mask;
  const auto verify_earlier_arguments = [&](auto verify) {
    for (const auto& selected : plan.phase_selections) {
      budget.Step();
      for (const auto& operand : selected.operands) {
        budget.Step();
        Require(!operand.first || operand.composed_prefix);
        if (operand.composed_prefix) verify(operand);
      }
    }
  };
  if (plan.phase_compositions.empty() && plan.checked_compositions.empty()) {
    Require(plan.phase_reference_replays.empty());
    for (const auto& selected : plan.phase_selections) {
      budget.Step(); Require(!selected.composed_join);
    }
    std::optional<Composition> proof;
    verify_earlier_arguments([&](const PhaseArgumentOperand& argument) {
      if (!proof) {
        proof.emplace(graph, plan, budget, false, true);
        proof->BorrowVerifiedEmission(verified_emission);
      }
      proof->VerifyEarlierArgument(argument);
    });
    if (HasArraySelections(plan)) {
      if (!proof) proof.emplace(graph, plan, budget, false, true);
      proof->BorrowVerifiedEmission(verified_emission);
      proof->VerifyArraySpans();
    }
    if (proof) proof->Account();
    return VerifyResultSavedEvaluation(graph, plan, budget);
  }
  Require(plan.flow == EvaluationFlow::kPhased);
  // A replay mark selects one verification domain. Shared literal coverage
  // may allow a root in both lists, but cannot justify counting its one
  // replay mark twice or borrowing a different root's mark.
  auto ordinary_root = plan.phase_compositions.begin();
  auto checked_root = plan.checked_compositions.begin();
  const auto matches = [&](auto& next, auto end, OpId root) {
    while (next != end && *next < root) { budget.Step(); ++next; }
    return next != end && *next == root;
  };
  for (std::size_t i = 0; i < plan.phase_reference_replays.size(); ++i) {
    budget.Step();
    const auto root = plan.phase_reference_replays[i];
    Require(!i || plan.phase_reference_replays[i - 1] < root);
    const bool ordinary = matches(ordinary_root, plan.phase_compositions.end(), root);
    const bool checked = matches(checked_root, plan.checked_compositions.end(), root);
    Require(ordinary != checked);
  }
  budget.Array(mask, graph.ops.size());
  std::vector<std::optional<UseId>> prefix_ends;
  std::vector<std::optional<WorkBlockId>> joins;
  for (const auto& selected : plan.phase_selections) {
    budget.Step(); if (!selected.composed_join) continue;
    const auto* reference = selected.ComposedReference();
    Require(reference && reference->call.value < graph.ops.size() && selected.input &&
        selected.input->value < graph.uses.size());
    const auto argument = selected.composed_join->argument;
    Require(argument.value < graph.uses.size() && graph.uses[argument.value].role == OperandRole::kArgument &&
        graph.uses[argument.value].owner == decltype(OperandUse::owner){reference->call});
    if (prefix_ends.empty()) {
      budget.Array(prefix_ends, graph.ops.size());
      budget.Array(joins, graph.uses.size());
    }
    Require(!prefix_ends[reference->call.value]);
    prefix_ends[reference->call.value] = argument;
  }
  const auto reference_proof = [&](OpId root) {
    const auto input = root.value < plan.phase_references.size() ? plan.phase_references[root.value] : std::nullopt;
    Require(!input || input->value < graph.uses.size());
    return input && graph.uses[input->value].role != OperandRole::kCallee ?
        ReferenceProof::kEarlierOperand : ReferenceProof::kComplete;
  };
  Composition proof(graph, plan, budget, false, true);
  proof.BorrowVerifiedEmission(verified_emission);
  auto replay = plan.phase_reference_replays.begin();
  for (std::size_t i = 0; i < plan.phase_compositions.size(); ++i) {
    budget.Step(); const auto root = plan.phase_compositions[i];
    Require(root.value < graph.ops.size() && (!i || plan.phase_compositions[i - 1] < root));
    const auto cut = prefix_ends.empty() ? std::nullopt : prefix_ends[root.value];
    // A complete outer tree can own a nested call's composed selection.
    // Collect every replayed use's join; a root-local cut only controls the
    // prefix boundary, not which nested proofs must survive this handoff.
    const auto observations = std::span(joins);
    proof.ReplayReferences(matches(replay, plan.phase_reference_replays.end(), root));
    for (const auto node : proof.Verify(root, observations, cut, reference_proof(root))) {
      budget.Step(); Require(!mask[node.value]); mask[node.value] = 1;
      MarkCellPostfixMembers(graph, plan, node, mask, budget);
    }
  }
  proof.VerifyArraySpans();
  if (!plan.phase_compositions.empty()) MaskMemberUpdates(plan, mask, budget);
  proof.MaskLiteralMembers(mask);
  verify_earlier_arguments([&](const PhaseArgumentOperand& argument) {
    proof.VerifyEarlierArgument(argument, prefix_ends);
  });
  proof.Account();
  if (!plan.checked_compositions.empty()) {
    const bool checked_staged_arguments = !plan.phase_reference_replays.empty() &&
        PublishedCheckedLiteralReference(graph, plan, budget, [&](OpId root) {
          budget.Step(std::bit_width(plan.phase_reference_replays.size()) +
              std::bit_width(plan.checked_compositions.size()));
          return std::binary_search(plan.phase_reference_replays.begin(), plan.phase_reference_replays.end(), root) &&
              std::binary_search(plan.checked_compositions.begin(), plan.checked_compositions.end(), root);
        });
    Composition checked(graph, plan, budget, true, true, nullptr, false, checked_staged_arguments);
    checked.BorrowVerifiedEmission(verified_emission);
    replay = plan.phase_reference_replays.begin();
    const auto& member_owners = MemberUpdates(plan).owned;
    bool covers_update = false;
    for (std::size_t i = 0; i < plan.checked_compositions.size(); ++i) {
      budget.Step(); const auto root = plan.checked_compositions[i];
      Require(root.value < graph.ops.size() && (!i || plan.checked_compositions[i - 1] < root));
      const auto cut = prefix_ends.empty() ? std::nullopt : prefix_ends[root.value];
      const auto observations = std::span(joins);
      const auto literal = proof.LiteralOwner(root);
      // A regular composition can consume the complete staged literal while
      // this proof owns its checked RHS. Overlap is justified by the same
      // verified literal owner, never by a second execution of the subtree.
      const auto covered = [&](OpId id) { return literal && mask[literal->value] && proof.LiteralOwner(id) == literal; };
      checked.ReplayReferences(matches(replay, plan.phase_reference_replays.end(), root));
      for (const auto node : checked.Verify(root, observations, cut, reference_proof(root))) {
        budget.Step();
        const auto enclosing = node.value < plan.literal_fields.members.size() ? plan.literal_fields.members[node.value] : std::nullopt;
        const bool overlap = mask[node.value] != 0;
        Require(!overlap || (mask[node.value] != kComposedCellPostfixMember &&
            (covered(node) || (enclosing && mask[enclosing->value]))));
        mask[node.value] = 1;
        MarkCellPostfixMembers(graph, plan, node, mask, budget, overlap);
        covers_update |= node.value < member_owners.size() && member_owners[node.value] == node;
        if (GuardedInput(plan, node)) {
          const auto guard = *GuardedPeer(plan, node);
          Require(!mask[guard.value] || covered(guard) ||
              (enclosing && guard.value < plan.literal_fields.members.size() && plan.literal_fields.members[guard.value] == enclosing));
          mask[guard.value] = 1;
        }
      }
    }
    if (covers_update) MaskMemberUpdates(plan, mask, budget);
    checked.Account();
  }
  for (const auto& selected : plan.phase_selections) {
    budget.Step(); if (!selected.composed_join) continue;
    Require(joins[selected.input->value] == selected.composed_join->block);
  }
  const auto saved = VerifyResultSavedEvaluation(graph, plan, budget);
  if (!saved.empty()) for (std::size_t i = 0; i < mask.size(); ++i) {
    budget.Step();
    Require(!mask[i] || !saved[i] || mask[i] == saved[i]);
    mask[i] |= saved[i];
  }
  for (const auto& pair : plan.guarded_reads) {
    budget.Step();
    const auto owner = CheckedReadPlacement(plan, pair.read);
    if (owner == CheckedReadOwner::kComposition) Require(mask[pair.read.value] && mask[pair.guard.value]);
    // VerifyPhaseSelectionOperands replays exact Reference operands and their
    // guards. A separate composition may cover the pair, but never half of it.
    if (owner == CheckedReadOwner::kReference)
      Require(bool(mask[pair.read.value]) == bool(mask[pair.guard.value]));
  }
  return mask;
}
}  // namespace abcd::source
