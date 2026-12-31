// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "literal_field_forest.h"

#include "../analysis/phased_availability_scope.h"
#include "assignment_values.h"
#include "call_plan.h"
#include "checked_read_event.h"
#include "effect_order.h"
#include "derived_native_protocol.h"
#include "evaluation_aliases.h"
#include "evaluation_failure.h"
#include "evaluation_sequence.h"
#include "literal_event_view.h"
#include "logical_evaluation.h"
#include "logical_regions.h"
#include "phase_composition.h"
#include "phase_corridor.h"
#include "phase_predicate_prefix.h"

#include <bit>
#include <utility>

namespace abcd::source {
namespace {
using namespace analysis;
void Require(bool ok) {
  if (!ok) throw EvaluationError::kOwnership;
}
std::optional<OpId> ObservedConstruction(const ValueProgram& graph, const EvaluationPlan& plan,
    UseId input, std::span<const std::optional<OpId>> definitions) {
  const auto& use = graph.uses[input.value];
  if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use)) return {};
  const auto* owner = std::get_if<OpId>(&use.owner);
  if (owner) {
    const auto kind = plan.operations[owner->value].kind;
    if (kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure) return {};
  }
  const auto operand = ResolveEvaluationOperand(plan, use.operand);
  const auto* value = std::get_if<ValueId>(&operand);
  const auto* origin = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
  if (!origin) return {};
  const auto allocation = origin->op;
  if (!owner) return allocation;
  if (IsPrivateMemberReceiverUse(EvaluationMemberOwners(plan), *owner, allocation, use.role)) return {};
  if (definitions[owner->value] == allocation && use.role == OperandRole::kBase &&
      graph.ops[owner->value].first_use == input) return {};
  return allocation;
}
bool ConstructionReadFollows(const ValueProgram& graph, const EffectOrder& order,
    OpId last, const OperandUse& use) {
  if (const auto* owner = std::get_if<OpId>(&use.owner)) {
    const auto& observer = graph.ops[owner->value];
    return order.Before(graph, last, observer.block, observer.order);
  }
  const auto* input = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
  if (!input) return false;
  const auto& edge = graph.edges[input->value];
  // A copy on an outgoing edge reads at its source. A write in Before
  // has not committed there, even when the edge continues normally.
  if (edge.kind == FlowEdgeKind::kException ||
      (edge.source == graph.ops[last.value].block && order->completions[last.value] != edge.source))
    return false;
  return order.Before(graph, last, edge.source, graph.blocks[edge.source.value].op_count);
}
enum class FieldComposition : std::uint8_t { kNone, kRoot, kInline };
// The source forest is functional. Inline operands, native selected arms and
// verified guards retain their original parents. A checked predicate save
// belongs to its assignment occurrence, so its read stays inside the
// predicate and its later uses still observe the saved binding. A staged
// definition stays a boundary until the entire field interval is checked.
std::vector<OpId> Roots(const ValueProgram& graph, const EvaluationPlan& plan,
                        const LiteralFieldCandidates& candidates,
                        std::span<const SelectionRegion> regions,
                        std::span<const PhaseSelectionOperand> bindings,
                        std::span<FieldComposition> compositions) {
  std::vector<std::optional<OpId>> parent;
  std::vector<OpId> roots, stack;
  std::vector<std::uint8_t> state;
  parent.resize(graph.ops.size());
  roots.resize(graph.ops.size());
  stack.resize(graph.ops.size());
  state.resize(graph.ops.size());
  std::vector<std::optional<OpId>> phi_owners;
  phi_owners.resize(graph.values.size());
  for (std::size_t i = 0; i < plan.logical_values.size(); ++i) {
    phi_owners[i] = plan.logical_values[i];
  }
  for (const auto& binding : bindings) {
    phi_owners[binding.value.value] = binding.branch;
  }
  const auto owner = [&](UseId use) -> std::optional<OpId> {
    const auto& o = graph.uses[use.value].owner;
    if (const auto* id = std::get_if<OpId>(&o)) return *id;
    const auto v = std::get<ValueId>(o);
    return phi_owners[v.value];
  };
  const auto member_owners = EvaluationMemberOwners(plan);
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto& p = plan.operations[i];
    if (p.kind == EvaluationKind::kMemberProjection)
      parent[i] = ObjectInstallationOwner(graph, member_owners, i);
    if ((p.kind == EvaluationKind::kInline ||
         p.kind == EvaluationKind::kNestedLiteral ||
         p.kind == EvaluationKind::kPhiInput ||
         p.kind == EvaluationKind::kLogicalValue ||
         p.kind == EvaluationKind::kPredicateSnapshot) &&
        p.consumer)
      parent[i] = owner(*p.consumer);
    const OpId id{static_cast<std::uint32_t>(i)};
    if (plan.argument_prefixes.Owns(id))
      parent[i] = owner(*plan.argument_prefixes.owners[i]);
    if (i < plan.phase_prefixes.size() && plan.phase_prefixes[i])
      parent[i] = plan.phase_prefixes[i];
    if (i < plan.phase_children.size() && plan.phase_children[i])
      parent[i] = plan.phase_children[i];
    if (const auto conversion = InlinePostfixOwner(graph, plan, id)) parent[i] = conversion;
  }
  for (const auto& binding : bindings) {
    if (const auto* arm = std::get_if<PhaseSelectionArm>(&binding.owner))
      parent[binding.branch.value] = arm->parent;
    for (const auto prefix : binding.prefix) {
      parent[prefix.value] = binding.branch;
    }
  }
  // A sealed selection owns scalar tests and discarded arm expressions as
  // well as its phi inputs. Preserve those edges in the field projection;
  // treating a conditional effect as an independent field root splits order.
  if (!plan.phase_selections.empty()) for (const auto& region : regions) {
    if (!FindPhaseSelectionOperand(graph, plan, region.branch)) continue;
    for (const auto& condition : region.conditions) {
      if (condition.branch != region.branch) parent[condition.branch.value] = region.branch;
    }
    for (const auto effect : region.arm_effects) {
      parent[effect.value] = region.branch;
    }
  }
  if (plan.literals) {
    const auto literals = BuildLiteralEventView(graph, *plan.literals);
    for (std::size_t i = 0; i < literals.events.size(); ++i) {
      if (literals.events[i] && literals.events[i]->allocation.value != i)
        parent[i] = literals.events[i]->allocation;
    }
  }
  // An inline construction may be the only nested object in the
  // forest. Its definitions must not depend on an unrelated phi arm.
  if (plan.literals && !plan.logical_objects.empty()) for (const auto& object : plan.literals->objects) {
    const auto id = object.allocation;
    const auto kind = plan.operations[id.value].kind;
    // These definitions already belong to a verified construction in the
    // selected operand forest. Leave original field-prefix candidates to
    // their separate interval proof.
    if (!plan.logical_objects[id.value] || candidates.executions[id.value] ||
        (kind != EvaluationKind::kPhiInput && kind != EvaluationKind::kInline)) continue;
    for (const auto field : std::span(plan.literals->definitions).subspan(object.first, object.count)) {
      Require(!parent[field.value] || parent[field.value] == id);
      parent[field.value] = id;
    }
  }
  for (const auto& module : plan.modules) {
    if (module.pair.guard) parent[module.pair.guard->value] = module.pair.read;
  }
  for (const auto& read : plan.guarded_reads) {
    parent[read.guard.value] = read.read;
  }
  // Initialization discharges this check's apparent throw. Keep its original
  // origin and cell evidence, with evaluation order owned by the lexical read.
  if (plan.cells) for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (plan.operations[i].kind != EvaluationKind::kCellGuard) continue;
    const OpId guard{static_cast<std::uint32_t>(i)};
    if (const auto value = InitializedCellGuardInput(graph, *plan.cells, guard))
      parent[i] = std::get<OpResult>(graph.values[value->value].origin).op;
  }
  for (const auto& object : candidates.objects) {
    parent[object.allocation.value].reset();
    parent[object.callee.value].reset();
    // The consuming invocation closes this field forest even when its result
    // is an operand of a later expression. Retain that semantic boundary in
    // the projected order; outer ownership must not hide its execution point.
    parent[object.call.value].reset();
  }
  for (std::size_t i = 0; i < candidates.roots.size(); ++i) {
    if (candidates.roots[i] && candidates.roots[i]->value != i) parent[i].reset();
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (state[i]) continue;
    std::size_t at = i, count = 0;
    while (!state[at]) {
      state[at] = 1;
      stack[count++] = {static_cast<std::uint32_t>(at)};
      if (!parent[at]) {
        roots[at] = {static_cast<std::uint32_t>(at)};
        break;
      }
      Require(parent[at]->value < graph.ops.size());
      at = parent[at]->value;
    }
    Require(!parent[at] || state[at] == 2);
    const auto root = roots[at];
    while (count) {
      const auto id = stack[--count];
      roots[id.value] = root;
      // A selected or suspended expression can already contain a checked
      // composition. Its exact inline edge remains owned by that proof when
      // the enclosing field takes ownership of the larger expression.
      const auto& placement = plan.operations[id.value];
      if (compositions[id.value] == FieldComposition::kNone && parent[id.value] &&
          compositions[parent[id.value]->value] != FieldComposition::kNone &&
          placement.kind == EvaluationKind::kInline && placement.consumer &&
          graph.uses[placement.consumer->value].owner == decltype(OperandUse::owner){*parent[id.value]})
        compositions[id.value] = FieldComposition::kInline;
      state[id.value] = 2;
    }
  }
  return roots;
}
LiteralFields Derive(const ValueProgram& graph, const EvaluationPlan& plan,
                     bool* candidate_found = nullptr) {
  LiteralFields result;
  auto candidates = IndexLiteralFieldCandidates(graph, plan);
  if (candidates.objects.empty()) return result;
  if (candidate_found) *candidate_found = true;
  std::vector<PhaseSelectionOperand> bindings;
  const auto regions = [&] {
    std::vector<OpId> literal_roots;
    auto discovered = FindPhasedPhiSelections(graph, plan, nullptr, nullptr, &literal_roots);
    bindings = FindPhaseSelectionBindings(graph, plan, discovered, literal_roots);
    std::vector<OpId>{}.swap(literal_roots);
    return discovered;
  }();
  std::vector<FieldComposition> compositions;
  compositions.resize(graph.ops.size());
  for (const auto roots : {std::span(plan.phase_compositions), std::span(plan.checked_compositions)})
    for (const auto id : roots) {
      Require(id.value < compositions.size());
      compositions[id.value] = FieldComposition::kRoot;
    }
  if (plan.result_saved) {
    for (const auto id : plan.result_saved->composition.roots) {
      Require(id.value < compositions.size());
      compositions[id.value] = FieldComposition::kRoot;
    }
    for (const auto& operand : plan.result_saved->composition.operands) {
      Require(operand.producer.value < compositions.size());
      compositions[operand.producer.value] = FieldComposition::kInline;
    }
  }
  for (const auto& candidate : candidates.objects) {
    compositions[candidate.call.value] = FieldComposition::kNone;
  }
  const auto roots = Roots(graph, plan, candidates, regions, bindings, compositions);
  std::vector<std::uint8_t> native_selections;
  native_selections.resize(graph.ops.size());
  for (const auto& binding : bindings) {
    // A statement branch already owns its predicate. It cannot also
    // execute as a comma prefix of an object or array element.
    if (plan.phase_selection_placement != PhaseSelectionPlacement::kStatements &&
        std::holds_alternative<PhaseSelectionBinding>(binding.owner))
      native_selections[binding.branch.value] = 1;
  }
  std::vector<ExecutionAnchor> anchors;
  std::vector<std::optional<OpId>> definitions, root_fields;
  std::vector<std::uint8_t> invalid;
  anchors.resize(graph.ops.size());
  definitions.resize(graph.ops.size());
  root_fields.resize(graph.ops.size());
  invalid.resize(graph.ops.size());
  result.fields.resize(graph.ops.size());
  result.prefix_fields.resize(graph.ops.size());
  result.members.resize(graph.ops.size());
  for (const auto& object : plan.literals->objects) {
    if (!candidates.executions[object.allocation.value] &&
        (candidates.retained_ends.empty() || !candidates.retained_ends[object.allocation.value])) continue;
    anchors[object.allocation.value] = ExecutionAnchor::kRequired;
    for (std::size_t i = 0; i < object.count; ++i) {
      const auto id = plan.literals->definitions[object.first + i];
      definitions[id.value] = object.allocation;
      anchors[id.value] = ExecutionAnchor::kRequired;
    }
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto& p = plan.operations[i];
    if (roots[i].value == i && p.kind == EvaluationKind::kRoot &&
        graph.ops[i].life == ValueLife::kLive &&
        (p.temporary || native_selections[i]))
      anchors[i] = ExecutionAnchor::kRequired;
  }
  auto built = BuildEffectOrder(graph, roots, anchors);
  if (const auto* e = std::get_if<ValueAvailabilityError>(&built)) {
    if (*e == ValueAvailabilityError::kResourceLimit)
      throw EvaluationError::kResourceLimit;
    if (*e == ValueAvailabilityError::kWorkLimit)
      throw EvaluationError::kWorkLimit;
    throw EvaluationError::kOwnership;
  }
  const auto& order = std::get<EffectOrder>(built);
  // A retained binding can serve multiple readers. Use the original
  // operation/edge occurrences and the existing Commit-aware effect order.
  if (!candidates.retained_ends.empty()) {
    for (std::uint32_t i = 0; i < graph.uses.size(); ++i) {
      const UseId use{i};
      const auto allocation = ObservedConstruction(graph, plan, use, definitions);
      if (!allocation) continue;
      auto& last = candidates.retained_ends[allocation->value];
      if (last && !ConstructionReadFollows(graph, order, *last, graph.uses[i])) last.reset();
    }
  }
  PhaseCorridors phases(graph, plan);
  result.prefixes.reserve(graph.ops.size());
  result.objects.reserve(candidates.objects.size());
  std::vector<std::optional<OpId>> taken;
  std::vector<std::optional<std::size_t>> object_indices;
  taken.resize(graph.ops.size());
  object_indices.resize(graph.ops.size());
  for (std::size_t i = 0; i < plan.literals->objects.size(); ++i) {
    object_indices[plan.literals->objects[i].allocation.value] = i;
  }
  struct FieldCursor {
    const ObjectInit* object = nullptr;
    std::size_t field = 0;
    bool child_finished = false;
  };
  std::vector<FieldCursor> stack;
  stack.resize(plan.literals->objects.size());
  // Each ordered root is consumed at most once across candidates. Overlapping
  // unresolved constructions acquire no permission; no per-object CFG walk.
  for (const auto& candidate : candidates.objects) {
    const auto& allocation = graph.ops[candidate.allocation.value];
    const auto& call = graph.ops[candidate.call.value];
    // This certificate owns the construction interval only. Earlier call
    // arguments may execute after the callee and before allocation. The
    // composition verifier independently consumes every argument interval in
    // source order before it can restore the saved member Reference.
    if (!order.Before(graph, candidate.last, call.block, call.order))
      continue;
    Require(object_indices[candidate.allocation.value].has_value());
    const auto start = result.prefixes.size();
    auto previous = candidate.allocation;
    std::optional<OpId> nested_prefix;
    const auto reach = [&](OpId anchor, OpId definition, bool allow_prefix) {
      auto next = order->after[previous.value];
      const auto& field = graph.ops[definition.value];
      std::optional<ValueId> key;
      if (allow_prefix && next && *next != anchor && std::holds_alternative<ValueComputedOwnWrite>(field.operation)) {
        const auto operand = ResolveEvaluationOperand(plan, graph.uses[field.first_use.value + 1].operand);
        if (const auto* value = std::get_if<ValueId>(&operand)) key = *value;
      }
      while (next && *next != anchor && allow_prefix) {
        const auto id = *next;
        const auto& op = graph.ops[id.value];
        // Field prefixes are rendered in the value expression. The key
        // operand is evaluated first, even when the VM coerces it at Commit.
        // A prefix that produces the key needs an independent key placement.
        if (taken[id.value] || candidates.executions[id.value] ||
            roots[id.value] != id ||
            (key && !ValueAvailableAt(graph, order->Dominators(), *key, op.block, op.order)) ||
            order->before[id.value] != EffectPredecessor{previous} ||
            !order.Before(graph, id, graph.ops[definition.value].block,
                          graph.ops[definition.value].order))
          return false;
        const auto last = candidates.retained_ends.empty() ? std::nullopt : candidates.retained_ends[id.value];
        if (last) {
          const auto& commit = graph.ops[definition.value];
          // Save only the completed construction. The same effect walk
          // verifies each private write, and every read follows the save.
          if (!order.Before(graph, *last, commit.block, commit.order)) return false;
          taken[id.value] = candidate.allocation;
          nested_prefix = id;
          previous = id;
          return true;
        }
        const auto shape = DescribeEvaluation(op.operation);
        if (definitions[id.value] || plan.operations[id.value].kind != EvaluationKind::kRoot ||
            (!native_selections[id.value] &&
             (!shape || !shape->expression || !op.result ||
              !plan.operations[id.value].temporary))) {
          return false;
        }
        taken[id.value] = candidate.allocation;
        result.prefixes.push_back(id);
        root_fields[id.value] = definition;
        previous = id;
        next = order->after[id.value];
      }
      if (next != anchor || order->before[anchor.value] != EffectPredecessor{previous}) return false;
      previous = anchor;
      return true;
    };
    stack[0] = {&plan.literals->objects[*object_indices[candidate.allocation.value]]};
    std::size_t depth = 1;
    bool complete = true;
    while (depth && complete) {
      auto& cursor = stack[depth - 1];
      if (cursor.field == cursor.object->count) { --depth; continue; }
      const auto definition = plan.literals->definitions[cursor.object->first + cursor.field];
      std::optional<OpId> direct_child;
      if (const auto input = candidates.child_inputs[definition.value]; input && !cursor.child_finished) {
        direct_child = EvaluationProducer(graph, plan, *input);
        Require(direct_child.has_value());
      }
      // A direct RHS has no other operand between the child's last write
      // and the parent's Commit.
      complete = reach(direct_child.value_or(definition), definition, !cursor.child_finished);
      if (!complete) break;
      const auto child = nested_prefix ? nested_prefix : direct_child;
      if (child) {
        Require(depth < stack.size() && object_indices[child->value]);
        // A child reached through a retained prefix can itself have direct
        // children that were outside the original candidate census.
        candidates.roots[child->value] = candidate.allocation;
        candidates.executions[child->value] = candidate.call;
        root_fields[child->value] = definition;
        result.prefixes.push_back(*child);
        if (!nested_prefix) cursor.child_finished = true;
        stack[depth++] = {&plan.literals->objects[*object_indices[child->value]]};
        nested_prefix.reset();
        continue;
      }
      root_fields[definition.value] = definition;
      ++cursor.field;
      cursor.child_finished = false;
    }
    // This interval ends at the last definition. Sibling arguments after it
    // are checked by the consumer's operand schedule.
    if (complete && previous == candidate.last &&
        !phases.NeedsLocalStage(candidate.allocation) &&
        (allocation.exceptional != ExceptionalCompletion::kMayThrow ||
         phases.SameCatch(candidate.allocation, candidate.call))) {
      result.objects.push_back(candidate);
    } else {
      invalid[candidate.allocation.value] = 1;
      result.prefixes.resize(start);
    }
    (void)allocation;
  }
  std::vector<std::optional<OpId>> field_allocations;
  field_allocations.resize(graph.ops.size());
  for (const auto& object : result.objects) {
    field_allocations[object.allocation.value] = object.allocation;
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto field = root_fields[roots[i].value];
    if (!field) continue;
    const auto allocation = definitions[field->value];
    Require(allocation.has_value());
    const auto root = candidates.roots[allocation->value];
    if (!root || !field_allocations[root->value]) continue;
    result.members[i] = root;
    const OpId id{static_cast<std::uint32_t>(i)};
    // Uniform staging may represent a shared snapshot for the whole call.
    // Each original throwing member must still agree with that snapshot.
    if (PhaseCorridors::Event(graph.ops[i], plan.operations[i]) &&
        (phases.NeedsLocalStage(id) ||
         (graph.ops[i].exceptional == ExceptionalCompletion::kMayThrow &&
          !phases.SameCatch(id, *candidates.executions[allocation->value]))))
      invalid[root->value] = 1;
  }
  // Membership cannot hide an ordinary operand-tree mutation. Recheck each
  // inline subtree's original effect interval before its forest is atomic.
  // Registered nested compositions keep their independent verifier; they may
  // not use the enclosing literal as their own proof (candidate calls
  // excluded).
  const auto ordinary_roots = IndexPhaseInlineRoots(graph, plan);
  const auto composed = [&](std::size_t i) {
    return compositions[i] != FieldComposition::kNone ||
        compositions[ordinary_roots[i].value] == FieldComposition::kRoot;
  };
  std::vector<std::uint8_t> consumed;
  std::vector<PhaseEffectInterval> intervals;
  consumed.resize(graph.ops.size());
  intervals.resize(graph.ops.size());
  const auto member_owners = EvaluationMemberOwners(plan);
  ReceiverArgumentUses receiver_uses(graph, plan);
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const OpId id{static_cast<std::uint32_t>(i)};
    intervals[i] = phases.Interval(id);
    if (!result.members[i] || composed(i)) continue;
    const auto allocation = *result.members[i];
    const auto& op = graph.ops[i];
    const auto kind = plan.operations[i].kind;
    if (op.life != ValueLife::kLive || kind == EvaluationKind::kModuleGuard ||
        kind == EvaluationKind::kCellGuard ||
        kind == EvaluationKind::kGuardedCellRead ||
        kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure)
      continue;
    // The member verifier already owns home, creation and install inputs.
    // Its original throw is still checked against the field's catch above.
    if (kind == EvaluationKind::kMemberProjection && ObjectInstallationOwner(graph, member_owners, i))
      continue;
    // The paired conversion's interval already includes this update. The
    // earlier membership pass compares its own original throw site.
    if (InlinePostfixOwner(graph, plan, id)) continue;
    const auto shape = DescribeEvaluation(op.operation);
    if (!shape || shape->Count() != op.use_count) {
      invalid[allocation.value] = 1;
      continue;
    }
    PhaseEffectInterval children;
    for (std::uint32_t n = 0; n < op.use_count; ++n) {
      const UseId use{op.first_use.value + n};
      const auto& occurrence = graph.uses[use.value];
      const auto prefixes = plan.argument_prefixes.For(use);
      if (!prefixes.empty()) {
        auto prior = phases.ArgumentPrefixStart(id, use);
        for (std::size_t position = 0; position < prefixes.size(); ++position) {
          const auto prefix = prefixes[position];
          if (!prior || !phases.MatchesArgumentPrefix(*prior, id, use, prefixes, position, receiver_uses) ||
              consumed[prefix.value] || result.members[prefix.value] != allocation ||
              (EvaluationMayThrow(graph, plan, prefix) && !phases.SameCatch(prefix, id)) ||
              !intervals[prefix.value].count || !children.Append(intervals[prefix.value])) {
            invalid[allocation.value] = 1;
            break;
          }
          consumed[prefix.value] = 1;
          prior = prefix;
        }
      }
      // The initializer's base wires identify its own allocation. Only the
      // enclosing field observes the completed nested literal as an operand.
      if (IsMemberReceiver(graph, plan, occurrence) ||
          ((definitions[i] || kind == EvaluationKind::kInitializer) &&
           occurrence.role == OperandRole::kBase))
        continue;
      const auto child = EvaluationProducer(graph, plan, use);
      if (!child) continue;
      const auto& placement = plan.operations[child->value];
      if (placement.kind != EvaluationKind::kInline ||
          CrossLogicalInline(graph, plan, *child))
        continue;
      if (placement.consumer != use || consumed[child->value] ||
          shape->NeedsSnapshot(plan, id, occurrence.role) ||
          occurrence.role == OperandRole::kReceiver ||
          PredicateSnapshot(graph, op, occurrence.operand) ||
          !phases.CanFuse(*child, id, use)) {
        invalid[allocation.value] = 1;
        continue;
      }
      consumed[child->value] = 1;
      const auto interval = intervals[child->value];
      if ((std::holds_alternative<ValueBranch>(op.operation) && interval.count) ||
          !children.Append(interval))
        invalid[allocation.value] = 1;
    }
    if (children.count) {
      if (children.end != phases.EffectsBefore(id))
        invalid[allocation.value] = 1;
      intervals[i].count += children.count;
    }
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (!result.members[i] || consumed[i]) continue;
    const OpId id{static_cast<std::uint32_t>(i)};
    const bool unchecked_inline = !composed(i) &&
        plan.operations[i].kind == EvaluationKind::kInline && !CrossLogicalInline(graph, plan, id);
    if (plan.argument_prefixes.Owns(id) || unchecked_inline) invalid[result.members[i]->value] = 1;
  }
  // A retained root is explicitly assigned inside its field, not replayed at
  // any observer. Original SSA dominance and common binding/catch checks still
  // govern every ordinary use and every later field/handler observation.
  std::size_t out = 0;
  for (const auto& object : result.objects) {
    if (!invalid[object.allocation.value]) result.objects[out++] = object;
  }
  result.objects.resize(out);
  for (std::size_t i = 0; i < result.members.size(); ++i) {
    if (result.members[i] && invalid[result.members[i]->value])
      result.members[i].reset();
  }
  // The execution walk interleaves a retained child with its enclosing
  // field. Regroup prefixes by field, preserving the order within each field.
  // The visit marks have expired, so their storage can hold the replay order.
  std::size_t prefix_out = 0;
  for (const auto id : result.prefixes) {
    const auto field = root_fields[id.value];
    if (!field || !result.members[id.value]) continue;
    ++result.fields[field->value].count;
    Require(prefix_out < taken.size());
    taken[prefix_out++] = id;
    result.prefix_fields[id.value] = field;
  }
  std::size_t first = 0;
  for (auto& range : result.fields) {
    if (!range.count) continue;
    range.first = first;
    first += range.count;
    range.count = 0;
  }
  for (std::size_t p = 0; p < prefix_out; ++p) {
    const auto id = *taken[p];
    auto& range = result.fields[result.prefix_fields[id.value]->value];
    result.prefixes[range.first + range.count++] = id;
  }
  result.prefixes.resize(prefix_out);
  for (const auto& object : result.objects) {
    result.members[object.allocation.value] = object.allocation;
  }
  if (result.objects.empty()) return {};
  result.nested.reserve(plan.literals->objects.size());
  for (const auto& object : plan.literals->objects) {
    const auto id = object.allocation;
    if (candidates.roots[id.value] && candidates.roots[id.value] != id && result.members[id.value])
      result.nested.push_back(id);
  }
  return result;
}
}  // namespace
LiteralFieldCandidates IndexLiteralFieldCandidates(const ValueProgram& graph,
                                                   const EvaluationPlan& plan) {
  LiteralFieldCandidates result;
  if (!plan.literals || plan.flow != EvaluationFlow::kPhased) return result;
  if (plan.literal_fields.objects.empty()) {
    bool unmet = false;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto property =
          MemberProperty(graph, plan, OpId{static_cast<std::uint32_t>(i)});
      if (property) {
        const auto& saved = plan.operations[property->value];
        unmet |= saved.kind == EvaluationKind::kRoot &&
                 saved.temporary == TemporaryReason::kCrossRegionValue;
      }
    }
    if (!unmet) return result;
  }

  std::vector<std::optional<std::size_t>> allocations;
  std::vector<std::optional<UseId>> external;
  std::vector<std::uint8_t> invalid;
  std::vector<std::optional<OpId>> represented, fields;
  allocations.resize(graph.ops.size());
  external.resize(graph.ops.size());
  invalid.resize(graph.ops.size());
  represented.resize(graph.ops.size());
  fields.resize(graph.ops.size());
  for (const auto& existing : plan.literal_fields.objects) {
    Require(existing.allocation.value < represented.size() &&
            !represented[existing.allocation.value]);
    represented[existing.allocation.value] = existing.call;
  }
  for (std::size_t i = 0; i < plan.literals->objects.size(); ++i) {
    const auto& o = plan.literals->objects[i];
    if (o.form == LiteralForm::kStatements && o.count) {
      allocations[o.allocation.value] = i;
      for (std::size_t j = 0; j < o.count; ++j) {
        fields[plan.literals->definitions[o.first + j].value] = o.allocation;
      }
    }
  }
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    const UseId input{static_cast<std::uint32_t>(i)};
    const auto allocation = ObservedConstruction(graph, plan, input, fields);
    if (!allocation || !allocations[allocation->value]) continue;
    if (external[allocation->value]) invalid[allocation->value] = 1;
    external[allocation->value] = input;
  }
  result.executions.resize(graph.ops.size());
  result.roots.resize(graph.ops.size());
  result.child_inputs.resize(graph.ops.size());
  result.objects.reserve(plan.literals->objects.size());
  const auto* dominators = PhasedAvailabilityScope::Dominators(graph);
  DominatorTree local_dominators;
  const auto starts_inside = [&](OpId child, OpId parent) {
    const auto& allocation = graph.ops[parent.value];
    if (child == parent || !allocation.result) return false;
    if (!dominators) {
      auto checked = VerifyPhasedValueFlow(graph);
      auto* proof = std::get_if<PhasedValueFlowProof>(&checked);
      if (!proof) {
        const auto error = std::get<ValueAvailabilityError>(checked);
        if (error == ValueAvailabilityError::kWorkLimit) throw EvaluationError::kWorkLimit;
        if (error == ValueAvailabilityError::kResourceLimit) throw EvaluationError::kResourceLimit;
        throw EvaluationError::kInvalidGraph;
      }
      local_dominators = std::move(proof->dominators);
      dominators = &local_dominators;
    }
    const auto& site = graph.ops[child.value];
    return ValueAvailableAt(graph, *dominators, *allocation.result, site.block, site.order);
  };
  enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
  struct ArgumentOwner { Visit state = Visit::kUnseen; std::optional<OpId> link; };
  std::vector<ArgumentOwner> argument_owners;
  const auto enclosing_reference = [&](OpId consumer) -> std::optional<OpId> {
    if (MemberProperty(graph, plan, consumer)) return consumer;
    auto next = PublishedEagerOwner(graph, plan, consumer, true);
    if (!next) return {};
    if (argument_owners.empty()) argument_owners.resize(graph.ops.size());
    std::optional<OpId> path, reference;
    // Follow only already owned argument occurrences. Reverse this temporary
    // path in its own memo so shared wrappers are visited at most once.
    while (next) {
      auto& item = argument_owners[next->value];
      if (item.state == Visit::kDone) { reference = item.link; break; }
      Require(item.state == Visit::kUnseen);
      if (MemberProperty(graph, plan, *next)) {
        reference = next;
        item = {Visit::kDone, reference};
        break;
      }
      item = {Visit::kActive, path};
      path = next;
      next = PublishedEagerOwner(graph, plan, *next, true);
    }
    while (path) {
      auto& item = argument_owners[path->value];
      path = item.link;
      item = {Visit::kDone, reference};
    }
    return reference;
  };
  for (const auto& object : plan.literals->objects) {
    const auto a = object.allocation;
    auto& observation = external[a.value];
    if (!allocations[a.value] || !observation) {
      observation.reset();
      continue;
    }
    const auto use = *observation;
    const auto& occurrence = graph.uses[use.value];
    const auto* consumer = std::get_if<OpId>(&occurrence.owner);
    const auto last = plan.literals->definitions[object.first + object.count - 1];
    const auto& placement = plan.operations[a.value];
    const bool retained = placement.kind == EvaluationKind::kRoot && placement.temporary;
    if (!retained) observation.reset();
    if (invalid[a.value] || !consumer) continue;
    const bool placed_child = PhasedLiteralOperand(graph, plan, a) && placement.consumer == use &&
        plan.logical_objects[a.value] == plan.literals->definitions[object.first + object.count - 1];
    // A nested construction starts after its parent's allocation succeeds.
    // The same stored RHS can read a separately built object. Keep that read
    // and let the effect replay check all events inside the parent interval.
    // A child already certified at this exact field contributes its original
    // allocation and definitions to the enclosing replay as well.
    if (occurrence.role == OperandRole::kStoredValue && fields[consumer->value] &&
        (retained || placed_child) &&
        starts_inside(a, *fields[consumer->value])) {
      Require(!result.child_inputs[consumer->value]);
      result.child_inputs[consumer->value] = use;
    }
    if (occurrence.role != OperandRole::kArgument) continue;
    const auto call = enclosing_reference(*consumer);
    if (!call) continue;
    const auto callee = MemberProperty(graph, plan, *call);
    if (!callee) continue;
    const auto saved = plan.operations[callee->value];
    // The recorded forest may belong to a call nested in a composed parent.
    // Rederive its full order below; top-level composition membership is not
    // an additional identity or execution-count obligation.
    const bool proposed =
        saved.kind == EvaluationKind::kInline &&
        saved.consumer == graph.ops[call->value].first_use &&
        (represented[a.value] == *call ||
         (!represented[a.value] && PublishedEagerOwner(graph, plan, *call, false)));
    if (!proposed && (saved.kind != EvaluationKind::kRoot ||
                      saved.temporary != TemporaryReason::kCrossRegionValue))
      continue;
    result.objects.push_back({a, last, *call, *callee, use});
  }
  std::vector<OpId> stack;
  stack.resize(plan.literals->objects.size());
  for (const auto& candidate : result.objects) {
    std::size_t count = 1;
    stack[0] = candidate.allocation;
    while (count) {
      const auto node = stack[--count];
      Require(!result.roots[node.value]);
      result.roots[node.value] = candidate.allocation;
      result.executions[node.value] = candidate.call;
      const auto& object = plan.literals->objects[*allocations[node.value]];
      for (std::size_t i = 0; i < object.count; ++i) {
        const auto definition = plan.literals->definitions[object.first + i];
        result.executions[definition.value] = candidate.call;
        if (const auto input = result.child_inputs[definition.value]) {
          const auto child = EvaluationProducer(graph, plan, *input);
          Require(child.has_value());
          Require(count < stack.size());
          stack[count++] = *child;
        }
      }
    }
  }
  if (result.objects.empty()) return result;
  bool has_retained = false;
  std::fill(fields.begin(), fields.end(), std::nullopt);
  for (const auto& object : plan.literals->objects) {
    const auto a = object.allocation.value;
    // Direct constructions already have an exact operand proof. A retained
    // child instead needs a single save at the end of the construction.
    if (!external[a] || result.executions[a]) continue;
    fields[a] = plan.literals->definitions[object.first + object.count - 1];
    has_retained = true;
  }
  if (has_retained) result.retained_ends = std::move(fields);
  return result;
}
bool BuildLiteralFieldForests(const ValueProgram& graph, EvaluationPlan& plan) {
  if (!plan.literal_fields.objects.empty()) return false;
  bool candidate_found = false;
  auto fields = Derive(graph, plan, &candidate_found);
  plan.literal_fields = std::move(fields);
  return candidate_found && plan.literal_fields.objects.empty();
}
void VerifyLiteralFieldForests(const ValueProgram& graph,
                               const EvaluationPlan& plan) {
  Require(plan.literal_fields.commits.empty());
  if (plan.literal_fields.objects.empty()) {
    Require(plan.literal_fields.fields.empty() &&
            plan.literal_fields.prefixes.empty() &&
            plan.literal_fields.nested.empty() &&
            plan.literal_fields.prefix_fields.empty() &&
            plan.literal_fields.members.empty());
    return;
  }
  const auto expected = Derive(graph, plan);
  if (expected != plan.literal_fields) {
    const auto mismatch = std::ranges::mismatch(plan.literal_fields.objects, expected.objects);
    const auto& stale = mismatch.in1 == plan.literal_fields.objects.end()
        ? plan.literal_fields.objects.front() : *mismatch.in1;
    throw EvaluationFailure{EvaluationError::kOwnership,
        EvaluationAt(graph, plan, stale.allocation, EvaluationObligation::kProjection)};
  }
}

