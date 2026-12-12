// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phase_evaluation.h"
#include "sendable_module_binding.h"
#include "evaluation_failure.h"
#include "assignment_values.h"
#include "call_plan.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include "checked_read_event.h"
#include "class_key_operands.h"
#include "exception_copy_emission.h"
#include "literal_event_view.h"
#include "literal_field_forest.h"
#include "logical_evaluation.h"
#include "phase_composition.h"
#include "phase_corridor.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = EvaluationError;
void Require(bool condition, Error error) { if (!condition) throw error; }
Error PhaseStructureError(TreeStructureError error) {
  if (error == TreeStructureError::kWorkLimit) return Error::kWorkLimit;
  if (error == TreeStructureError::kResourceLimit) return Error::kResourceLimit;
  return Error::kOwnership;
}
using EffectInterval = PhaseEffectInterval;
bool NativeFunctionStore(const ValueProgram& graph, const EvaluationPlan& plan, OpId id) {
  const auto* store = std::get_if<SendableStore>(&graph.ops[id.value].operation);
  if (!store || !plan.sendable_function_storage) return false;
  const auto& slots = plan.sendable_function_storage->stores;
  const auto slot = store->address.slot.value;
  return !store->address.depth.value && slot < slots.size() && slots[slot].slot == store->address.slot &&
      slots[slot].store == id;
}
std::optional<OpId> Producer(const ValueProgram& graph, const EvaluationPlan& plan, UseId use) {
  return EvaluationProducer(graph, plan, use);
}
bool Inputs(const ValueOp& op, const OpEvaluation& placement) {
  // A phi sink changes where a result is consumed. Its expression still
  // evaluates its eager inputs before its own event (including suspension).
  const bool eager_owner = placement.kind == EvaluationKind::kRoot ||
      placement.kind == EvaluationKind::kInline || placement.kind == EvaluationKind::kPhiInput;
  return op.life == ValueLife::kLive && placement.kind != EvaluationKind::kTemplateConstruction && placement.kind != EvaluationKind::kConcurrentNotification && placement.kind != EvaluationKind::kForOfEvent && placement.kind != EvaluationKind::kForInEvent && placement.kind != EvaluationKind::kAlias &&
      placement.kind != EvaluationKind::kElidedPure && placement.kind != EvaluationKind::kMemberProjection &&
      placement.kind != EvaluationKind::kPostfixUpdate &&
      (PhaseCorridors::Expression(op.operation) ||
       (eager_owner && PhaseCorridors::ConsumesOperands(op.operation)));
}
std::vector<OpId> Roots(const ValueProgram& graph, const EvaluationPlan& plan,
    const ClassKeyOperands& class_keys, PhaseBudget& budget) {
  std::vector<OpId> roots;
  budget.Array(roots, graph.ops.size());
  // Every legal edge points to a later operation. Backward substitution gives
  // final execution owners in O(I), including arbitrarily deep pure wrappers.
  for (std::size_t i = graph.ops.size(); i != 0;) {
    budget.Step(); --i;
    roots[i] = OpId{static_cast<std::uint32_t>(i)};
    const auto& placement = plan.operations[i];
    const auto prefix = plan.argument_prefixes.Owns(roots[i]);
    if (!prefix && (placement.kind != EvaluationKind::kInline || CrossLogicalInline(graph, plan, roots[i]))) continue;
    const auto consumer = prefix ? plan.argument_prefixes.owners[i] : placement.consumer;
    const auto require_owner = [&](bool ok) { if (!ok) throw EvaluationFailure{Error::kOwnership, EvaluationAt(graph, plan, roots[i], EvaluationObligation::kPhaseRoot)}; };
    require_owner(consumer && consumer->value < graph.uses.size());
    const auto* key = class_keys.Conversion(roots[i]);
    const auto* owner = key && key->key == *consumer ? &key->creation :
        std::get_if<OpId>(&graph.uses[consumer->value].owner);
    require_owner(owner && owner->value > i && owner->value < roots.size());
    roots[i] = roots[owner->value];
  }
  return roots;
}
// The allocation can be nonthrowing while the original definitions or
// operands it owns throw. Use their dispatch, not an invented throw on the
// allocation. A mixed source tree has no single movable catch signature.
struct LiteralCatch {
  std::optional<OpId> thrower;
  bool uniform = true;
};
class ExpressionCatches {
 public:
  ExpressionCatches(const ValueProgram& graph, const EvaluationPlan& plan,
      PhaseCorridors& corridors, PhaseBudget& budget)
      : graph_(graph), plan_(plan), corridors_(corridors) {
    // A native descriptor installation shares the allocation's source
    // expression. Its original ports must agree on what the catch can see.
    for (const auto& site : plan.object_definitions) {
      budget.Step();
      if (!corridors_.HasLocalHandler(site.creation)) continue;
      const auto check = [&](OpId event) {
        if (corridors_.SameDispatch(event, site.creation))
          Require(corridors_.SameCatch(event, site.creation), Error::kCatchState);
      };
      check(site.definition);
      for (const auto& method : site.Methods()) {
        budget.Step();
        if (method.operation) check(*method.operation);
      }
    }
    if (!plan.literals) return;
    bool native = ArrayInitializations(plan) != nullptr;
    for (const auto& object : plan.literals->objects) {
      budget.Step(); native |= object.form == LiteralForm::kExpression;
    }
    if (!native) return;
    std::size_t event_bytes;
    {
      TreeCheckBudget census(budget.Remaining());
      const auto events = BuildLiteralEventView(graph, plan, census);
      event_bytes = events.events.capacity() * sizeof(events.events.front());
      budget.Charge(census.Bytes(), census.Work());
      budget.Release(census.Bytes() - event_bytes);
      for (const auto& event : events.events) {
        budget.Step();
        if (!event || !event->exception_exit) continue;
        if (literals_.empty()) {
          budget.Array(literals_, graph.ops.size());
          // Intern once: a large representative snapshot must not be scanned
          // again for every member or later consumer of its initializer.
          if (plan.exceptions && !plan.exceptions->slots.empty()) {
            TreeCheckBudget copies(budget.Remaining());
            snapshots_ = IndexExceptionSnapshots(graph, plan, copies);
            const auto retained = snapshots_.capacity() * sizeof(snapshots_.front());
            budget.Charge(copies.Bytes(), copies.Work());
            budget.Release(copies.Bytes() - retained);
          }
        }
        auto& signature = literals_[event->allocation.value];
        if (!signature.thrower) signature.thrower = event->operation;
        else if (signature.uniform)
          signature.uniform = SameThrowState(*signature.thrower, event->operation);
      }
    }
    // Only the catch signature and interned snapshot IDs survive the census.
    budget.Release(event_bytes);
  }
  bool MayThrow(OpId op) const {
    return LiteralThrower(op).has_value() || EvaluationMayThrow(graph_, plan_, op);
  }
  bool SameCatch(OpId producer, OpId consumer) const {
    const auto from = LiteralThrower(producer), to = LiteralThrower(consumer);
    if ((from && !literals_[producer.value].uniform) || (to && !literals_[consumer.value].uniform)) return false;
    // A native declaration still evaluates its initializer at the original
    // effect position. Its private slot store adds no exception dispatch.
    if (!to && NativeFunctionStore(graph_, plan_, consumer))
      return corridors_.PreservesCatchAt(from.value_or(producer), consumer);
    // The eager forest may give a pure Phi arm the original throw's save
    // in the uniform domain. Its complete owner still goes through the
    // shared exception-copy emission proof before publishing the plan.
    if (!to && (!from || !EvaluationMayThrow(graph_, plan_, consumer)))
      return corridors_.SameCatch(from.value_or(producer), consumer, plan_.exception_stage_domain);
    return SameThrowState(from.value_or(EvaluationThrowSite(plan_, producer)),
                          to.value_or(EvaluationThrowSite(plan_, consumer)));
  }
 private:
  bool SameThrowState(OpId producer, OpId consumer) const {
    return corridors_.SameDispatch(producer, consumer) &&
        (snapshots_.empty() || snapshots_[producer.value] == snapshots_[consumer.value]);
  }
  std::optional<OpId> LiteralThrower(OpId op) const {
    return literals_.empty() ? std::nullopt : literals_[op.value].thrower;
  }
  const ValueProgram& graph_;
  const EvaluationPlan& plan_;
  PhaseCorridors& corridors_;
  std::vector<LiteralCatch> literals_;
  std::vector<std::optional<std::uint32_t>> snapshots_;
};
struct RetryPartition {
  std::span<const OpId> roots;
  std::span<const std::uint8_t> rejected;
};
// Schedule rewrites only a root, once, into an inline producer. Keep every
// other original field, including an engaged consumer's full raw ID.
struct RootPlacementUndo {
  OpId operation;
  UseId consumer;
  std::optional<TemporaryReason> temporary;
  LogicalObservations observations;
  bool has_consumer;