SavedLiteralFieldPrefixes::~SavedLiteralFieldPrefixes() {
  if (!prior_ || accepted_) return;
  fields_.fields = std::move(prior_->fields);
  fields_.prefixes = std::move(prior_->prefixes);
  fields_.prefix_fields = std::move(prior_->owners);
}

void SavedLiteralFieldPrefixes::Absorb(const EvaluationPlan& plan) {
  if (fields_.prefixes.empty() || !plan.result_saved) return;
  const auto& saved = *plan.result_saved;
  if (std::ranges::none_of(saved.composition.operands, [&](const auto& operand) {
        return fields_.prefix_fields[operand.producer.value].has_value();
      })) return;
  Rows projection;
  projection.fields.resize(fields_.fields.size());
  projection.owners.resize(fields_.prefix_fields.size());
  projection.prefixes.reserve(fields_.prefixes.size());
  for (const auto prefix : fields_.prefixes) {
    if (plan.operations[prefix.value] != saved.original[prefix.value]) continue;
    const auto field = *fields_.prefix_fields[prefix.value];
    auto& range = projection.fields[field.value];
    if (!range.count) range.first = projection.prefixes.size();
    ++range.count;
    projection.owners[prefix.value] = field;
    projection.prefixes.push_back(prefix);
  }
  prior_.emplace(Rows{std::exchange(fields_.fields, std::move(projection.fields)),
      std::exchange(fields_.prefixes, std::move(projection.prefixes)),
      std::exchange(fields_.prefix_fields, std::move(projection.owners))});
}