  OpEvaluation Original() const {
    return {EvaluationKind::kRoot, has_consumer ? std::optional{consumer} : std::nullopt,
        temporary, observations};
  }
};
template<class T> void Retire(std::vector<T>& scratch, PhaseBudget& budget) {
  const auto bytes = scratch.capacity() * sizeof(T);
  std::vector<T>{}.swap(scratch);
  budget.Release(bytes);
}
template<class T> void ReserveScratch(std::vector<T>& scratch, std::size_t required,
    std::size_t limit, PhaseBudget& budget) {
  const auto previous = scratch.capacity();
  if (required <= previous) return;
  constexpr auto width = sizeof(T);
  const auto geometric = previous > limit / 2 ? limit : 2 * previous;
  const auto capacity = std::min({std::max(required, geometric), limit, budget.Remaining().bytes / width});
  Require(capacity >= required, Error::kResourceLimit);
  budget.Charge(capacity * width, scratch.size());
  scratch.reserve(capacity);
  budget.Release(previous * width);
  budget.Charge((scratch.capacity() - capacity) * width, 0);
}
void SaveRoot(std::vector<RootPlacementUndo>& undo, OpId operation, const OpEvaluation& original,
    std::size_t operations, PhaseBudget& budget) {
  ReserveScratch(undo, undo.size() + 1, operations, budget);
  budget.Step();
  undo.push_back({operation, original.consumer.value_or(UseId{}), original.temporary,
      original.logical_observations, original.consumer.has_value()});
}
void Schedule(const ValueProgram& graph, EvaluationPlan& plan, PhaseCorridors& corridors,
    const ExpressionCatches& catches, std::vector<EffectInterval>& intervals, PhaseBudget& budget,
    std::size_t effect_extent, const RetryPartition* retry, std::vector<RootPlacementUndo>* undo,
    std::span<const OpId> lexical_receiver_checks, const ClassKeyOperands& class_keys) {
  const bool native_prefixes = plan.receiver_uses == ReceiverUses::kMemberReference;
  std::vector<std::optional<OpId>> discarded;
  // Only native References use this index. The end of a composite interval
  // can include events owned by a literal, an update or a guarded read.
  const auto index_prefix = [&](OpId root, std::size_t coordinate) {
    if (coordinate >= discarded.size()) {
      const auto limit = graph.ops.size() + graph.blocks.size();
      Require(coordinate < limit, Error::kInvalidGraph);
      ReserveScratch(discarded, std::max(coordinate + 1, effect_extent), limit, budget);
      const auto size = std::min(limit, discarded.capacity());
      budget.Step(size - discarded.size());
      discarded.resize(size);
    }
    discarded[coordinate] = root;
  };
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step(); const OpId id{static_cast<std::uint32_t>(i)};
    if (retry && !retry->rejected[retry->roots[i].value]) continue;
    const auto& op = graph.ops[i];
    auto expected = corridors.EffectsBefore(id);
    intervals[i] = corridors.Interval(id);
    if (native_prefixes) {
      if (const auto interval = corridors.CheckedPrefixInterval(id)) {
        if (const auto base = corridors.EffectBase(id)) {
          intervals[i] = *interval;
          index_prefix(id, *base + interval->end);
        }
      }
    }
    if (native_prefixes && intervals[i].count && std::holds_alternative<ValueSuperCheck>(op.operation) &&
        std::ranges::binary_search(lexical_receiver_checks, id) && ReceiverArgumentLoad(graph, plan, id)) {
      if (const auto base = corridors.EffectBase(id)) index_prefix(id, *base + intervals[i].end);
    }
    // The key's SSA use is the later member installation. In source its
    // conversion belongs to the class expression, after the heritage operand.
    const auto keys = class_keys.ForClass(id);
    for (auto it = keys.rbegin(); it != keys.rend(); ++it) {
      budget.Step();
      const auto producer = it->conversion;
      const auto child = intervals[producer.value];
      if ((retry && retry->roots[producer.value] != retry->roots[i]) ||
          plan.operations[producer.value].kind != EvaluationKind::kRoot ||
          !child.count || child.end != expected || !corridors.BeforeInSequence(producer, id) ||
          !catches.SameCatch(producer, id)) break;
      Require(child.count <= expected, Error::kInvalidGraph);
      expected -= child.count;
      intervals[i].count += child.count;
      if (undo) SaveRoot(*undo, producer, plan.operations[producer.value], graph.ops.size(), budget);
      plan.operations[producer.value] = {EvaluationKind::kInline, it->key, {}};
    }
    if (IsArrayInitialization(plan, id) || NestedLiteralUse(plan, id) ||
        !Inputs(op, plan.operations[i])) continue;
    const auto shape = DescribeEvaluation(op.operation);
    Require(shape && shape->Count() == op.use_count, Error::kInvalidGraph);
    const OpId* assignment_owner = nullptr;
    if (!op.result && i < plan.assignment_consumers.size() && plan.assignment_consumers[i] &&
        !catches.MayThrow(id))
      assignment_owner = std::get_if<OpId>(&graph.uses[plan.assignment_consumers[i]->value].owner);
    // Consume an effect suffix in reverse syntax order. Failed choices keep
    // their original snapshots, never substitute .call or reorder arguments.
    const auto own_operand = [&](UseId use) {
      const auto& occurrence = graph.uses[use.value];
      const auto producer = Producer(graph, plan, use);
      if (!producer || shape->NeedsSnapshot(plan, id, occurrence.role) ||
          occurrence.role == OperandRole::kReceiver || PredicateSnapshot(graph, op, occurrence.operand)) return;
      if (retry && retry->roots[producer->value] != retry->roots[i]) return;
      const auto child = intervals[producer->value];
      // A resultless consumer normally owns its whole execution. A certified
      // assignment result carries the store and its RHS to the consumer of
      // that occurrence, where the complete forest's catch is checked.
      const bool branch = std::holds_alternative<ValueBranch>(op.operation);
      // The first pass proposes a forest, not a publishable schedule. Include
      // a control consumer so rejection can partition the entire owned tree:
      // retain throwing producers, then compose its pure comparison suffix.
      // Otherwise an early getter/comparison choice hides that legal suffix.
      if (!op.result && !assignment_owner && child.count && (retry || !branch) &&
          !(NativeFunctionStore(graph, plan, id)
              ? (!catches.MayThrow(*producer) || catches.SameCatch(*producer, id))
              : corridors.SameCatch(*producer, id))) return;
      // Normal control has no throw dispatch. The partitioned final forest
      // still admits only pure children; provisional effects are rejected below.
      if (retry && branch && child.count) return;
      if (plan.operations[producer->value].kind != EvaluationKind::kRoot ||
          (child.count && child.end != expected) ||
          !corridors.CanFuse(*producer, id, use)) return;
      // Retry inside the original rejected tree. A result-forwarding
      // assignment borrows its certified consumer's catch signature, since
      // the store itself may have no throw edge. The final forest still
      // verifies dispatch for every throwing occurrence.
      if (retry && child.count && catches.MayThrow(*producer) &&
          !catches.SameCatch(*producer, assignment_owner ? *assignment_owner : id)) return;
      Require(child.count <= expected, Error::kInvalidGraph);
      expected -= child.count; intervals[i].count += child.count;
      if (undo) SaveRoot(*undo, *producer, plan.operations[producer->value], graph.ops.size(), budget);
      plan.operations[producer->value] = {EvaluationKind::kInline, use, {}};
    };
    std::optional<OpId> callee;
    if (!discarded.empty() && NeedsMemberReference(graph, plan, id)) callee = MemberProperty(graph, plan, id);
    std::optional<OpId> receiver_check;
    std::optional<UseId> receiver_argument;
    const auto base = corridors.EffectBase(id);
    for (std::uint32_t ordinal = op.use_count; ordinal != 0; --ordinal) {
      budget.Step(); const UseId use{op.first_use.value + ordinal - 1};
      own_operand(use);
      if (!base || !callee || !EagerCallArgument(op, graph.uses[use.value])) continue;
      const auto rhs_save = ArgumentAssignmentSave(graph, plan, use);
      const auto ends_before_prefix = [&](OpId save) {
        return intervals[save.value].count && intervals[save.value].end == expected;
      };
      std::optional<OpId> later;
      while (expected) {
        budget.Step();
        auto proposed = *base + expected < discarded.size() ? discarded[*base + expected] : std::nullopt;
        if (!proposed && later) {
          proposed = ArgumentPrefixSnapshot(graph, plan, *later, ends_before_prefix, budget);
          if (!proposed && rhs_save && ends_before_prefix(*rhs_save)) proposed = *rhs_save;
          if (proposed) {
            TreeCheckBudget uses(budget.Remaining());
            if (!ArgumentSnapshotReadsFollow(graph, plan, *proposed, use, uses)) proposed.reset();
            budget.Step(uses.Work());
          }
        }
        if (!proposed) break;
        const auto prefix = *proposed;
        const auto interval = intervals[prefix.value];
        if (plan.argument_prefixes.Owns(prefix) || (retry && retry->roots[prefix.value] != retry->roots[i]) ||
            !corridors.BeforeInSequence(*callee, prefix) || !corridors.BeforeInSequence(prefix, id) ||
            corridors.NeedsLocalStage(prefix) || (catches.MayThrow(prefix) && !catches.SameCatch(prefix, id))) break;
        const auto receiver = lexical_receiver_checks.empty() ? std::nullopt :
            ReceiverArgumentLoad(graph, plan, prefix);
        if (receiver && receiver_check != prefix) {
          receiver_check = prefix;
          TreeCheckBudget uses(budget.Remaining());
          receiver_argument = FirstReceiverArgumentUse(graph, plan, *receiver, prefix, uses);
          budget.Step(uses.Work());
        }
        if (receiver && (receiver_argument != use || plan.argument_prefixes.Owns(*receiver) ||
            (retry && retry->roots[receiver->value] != retry->roots[i]) ||
            !corridors.BeforeInSequence(*callee, *receiver) ||
            !corridors.BeforeInSequence(*receiver, prefix) || corridors.NeedsLocalStage(*receiver) ||
            (catches.MayThrow(*receiver) && !catches.SameCatch(*receiver, id)) ||
            !intervals[receiver->value].count || intervals[receiver->value].end + interval.count != expected)) break;
        Require(interval.count && interval.count <= expected && interval.end == expected, Error::kOrder);
        if (plan.argument_prefixes.owners.empty()) budget.Array(plan.argument_prefixes.owners, graph.ops.size());
        plan.argument_prefixes.owners[prefix.value] = use;
        expected -= interval.count; intervals[i].count += interval.count;
        if (receiver) {
          const auto load_interval = intervals[receiver->value];
          Require(load_interval.count <= expected, Error::kOrder);
          plan.argument_prefixes.owners[receiver->value] = use;
          expected -= load_interval.count; intervals[i].count += load_interval.count;
        }
        later = receiver.value_or(prefix);
      }
    }
    if (native_prefixes && base && intervals[i].count &&
        (NormalDiscardedExpression(op, plan.operations[i]) || ArgumentWriteEffect(graph, plan, id)))
      index_prefix(id, *base + intervals[i].end);
  }
  Retire(discarded, budget);
}
void PublishArgumentPrefixes(const ValueProgram& graph, EvaluationPlan& plan, PhaseBudget& budget) {
  auto& prefixes = plan.argument_prefixes;
  if (prefixes.owners.empty()) return;
  const auto count = std::ranges::count_if(prefixes.owners, [&](const auto& owner) {
    budget.Step(); return owner.has_value();
  });
  if (!count) { prefixes = {}; return; }
  budget.Array(prefixes.roots, count);
  budget.Array(prefixes.operands, graph.uses.size());
  for (const auto use : prefixes.owners) {
    budget.Step(); if (use) ++prefixes.operands[use->value].count;
  }
  std::size_t next = 0;
  for (auto& range : prefixes.operands) {
    budget.Step(); next += range.count; range.first = next;
  }
  // Fill each range backward in original topological order. The range's
  // first index doubles as the cursor, avoiding a second per-use table.
  for (std::size_t i = prefixes.owners.size(); i-- > 0;) {
    budget.Step(); if (const auto use = prefixes.owners[i])
      prefixes.roots[--prefixes.operands[use->value].first] = OpId{static_cast<std::uint32_t>(i)};
  }
}
}  // namespace
bool CrossEvaluationInline(const ValueProgram& graph, const EvaluationPlan& plan, OpId producer) {
  const auto& placement = plan.operations[producer.value];
  const bool closed = plan.flow == EvaluationFlow::kNormal && producer.value < plan.closed_expressions.size() &&
      plan.closed_expressions[producer.value] && plan.closed_expressions[producer.value] == placement.consumer &&
      IsClosedPureValue(graph, producer);
  if ((plan.flow != EvaluationFlow::kPhased && !closed) ||
      (placement.kind != EvaluationKind::kInline && placement.kind != EvaluationKind::kNestedLiteral) ||
      !placement.consumer) return false;
  if (CrossLogicalInline(graph, plan, producer)) {
    // A transport can retain its already scheduled phased inline placement.
    // The logical proof still owns the final occurrence. The original
    // operand traversal must also follow the unchanged cross-phase use.
    if (producer.value >= plan.phase_transports.size() || !plan.phase_transports[producer.value] ||
        BeforeLogicalFusion(graph, plan, producer.value) != placement) return false;
  }
  const auto* owner = std::get_if<OpId>(&graph.uses[placement.consumer->value].owner);
  return owner && graph.ops[owner->value].block != graph.ops[producer.value].block;
}
std::variant<PhaseEvaluationCost, EvaluationFailure> BuildPhaseExpressions(
    const ValueProgram& graph, EvaluationPlan& plan, SemanticBudget allowance,
    const ClassKeyOperands& class_keys, std::span<const OpId> lexical_receiver_checks) {
  try {
    if (plan.flow != EvaluationFlow::kPhased) return PhaseEvaluationCost{};
    PhaseBudget budget(allowance);
    std::size_t effect_extent = 0;
    PhaseCorridors corridors(graph, plan, budget, effect_extent);
    const ExpressionCatches catches(graph, plan, corridors, budget);
    std::vector<EffectInterval> intervals;
    std::vector<RootPlacementUndo> undo;
    budget.Array(intervals, graph.ops.size());
    Schedule(graph, plan, corridors, catches, intervals, budget, effect_extent, nullptr, &undo,
        lexical_receiver_checks, class_keys);
    const auto roots = Roots(graph, plan, class_keys, budget);
    std::vector<std::uint8_t> rejected;
    budget.Array(rejected, graph.ops.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); const OpId id{static_cast<std::uint32_t>(i)};
      if ((plan.operations[i].kind == EvaluationKind::kInline || plan.argument_prefixes.Owns(id)) &&
          corridors.IsEvent(id) &&
          (std::holds_alternative<ValueBranch>(graph.ops[roots[i].value].operation) ||
           (catches.MayThrow(id) &&
            !catches.SameCatch(id, roots[i])))) rejected[roots[i].value] = 1;
    }
    // Restore only rejected trees, then partition them in one constrained pass.
    // Accepted trees remain untouched. No fixed-point retry or ancestor walks;
    // final independent verification still checks every resulting subtree.
    for (const auto& changed : undo) {
      budget.Step();
      const auto op = changed.operation.value;
      if (rejected[roots[op].value]) plan.operations[op] = changed.Original();
    }
    Retire(undo, budget);
    const auto prefixes = std::min(roots.size(), plan.argument_prefixes.owners.size());
    for (std::size_t i = 0; i < prefixes; ++i) {
      budget.Step();
      if (rejected[roots[i].value]) plan.argument_prefixes.owners[i].reset();
    }
    const RetryPartition retry{roots, rejected};
    Schedule(graph, plan, corridors, catches, intervals, budget, effect_extent, &retry, nullptr,
        lexical_receiver_checks, class_keys);
    PublishArgumentPrefixes(graph, plan, budget);
    return budget.Cost();
  } catch (TreeStructureError error) {
    return PhaseStructureError(error);
  } catch (LiteralEventError) {
    return Error::kOwnership;
  } catch (const EvaluationFailure& error) { return error;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
namespace {
// The checked mutation owns its raw read/convert/operation/write events.
// Replay its source inputs once, in their actual order within that interval.
EffectInterval ReplayMemberUpdate(const EvaluationPlan& plan, const MemberUpdate& update,
    PhaseCorridors& corridors, std::span<const EffectInterval> intervals,
    std::span<std::uint8_t> consumed, PhaseBudget& budget) {
  EffectInterval interval;
  std::optional<OpId> previous;
  const auto append = [&](OpId operation) {
    budget.Step();
    Require((!previous || corridors.BeforeInSequence(*previous, operation)) &&
        interval.Append(intervals[operation.value]), Error::kOrder);
    previous = operation;
    if (operation != update.write) {
      Require(!consumed[operation.value], Error::kOwnership);
      consumed[operation.value] = 1;
    }
  };
  const auto inputs = [&](bool rhs) {
    for (const auto& input : update.inputs) {
      if ((input.use == update.rhs) != rhs) continue;
      const auto& placement = plan.operations[input.producer.value];
      Require(placement.kind == EvaluationKind::kInline && placement.consumer == input.use,
          Error::kOwnership);
      append(input.producer);
    }
  };
  for (const auto& port : update.ports) {
    if (port.phase == MemberUpdatePhase::kGet) inputs(false);
    if (port.phase == MemberUpdatePhase::kOperation) inputs(true);
    append(port.operation);
  }
  return interval;
}

enum class ProjectionReplay { kAll, kLiteralFields, kNone };
std::variant<PhaseEvaluationCost, EvaluationFailure> CheckPhaseExpressionForest(
    const ValueProgram& graph, const EvaluationPlan& plan, SemanticBudget allowance, ProjectionReplay replay,
    const ExceptionCopyEmission* verified_emission = nullptr, const ClassKeyOperands* checked_keys = nullptr) {
  try {
    if (plan.flow != EvaluationFlow::kPhased) return PhaseEvaluationCost{};
    TreeCheckBudget selected_budget(allowance);
    if (replay == ProjectionReplay::kAll &&
        (!plan.phase_children.empty() || !plan.phase_selections.empty() ||
         !plan.phase_transports.empty() || !plan.phase_prefixes.empty() || !plan.phase_references.empty() ||
         !plan.logical_values.empty() || !plan.phase_compositions.empty())) {
      VerifyPhaseSelectionOperands(graph, plan, selected_budget);
      selected_budget.Release(selected_budget.ActiveBytes());
    }
    if (replay != ProjectionReplay::kNone) {
      VerifyLiteralFieldForests(graph, plan, selected_budget);
      selected_budget.Release(selected_budget.ActiveBytes());
    }
    // Composed trees are proved whole by their own ordered-event equations;
    // ordinary corridor coordinates are never mixed into the same equation.
    const auto composed = VerifyPhaseCompositions(graph, plan, selected_budget, verified_emission);
    // Only coverage survives composition replay. Charge sequential proof
    // peaks separately while keeping the mask live for the corridor check.
    selected_budget.Release(selected_budget.ActiveBytes() - composed.capacity() * sizeof(composed.front()));
    const auto in_composition = [&](std::size_t op) { return !composed.empty() && composed[op]; };
    std::optional<ClassKeyOperands> local_keys;
    if (!checked_keys) local_keys.emplace(graph, plan, selected_budget);
    const auto& class_keys = checked_keys ? *checked_keys : *local_keys;
    PhaseBudget budget(selected_budget.Remaining());
    PhaseCorridors corridors(graph, plan, budget);
    const ExpressionCatches catches(graph, plan, corridors, budget);
    const auto roots = Roots(graph, plan, class_keys, budget);
    std::vector<EffectInterval> intervals;
    std::vector<std::uint8_t> consumed;
    budget.Array(intervals, graph.ops.size()); budget.Array(consumed, graph.ops.size());
    const auto& member_events = MemberUpdates(plan).events;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); const OpId id{static_cast<std::uint32_t>(i)};
      const auto& op = graph.ops[i];
      const auto end = corridors.EffectsBefore(id);
      intervals[i] = corridors.Interval(id);
      if (plan.argument_prefixes.Owns(id)) {
        if (const auto interval = corridors.CheckedPrefixInterval(id)) intervals[i] = *interval;
      }
      if (plan.operations[i].kind == EvaluationKind::kCellUpdate) {
        Require(!composed.empty() && composed[i] == kComposedCellPostfixMember, Error::kOwnership);
        continue;
      }
      const auto keys = class_keys.ForClass(id);
      const bool eager = Inputs(op, BeforeLogicalFusion(graph, plan, i));
      if (in_composition(i) || MemberUpdateIntrinsic(plan,{static_cast<std::uint32_t>(i)}) || IsArrayInitialization(plan, {static_cast<std::uint32_t>(i)}) ||
          NestedLiteralUse(plan, id) || (!eager && keys.empty())) continue;
      if (!member_events.empty() && member_events[i] == id) {
        const auto* update = MemberUpdateAt(plan, id);
        Require(update, Error::kOwnership);
        intervals[i] = ReplayMemberUpdate(plan, *update, corridors, intervals, consumed, budget);
        continue;
      }
      const auto shape = DescribeEvaluation(op.operation);
      Require(shape && shape->Count() == op.use_count, Error::kInvalidGraph);
      const bool native_initializer = plan.operations[i].kind == EvaluationKind::kInitializer &&
          IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, id);
      EffectInterval children;
      // Independent forward equations: proposed ordered child intervals must
      // concatenate without gaps/overlap, then end immediately before this op.
      for (std::uint32_t ordinal = 0; eager && ordinal < op.use_count; ++ordinal) {
        budget.Step(); const UseId use{op.first_use.value + ordinal};
        const auto prefixes = plan.argument_prefixes.For(use);
        if (!prefixes.empty()) {
          auto before = corridors.ArgumentPrefixStart(id, use);
          Require(before.has_value(), Error::kOwnership);
          for (std::size_t position = 0; position < prefixes.size(); ++position) {
            budget.Step(); const auto prefix = prefixes[position];
            Require(corridors.MatchesArgumentPrefix(*before, id, use, prefixes, position) &&
                !consumed[prefix.value] &&
                (!catches.MayThrow(prefix) || catches.SameCatch(prefix, id)) && intervals[prefix.value].count,
                Error::kOrder);
            Require(children.Append(intervals[prefix.value]), Error::kOrder);
            consumed[prefix.value] = 1; before = prefix;
          }
        }
        const auto producer = Producer(graph, plan, use);
        if (!producer || plan.operations[producer->value].kind != EvaluationKind::kInline ||
            CrossLogicalInline(graph, plan, *producer)) continue;
        const auto& occurrence = graph.uses[use.value];
        if (IsMemberReceiver(graph, plan, occurrence)) continue;
        // Literal verification already matched this definition to its private
        // allocation. The native initializer's base is implicit, even when
        // the completed object is consumed by a different inline operand.
        // Explicit keys and RHS expressions still participate in this replay.
        if (native_initializer && occurrence.role == OperandRole::kBase &&
            producer->value < plan.logical_objects.size() && plan.logical_objects[producer->value]) continue;
        const auto child = intervals[producer->value];
        Require(!std::holds_alternative<ValueBranch>(op.operation) || child.count == 0, Error::kOrder);
        Require(plan.operations[producer->value].consumer == use && !consumed[producer->value] &&
            !shape->NeedsSnapshot(plan, id, occurrence.role) && occurrence.role != OperandRole::kReceiver &&
            !PredicateSnapshot(graph, op, occurrence.operand) &&
            corridors.CanFuse(*producer, id, use), Error::kOrder);
        consumed[producer->value] = 1;
        Require(children.Append(child), Error::kOrder);
      }
      for (const auto& key : keys) {
        budget.Step();
        const auto producer = key.conversion;
        const auto& placement = plan.operations[producer.value];
        const auto interval = intervals[producer.value];
        if (placement.kind != EvaluationKind::kInline || placement.consumer != key.key ||
            consumed[producer.value] || !corridors.BeforeInSequence(producer, id) ||
            !catches.SameCatch(producer, id) || !interval.count || !children.Append(interval))
          throw EvaluationFailure{Error::kOrder,
              EvaluationAt(graph, plan, producer, EvaluationObligation::kPhaseConsumption)};
        consumed[producer.value] = 1;
      }
      if (children.count) {
        Require(children.end == end, Error::kOrder);
        intervals[i].count += children.count;
      }
    }
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); const OpId id{static_cast<std::uint32_t>(i)};
      if (!(plan.operations[i].kind != EvaluationKind::kInline || consumed[i] || in_composition(i) ||
          CrossLogicalInline(graph, plan, id)))
        throw EvaluationFailure{Error::kOwnership, EvaluationAt(graph, plan, id, EvaluationObligation::kPhaseConsumption)};
      if (plan.argument_prefixes.Owns(id)) {
        // A reached literal's replay checked the very same prefix occurrence.
        const bool literal_member = i < plan.literal_fields.members.size() && plan.literal_fields.members[i];
        Require(consumed[i] || (in_composition(i) && literal_member), Error::kOwnership);
      }
      if ((plan.operations[i].kind == EvaluationKind::kInline || plan.argument_prefixes.Owns(id)) && !in_composition(i) &&
          !CrossLogicalInline(graph, plan, id) &&
          corridors.IsEvent(id) && catches.MayThrow(id))
        Require(catches.SameCatch(id, roots[i]), Error::kOrder);
    }
    const auto cost = budget.Cost();
    return PhaseEvaluationCost{
        std::max(selected_budget.Bytes(), selected_budget.ActiveBytes() + cost.bytes),
        selected_budget.Work() + cost.work};
  } catch (TreeStructureError error) {
    return PhaseStructureError(error);
  } catch (LiteralEventError) {
    return Error::kOwnership;
  } catch (const EvaluationFailure& error) { return error;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace
std::variant<PhaseEvaluationCost, EvaluationFailure> VerifyPhaseExpressions(
    const ValueProgram& graph, const EvaluationPlan& plan, SemanticBudget allowance) {
  return CheckPhaseExpressionForest(graph, plan, allowance, ProjectionReplay::kAll);
}

std::variant<PhaseEvaluationCost, EvaluationFailure> VerifyPhaseExpressionForest(
    const ValueProgram& graph, const EvaluationPlan& plan, SemanticBudget allowance) {
  return CheckPhaseExpressionForest(graph, plan, allowance, ProjectionReplay::kLiteralFields);
}

std::variant<PhaseEvaluationCost, EvaluationFailure> VerifyPhaseExpressionForest(
    const ValueProgram& graph, const EvaluationPlan& plan, SemanticBudget allowance,
    CheckedPhaseProjection checked, const ClassKeyOperands& class_keys) {
  return CheckPhaseExpressionForest(graph, plan, allowance, ProjectionReplay::kNone, &checked.Emission(), &class_keys);
}
}  // namespace abcd::source