bool NormalExpressionRoot(const ValueOp& op, const OpEvaluation& placement) {
  if (op.life != ValueLife::kLive || !op.result || placement.kind != EvaluationKind::kRoot ||
      placement.consumer) return false;
  const auto shape = DescribeEvaluation(op.operation);
  return shape && shape->expression &&
      shape->control == ControlEvaluation::kNone && shape->source != SourceEvaluation::kUnsupported;
}
bool NormalDiscardedExpression(const ValueOp& op, const OpEvaluation& placement) {
  return !placement.temporary && NormalExpressionRoot(op, placement);
}
bool DiscardedArgumentEffect(const ValueOp& op, const OpEvaluation& placement) {
  if (NormalDiscardedExpression(op, placement)) return true;
  // Regular property writes print as expressions even when their ISA form
  // has no result. Lexical initialization and super writes have other rules.
  if (op.life != ValueLife::kLive || op.result || placement != OpEvaluation{EvaluationKind::kRoot}) return false;
  if (const auto* write = std::get_if<ValueNamedWrite>(&op.operation))
    return write->lookup == PropertyLookup::kObject;
  if (const auto* write = std::get_if<ValuePropertyWrite>(&op.operation))
    return write->lookup == PropertyLookup::kObject;
  return false;
}
bool ArgumentWriteEffect(const ValueProgram& graph, const EvaluationPlan& plan, OpId id) {
  const auto& op = graph.ops[id.value];
  const auto& placement = plan.operations[id.value];
  if (op.result || op.life != ValueLife::kLive || placement != OpEvaluation{EvaluationKind::kRoot} ||
      (id.value < plan.assignment_consumers.size() && plan.assignment_consumers[id.value])) return false;
  if (std::holds_alternative<ValueLexicalStore>(op.operation)) return IsLexicalAssignment(plan, id);
  return DiscardedArgumentEffect(op, placement);
}
bool LinearArgumentEffect(const ValueOp& op, const OpEvaluation& placement) {
  return op.result ? NormalExpressionRoot(op, placement) : DiscardedArgumentEffect(op, placement);
}
std::optional<OpId> ReceiverArgumentLoad(const ValueProgram& graph,
    const EvaluationPlan& plan, OpId check) {
  if (check.value >= graph.ops.size() ||
      plan.operations[check.value] != OpEvaluation{EvaluationKind::kRoot}) return {};
  const auto value = InitializedReceiverCheckInput(graph, check);
  if (!value) return {};
  const auto load = CapturedReceiverLoad(graph, *value);
  if (!load || *load >= check ||
      !NormalExpressionRoot(graph.ops[load->value], plan.operations[load->value]) ||
      !plan.operations[load->value].temporary) return {};
  return load;
}
template<class Observe>
bool VisitSnapshotReads(const ValueProgram& graph, const EvaluationPlan& plan,
    ValueId root, Observe observe) {
  auto value = root;
  auto next = graph.values[value.value].first_use;
  // An alias copy has exactly one defining operand; its use link is also the
  // return address. Distinct private roots' alias subtrees cannot overlap.
  while (next || value != root) {
    if (!next) {
      const auto copy = std::get<OpResult>(graph.values[value.value].origin).op;
      const auto& input = graph.uses[graph.ops[copy.value].first_use.value];
      value = std::get<ValueId>(input.operand);
      next = input.next;
      continue;
    }
    const auto use_id = *next;
    const auto& use = graph.uses[use_id.value];
    next = use.next;
    if (use.life != ValueLife::kLive) continue;
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (!owner) return false;
    const auto& op = graph.ops[owner->value];
    if (plan.operations[owner->value].kind == EvaluationKind::kAlias &&
        std::holds_alternative<ValueCopy>(op.operation) && op.result) {
      value = *op.result;
      next = graph.values[value.value].first_use;
      continue;
    }
    if (!observe(use_id, *owner)) return false;
  }
  return true;
}
std::optional<UseId> ReceiverArgumentUses::Next(UseId input) const {
  if (!endpoints_.empty() && endpoints_[input.value]) return endpoints_[input.value];
  const auto& use = graph_.uses[input.value];
  const auto* owner = std::get_if<OpId>(&use.owner);
  if (!owner || EagerCallArgument(graph_.ops[owner->value], use)) return {};
  const auto& placement = plan_.operations[owner->value];
  if (placement.kind != EvaluationKind::kInline || !placement.consumer ||
      placement.consumer->value >= graph_.uses.size() ||
      EvaluationProducer(graph_, plan_, *placement.consumer) != *owner) return {};
  return placement.consumer;
}
std::optional<UseId> ReceiverArgumentUses::Argument(UseId input) {
  auto last = input;
  for (std::size_t seen = 0; const auto next = Next(last); ++seen) {
    if (seen >= graph_.uses.size()) return {};
    last = *next;
  }
  if (last != input) {
    if (endpoints_.empty()) endpoints_.resize(graph_.uses.size());
    while (input != last) {
      const auto next = *Next(input);
      endpoints_[input.value] = last;
      input = next;
    }
  }
  const auto& use = graph_.uses[last.value];
  const auto* owner = std::get_if<OpId>(&use.owner);
  return owner && EagerCallArgument(graph_.ops[owner->value], use) ? std::optional{last} : std::nullopt;
}
std::optional<UseId> ReceiverArgumentUses::First(OpId load, OpId check) {
  std::optional<OpId> call;
  std::optional<UseId> first;
  // Every native observation must occur after the snapshot assignment,
  // including a read nested below a property or another eager operand.
  if (!VisitSnapshotReads(graph_, plan_, *graph_.ops[load.value].result, [&](UseId use, OpId owner) {
    if (owner == check) return true;
    const auto argument = Argument(use);
    if (!argument) return false;
    const auto consumer = std::get<OpId>(graph_.uses[argument->value].owner);
    if (call && *call != consumer) return false;
    call = consumer;
    first = first ? std::min(*first, *argument) : *argument;
    return true;
  })) return {};
  return first;
}
std::optional<OpId> ArgumentLiteralSave(const ValueProgram& graph, const EvaluationPlan& plan,
    UseId argument) {
  if (!plan.literals) return {};
  const auto producer = EvaluationProducer(graph, plan, argument);
  if (!producer) return {};
  const auto& placement = plan.operations[producer->value];
  if (!placement.temporary || !NormalExpressionRoot(graph.ops[producer->value], placement)) return {};
  const auto& objects = plan.literals->objects;
  const auto literal = std::lower_bound(objects.begin(), objects.end(), *producer,
      [&](const auto& object, OpId id) { return object.allocation < id; });
  return literal != objects.end() && literal->allocation == *producer &&
      literal->form == LiteralForm::kExpression && !NestedLiteralUse(plan, *producer)
      ? producer : std::nullopt;
}
std::optional<OpId> ArgumentAssignmentSave(const ValueProgram& graph, const EvaluationPlan& plan,
    UseId argument) {
  if (argument.value >= plan.assignment_values.size() || !plan.assignment_values[argument.value]) return {};
  const auto assignment = *plan.assignment_values[argument.value];
  if (assignment.value >= graph.ops.size()) return {};
  const auto& placement = plan.operations[assignment.value];
  if (placement.kind != EvaluationKind::kInline || placement.consumer != argument) return {};
  const auto& operation = graph.ops[assignment.value];
  const auto shape = DescribeEvaluation(operation.operation);
  if (!shape || !shape->assignment_result) return {};
  const auto role = std::ranges::find(shape->roles, *shape->assignment_result);
  if (role == shape->roles.end()) return {};
  const UseId input{operation.first_use.value + static_cast<std::uint32_t>(role - shape->roles.begin())};
  const auto producer = EvaluationProducer(graph, plan, input);
  if (!producer) return {};
  const auto& saved = plan.operations[producer->value];
  return saved.temporary && NormalExpressionRoot(graph.ops[producer->value], saved) ? producer : std::nullopt;
}
bool ArgumentSnapshotReadsFollow(const ValueProgram& graph, const EvaluationPlan& plan,
    OpId save, UseId argument) {
  const auto call = std::get<OpId>(graph.uses[argument.value].owner);
  const auto at_argument = [&](UseId use) {
    const auto& occurrence = graph.uses[use.value];
    return occurrence.owner == decltype(OperandUse::owner){call} &&
        EagerCallArgument(graph.ops[call.value], occurrence) && use >= argument;
  };
  if (FirstEagerCallArgument(graph.ops[call.value], argument)) return true;
  return VisitSnapshotReads(graph, plan, *graph.ops[save.value].result, [&](UseId use, OpId owner) {
    const auto& occurrence = graph.uses[use.value];
    if (IsPrivateMemberReceiverUse(EvaluationMemberOwners(plan), owner, save, occurrence.role) ||
        (occurrence.role == OperandRole::kBase &&
         plan.operations[owner.value].kind == EvaluationKind::kInitializer &&
         IsLiteralDefinition(graph.ops[owner.value].operation))) return true;
    if (owner == call) return at_argument(use);
    if (plan.argument_prefixes.Owns(owner)) return at_argument(*plan.argument_prefixes.owners[owner.value]);
    const auto& placed = plan.operations[owner.value];
    return placed.kind == EvaluationKind::kInline && placed.consumer && at_argument(*placed.consumer);
  });
}
bool ReceiverArgumentUses::MatchesPrefix(std::span<const OpId> prefixes, std::size_t index, UseId argument) {
  const auto id = prefixes[index];
  if (index) {
    if (const auto load = ReceiverArgumentLoad(graph_, plan_, id); load == prefixes[index - 1])
      return First(*load, id) == argument;
  }
  return index + 1 < prefixes.size() &&
      ReceiverArgumentLoad(graph_, plan_, prefixes[index + 1]) == id;
}
bool NormalLiteralPrefixField(const ValueOp& op) {
  // Computed property coercion and inferred function naming have their own
  // evaluation points. A field prefix requires the ordinary RHS position.
  const auto* named = std::get_if<ValueOwnWrite>(&op.operation);
  return !std::holds_alternative<ValueComputedOwnWrite>(op.operation) &&
      (!named || named->name_setting == PropertyNameSetting::kNone);
}
void IndexLiteralFieldSelections(LiteralFields& fields) {
  if (fields.selections.empty()) return;
  std::sort(fields.selections.begin(), fields.selections.end(), [&](const auto& a, const auto& b) {
    return std::pair{a.field, a.ordinal} < std::pair{b.field, b.ordinal};
  });
  fields.branches.resize(fields.selections.size());
  std::size_t count = 0;
  for (std::size_t i = 0; i < fields.selections.size(); ++i) {
    fields.branches[i] = i;
    for (const auto& arm : fields.selections[i].selection.arms) count += arm.roots.size();
  }
  std::sort(fields.branches.begin(), fields.branches.end(), [&](std::size_t a, std::size_t b) {
    return fields.selections[a].selection.branch < fields.selections[b].selection.branch;
  });
  fields.selection_roots.resize(count);
  std::size_t at = 0;
  for (const auto& row : fields.selections) for (const auto& arm : row.selection.arms) for (const auto root : arm.roots) {
    fields.selection_roots[at++] = root;
  }
  std::sort(fields.selection_roots.begin(), fields.selection_roots.end(), [&](OpId a, OpId b) {
    return a < b;
  });
}
void VerifyLiteralFieldSelectionIndex(const LiteralFields& fields) {
  Require(fields.branches.size() == fields.selections.size());
  std::optional<OpId> branch, field;
  std::vector<std::uint8_t> seen;
  seen.resize(fields.selection_roots.size());
  for (std::size_t i = 1; i < seen.size(); ++i) {
    Require(fields.selection_roots[i - 1] < fields.selection_roots[i]);
  }
  std::size_t ordinal = 0, count = 0;
  for (std::size_t i = 0; i < fields.selections.size(); ++i) {
    const auto& row = fields.selections[i];
    if (row.field != field) { Require(!field || *field < row.field); field = row.field; ordinal = 0; }
    Require(row.ordinal == ordinal++ && fields.branches[i] < fields.selections.size());
    const auto id = fields.selections[fields.branches[i]].selection.branch;
    Require(!branch || *branch < id); branch = id;
    for (const auto& arm : row.selection.arms) for (const auto root : arm.roots) {
      ++count;
      const auto found = std::lower_bound(fields.selection_roots.begin(), fields.selection_roots.end(), root,
          [&](OpId a, OpId b) { return a < b; });
      Require(found != fields.selection_roots.end() && *found == root && !seen[found - fields.selection_roots.begin()]++);
    }
  }
  Require(count == fields.selection_roots.size());
  std::vector<std::uint8_t>{}.swap(seen);
}
NormalLiteralReplay IndexNormalLiteralPrefixes(const ValueProgram& graph,
    const EvaluationPlan& plan, const EvaluationSequence& sequence) {
  const auto& fields = plan.literal_fields;
  Require(fields.objects.empty() && fields.nested.empty() && fields.members.empty());
  if (fields.commits.empty()) {
    Require(fields.fields.empty() && fields.prefixes.empty() && fields.prefix_fields.empty());
    return {};
  }
  const auto count = graph.ops.size();
  Require(plan.literals && fields.commits.size() == count && fields.fields.size() == count &&
      fields.prefix_fields.size() == count && fields.prefixes.size() <= count);
  NormalLiteralReplay replay;
  std::vector<std::uint8_t> seen;
  replay.next.resize(count); replay.previous_field.resize(count); seen.resize(count);
  std::size_t allocations = 0, definitions = 0, prefixes = 0;
  for (const auto& object : plan.literals->objects) {
    const auto allocation = object.allocation;
    const auto commit = fields.commits[allocation.value];
    if (!commit) continue;
    const bool domain_owned = object.form == LiteralForm::kStatements;
    if (domain_owned) {
      // Native objects may be constructed at a root or inside a consumer.
      // Only a replayed logical domain proves the order across selections.
      const auto placement = plan.operations[allocation.value].kind;
      Require(!plan.logical_objects.empty() && plan.logical_objects[allocation.value] == commit &&
          !RetainedLiteralAllocation(plan, allocation) &&
          (placement == EvaluationKind::kInline || placement == EvaluationKind::kRoot));
    }
    Require(!NestedLiteralUse(plan, allocation) &&
        *commit == plan.literals->definitions[object.first + object.count - 1]);
    ++allocations;
    auto previous = allocation;
    auto tail = allocation;
    for (const auto field : std::span(plan.literals->definitions).subspan(object.first, object.count)) {
      const auto range = fields.fields[field.value];
      if (range.count) {
        Require((domain_owned || sequence.Before(previous, field)) &&
            NormalLiteralPrefixField(graph.ops[field.value]) &&
            range.first <= fields.prefixes.size() && range.count <= fields.prefixes.size() - range.first);
        ++definitions;
        const auto lower = previous;
        for (const auto prefix : std::span(fields.prefixes).subspan(range.first, range.count)) {
          Require(prefix.value < count && !seen[prefix.value]++ && fields.prefix_fields[prefix.value] == field &&
              !fields.commits[prefix.value] && !plan.argument_prefixes.Owns(prefix) &&
              (domain_owned || (sequence.Before(previous, prefix) && sequence.Before(prefix, field))));
          const auto& operation = graph.ops[prefix.value];
          const auto placement = BeforeLogicalFusion(graph, plan, prefix.value);
          Require(domain_owned ? LinearArgumentEffect(operation, placement)
                         : NormalDiscardedExpression(operation, placement));
          // VerifyLogicalValues already replayed the staged object's exact
          // construction interval, including selected paths between fields. The
          // ordinary verifier has only the uncontracted linear corridors.
          if (!domain_owned) {
            replay.next[tail.value] = prefix;
            replay.previous_field[prefix.value] = lower;
            tail = prefix;
          }
          previous = prefix;
          ++prefixes;
        }
      }
      previous = field;
    }
    Require(domain_owned || replay.next[allocation.value].has_value());
  }
  Require(prefixes == fields.prefixes.size());
  std::size_t recorded_allocations = 0, recorded_definitions = 0;
  for (std::size_t i = 0; i < count; ++i) {
    Require(seen[i] == fields.prefix_fields[i].has_value());
    recorded_allocations += fields.commits[i].has_value();
    recorded_definitions += fields.fields[i].count != 0;
  }
  Require(allocations == recorded_allocations && definitions == recorded_definitions);
  return replay;
}
}  // namespace abcd::source
