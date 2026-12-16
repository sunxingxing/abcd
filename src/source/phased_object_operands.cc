// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <bit>

#include "../analysis/value_edits.h"
#include "assignment_values.h"
#include "call_plan.h"
#include "effect_order.h"
#include "evaluation_aliases.h"
#include "evaluation_failure.h"
#include "evaluation_liveness.h"
#include "literal_event_view.h"
#include "literal_reference_view.h"
#include "literal_field_forest.h"
#include "logical_evaluation.h"
#include "phase_composition.h"
#include "phase_corridor.h"
#include "reference_arguments.h"
#include "recovery_scratch.h"

namespace abcd::source {
namespace {
using namespace analysis;
void Require(bool value) { if (!value) throw EvaluationError::kOwnership; }

// An eager expression can consume the exact completed literal occurrence.
// Member Reference identity, stored fields and materialized operands have
// their own proofs. The composer still proves placement, effects and catches.
bool EagerLiteralInput(const ValueProgram& graph, const EvaluationPlan& plan, UseId input) {
  const auto& use = graph.uses[input.value];
  const auto* owner = std::get_if<OpId>(&use.owner);
  if (!owner || use.life != ValueLife::kLive || use.role == OperandRole::kCallee ||
      use.role == OperandRole::kReceiver || use.role == OperandRole::kStoredValue) return false;
  const auto shape = DescribeEvaluation(graph.ops[owner->value].operation);
  if (!shape || shape->inputs != InputEvaluation::kEager ||
      shape->NeedsSnapshot(plan, *owner, use.role)) return false;
  if (use.role == OperandRole::kArgument) return true;
  return shape->expression && shape->CanEmbedOperandEvaluation(use.role) &&
      (shape->source == SourceEvaluation::kDirect || shape->source == SourceEvaluation::kPure);
}

bool StoredLiteralField(const ValueProgram& graph, const EvaluationPlan& plan, UseId input) {
  const auto& occurrence = graph.uses[input.value];
  const auto* owner = std::get_if<OpId>(&occurrence.owner);
  return occurrence.role == OperandRole::kStoredValue && owner &&
      IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, *owner);
}

// A published child can be the exact RHS of a staged definition, including
// an array element. Replay its original interval at that recorded input.
bool PublishedStagedFieldInput(const ValueProgram& graph, const EvaluationPlan& plan,
    OpId allocation, UseId input) {
  return plan.operations[allocation.value].consumer == input &&
      PhasedLiteralOperand(graph, plan, allocation) && StoredLiteralField(graph, plan, input);
}

// Source ownership is a functional forest, including selected phi arms and
// native nested initializers. Resolve each parent once; storage/PC order is not
// an ownership proof, and a cycle cannot become an executable source subtree.
std::vector<OpId> Owners(const ValueProgram& graph, const EvaluationPlan& plan,
                         bool restore_references = false,
                         std::span<std::uint8_t> selected_arms = {}) {
  std::vector<std::optional<OpId>> parents;
  std::vector<OpId> roots, stack;
  std::vector<std::uint8_t> color;
  parents.resize(graph.ops.size()); roots.resize(graph.ops.size());
  stack.resize(graph.ops.size()); color.resize(graph.ops.size());
  const auto consumer = [&](UseId use) -> std::optional<OpId> {
    Require(use.value < graph.uses.size());
    const auto& owner = graph.uses[use.value].owner;
    if (const auto* op = std::get_if<OpId>(&owner)) return *op;
    const auto value = std::get<ValueId>(owner);
    return value.value < plan.logical_values.size() ? plan.logical_values[value.value] : std::nullopt;
  };
  const auto member_owners = EvaluationMemberOwners(plan);
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto& placement = plan.operations[i];
    // A composed staged allocation is the forest's original boundary, not an
    // owned child of the call when rederiving its allocation/definition chain.
    if (i < plan.logical_objects.size() && plan.logical_objects[i]) continue;
    // Projected member creation and installation are part of the object's
    // interval. Use the original owners checked by member projection.
    if (placement.kind == EvaluationKind::kMemberProjection)
      parents[i] = ObjectInstallationOwner(graph, member_owners, i);
    // A predicate snapshot runs at its registered use. Later reads of the
    // binding do not move that original evaluation out of the field.
    if ((placement.kind == EvaluationKind::kInline || placement.kind == EvaluationKind::kNestedLiteral ||
         placement.kind == EvaluationKind::kPhiInput || placement.kind == EvaluationKind::kLogicalValue ||
         placement.kind == EvaluationKind::kPredicateSnapshot) &&
        placement.consumer) parents[i] = consumer(*placement.consumer);
    if (i < plan.phase_prefixes.size() && plan.phase_prefixes[i]) parents[i] = plan.phase_prefixes[i];
    if (i < plan.phase_children.size() && plan.phase_children[i]) parents[i] = plan.phase_children[i];
    if (const auto conversion = InlinePostfixOwner(graph, plan, {static_cast<std::uint32_t>(i)}))
      parents[i] = conversion;
  }
  if (restore_references)
    for (const auto call : plan.phase_compositions) {
      if (const auto property = MemberProperty(graph, plan, call))
        parents[property->value].reset();
    }
  for (const auto& module : plan.modules) {
    if (module.pair.guard) parents[module.pair.guard->value] = module.pair.read;
  }
  for (const auto& pair : plan.guarded_reads) {
    parents[pair.guard.value] = pair.read;
  }
  // The cell analysis proves the check belongs to the initialized read.
  // Both prefix domains use that proof when ordering the field's effects.
  if (plan.cells) {
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const OpId guard{static_cast<std::uint32_t>(i)};
      if (plan.operations[i].kind != EvaluationKind::kCellGuard) continue;
      const auto input = InitializedCellGuardInput(graph, *plan.cells, guard);
      if (!input) continue;
      if (const auto* result = std::get_if<OpResult>(&graph.values[input->value].origin))
        parents[i] = result->op;
    }
  }
  if (plan.literals) for (const auto& object : plan.literals->objects) {
    // A private array element owns its staged field writes just as a
    // direct object expression does. Project both through the allocation.
    if (object.form != LiteralForm::kExpression && !ArrayOwnsStagedObject(*plan.literals, object)) continue;
    for (std::uint32_t p = 0; p < object.count; ++p) {
      parents[plan.literals->definitions[object.first + p].value] = object.allocation;
    }
  }
  if (const auto* arrays = ArrayInitializations(plan)) for (const auto& array : arrays->arrays) {
    const auto& placement = plan.operations[array.allocation.value];
    if (!placement.consumer) continue;
    const auto& occurrence = graph.uses[placement.consumer->value];
    const auto* phi = std::get_if<ValueId>(&occurrence.owner);
    const bool selected_arm = placement.kind == EvaluationKind::kPhiInput && phi &&
        occurrence.role == OperandRole::kPhiInput && consumer(*placement.consumer);
    const bool stored_field = placement.kind == EvaluationKind::kInline &&
        StoredLiteralField(graph, plan, *placement.consumer);
    if (!stored_field && !selected_arm) continue;
    // Use the array proof's original membership when projecting the enclosing
    // definition, including through a sealed selection arm. The array replay
    // and the catch checks still own its spreads and private cursors.
    for (const auto& step : std::span(arrays->steps).subspan(array.first, array.count)) {
      auto& parent = parents[step.operation.value];
      Require(!parent || parent == array.allocation);
      parent = array.allocation;
    }
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (color[i]) continue;
    std::size_t depth = 0, at = i;
    while (!color[at]) {
      color[at] = 1; stack[depth++] = OpId{static_cast<std::uint32_t>(at)};
      if (!parents[at]) { roots[at] = OpId{static_cast<std::uint32_t>(at)}; break; }
      Require(parents[at]->value < graph.ops.size()); at = parents[at]->value;
    }
    Require(!parents[at] || color[at] == 2);
    const auto root = roots[at];
    while (depth) {
      const auto node = stack[--depth];
      roots[node.value] = root;
      color[node.value] = 2;
      if (selected_arms.empty() || !parents[node.value]) continue;
      const auto placement = plan.operations[node.value];
      const auto output = placement.kind == EvaluationKind::kPhiInput && placement.consumer
          ? std::get_if<ValueId>(&graph.uses[placement.consumer->value].owner) : nullptr;
      selected_arms[node.value] = selected_arms[parents[node.value]->value] ||
          (output && plan.logical_values[output->value] == parents[node.value]);
    }
  }
  return roots;
}

struct ObjectOperands {
  std::vector<std::optional<OpId>> ends;
  std::vector<std::optional<UseId>> operands;
  std::vector<std::optional<OpId>> members;
  std::vector<std::optional<UseId>> eager_inputs;
  std::vector<std::optional<OpId>> throwers;
  std::vector<std::optional<OpId>> prefix_throwers;
  std::vector<StagedPhiArm> phi_arms;
};

enum class ObjectMode { kDiscover, kExtendSelections, kIndexEagerInputs, kVerifyPublished };

// Query the original normal graph only where the common effect index cannot
// name a single successor. A selected arm can contain a complete child
// literal; its independent interval remains an effect in that arm only.
class FieldEffectOrder {
 public:
  FieldEffectOrder(const ValueProgram& graph, const EffectOrder& effects,
      std::span<const OpId> roots, std::span<const OpId> receiver_guards)
      : graph_(graph), effects_(effects), roots_(roots), receiver_guards_(receiver_guards) {}

  template<class Child>
  bool Follows(OpId previous, OpId field, Child child) {
    const auto& target = graph_.ops[field.value];
    if (!effects_.Before(graph_, previous, target.block, target.order)) return false;
    if (entries_.empty()) {
      entries_.resize(graph_.blocks.size());
      tails_.resize(graph_.ops.size());
    }
    stack_.clear();
    if (!Follow(After(previous), field)) return false;
    while (!stack_.empty()) {
      auto& frame = stack_.back();
      auto& visit = State(frame.point);
      if (!frame.entered) {
        frame.entered = true;
        const auto& block = graph_.blocks[frame.point.block.value];
        auto next = frame.point.after ? effects_->after[frame.point.after->value] : std::optional<OpId>{};
        if (!next) {
          const auto first = frame.point.after ? frame.point.after->value + 1 : block.first_op.value;
          for (auto id = first; id < block.first_op.value + block.op_count; ++id) {
            const auto& op = graph_.ops[id];
            const OpId operation{id};
            if (op.life == ValueLife::kLive && std::holds_alternative<ValueReturn>(op.operation)) return false;
            if (roots_[id] != operation || !HasOrderedEffect(op)) continue;
            if (std::ranges::binary_search(receiver_guards_, operation)) continue;
            next = operation;
            break;
          }
        }
        if (next) {
          if (*next == field) continue;
          const auto end = child(*next);
          if (!end || !Follow(After(*end), field)) return false;
          continue;
        }
        frame.successors = std::span(graph_.edges).subspan(block.first_edge.value, block.edge_count);
        if (std::ranges::none_of(frame.successors, [&](const WorkEdge& edge) {
              return edge.kind != FlowEdgeKind::kException;
            })) return false;
      }
      if (frame.successors.empty()) {
        visit.complete = true;
        stack_.pop_back();
        continue;
      }
      const auto& edge = frame.successors.front();
      frame.successors = frame.successors.subspan(1);
      if (edge.kind != FlowEdgeKind::kException && !Follow({edge.target, {}}, field)) return false;
    }
    return true;
  }

 private:
  struct Point {
    WorkBlockId block;
    std::optional<OpId> after;
  };
  struct Visit {
    std::optional<OpId> field;
    bool complete = false;
  };
  struct Frame {
    Point point;
    std::span<const WorkEdge> successors;
    bool entered = false;
  };
  Point After(OpId id) const { return {graph_.ops[id.value].block, id}; }
  Visit& State(Point point) {
    return point.after ? tails_[point.after->value] : entries_[point.block.value];
  }
  void Push(Point point, OpId field) {
    if (stack_.size() == stack_.capacity()) {
      const auto old = stack_.capacity(), size = old ? old * 2 : 1;
      stack_.reserve(size);
    }
    State(point) = {field, false};
    stack_.push_back({point, {}});
  }
  bool Follow(Point point, OpId field) {
    const auto& visit = State(point);
    // The next private write from a shared cursor has one identity. Reuse a
    // finished suffix. Active cursors indicate a potentially repeating path.
    if (visit.field) return visit.field == field && visit.complete;
    Push(point, field);
    return true;
  }

  const ValueProgram& graph_;
  const EffectOrder& effects_;
  std::span<const OpId> roots_, receiver_guards_;
  std::vector<Visit> entries_, tails_;
  std::vector<Frame> stack_;
};

ObjectOperands Objects(const ValueProgram& graph, const EvaluationPlan& plan, ObjectMode mode = ObjectMode::kDiscover,
                       std::span<const std::uint32_t> member_arguments = {},
                       std::span<const std::pair<OpId, OpId>> native_projections = {},
                       std::pmr::vector<OpId>* immediate_leaves = nullptr,
                       std::vector<NestedLiteralMember>* staged_members = nullptr) {
  const bool index_members = mode == ObjectMode::kIndexEagerInputs;
  ObjectOperands result;
  auto& selected = result.ends;
  if (!plan.literals) return result;
  bool staged = false;
  for (const auto& object : plan.literals->objects) {
    staged |= object.form == LiteralForm::kStatements && !ArrayOwnsStagedObject(*plan.literals, object);
  }
  if (!staged) return result;
  // Operand ownership is checked separately by the phase expression/selection
  // analyses. The projected effect chain proves allocation/definition count and
  // order; original full-flow dominance still owns leaves and observations.
  // Family receiver proofs discharge guard events in both this interval and
  // the eventual argument expression. Keep the receiver loads themselves.
  std::vector<std::uint8_t> selected_arms;
  if (!plan.phase_selections.empty() && plan.literals->objects.size() > 1)
    selected_arms.resize(graph.ops.size());
  const auto roots = Owners(graph, plan, false, selected_arms);
  auto built = BuildEffectOrder(graph, roots, {},
                                plan.receiver_guards);
  if (const auto* error = std::get_if<ValueAvailabilityError>(&built)) {
    if (*error == ValueAvailabilityError::kResourceLimit) throw EvaluationError::kResourceLimit;
    if (*error == ValueAvailabilityError::kWorkLimit) throw EvaluationError::kWorkLimit;
    throw EvaluationError::kInvalidGraph;
  }
  const auto& effects = std::get<EffectOrder>(built);
  std::vector<std::optional<OpId>> allocations, catches;
  struct LiteralState { bool rejected = false, expression = false, selected_field = false; };
  std::vector<LiteralState> states;
  allocations.resize(graph.ops.size()); catches.resize(graph.ops.size());
  states.resize(graph.ops.size()); selected.resize(graph.ops.size());
  PhaseCorridors phases(graph, plan, PhaseLiteralIntervals::kExclude);
  std::vector<std::optional<OpId>> child_fields;
  std::vector<std::optional<OpId>> field_catches, exits;
  if (phases.HasLiteralStages()) {
    field_catches.resize(graph.ops.size());
    exits.resize(graph.ops.size());
  }
  std::vector<std::uint8_t> multiple, conditional_fields;
  std::vector<std::size_t> pending;
  child_fields.resize(graph.ops.size());
  result.operands.resize(graph.ops.size());
  if (index_members) result.eager_inputs.resize(graph.ops.size());
  multiple.resize(graph.ops.size());
  pending.resize(graph.ops.size());
  for (const auto& object : plan.literals->objects) {
    const auto allocation = object.allocation.value;
    if (RetainedLiteralAllocation(plan, object.allocation) || ArrayOwnsStagedObject(*plan.literals, object) ||
        (mode != ObjectMode::kDiscover && mode != ObjectMode::kExtendSelections &&
         !plan.logical_objects[allocation])) continue;
    if (object.form == LiteralForm::kExpression) {
      // An independently proved expression already projects onto its own
      // allocation. Only consider reusing a complete, unowned expression.
      if (roots[allocation] != object.allocation ||
          (allocation < plan.literals->nested.size() && plan.literals->nested[allocation])) continue;
      states[allocation].expression = 1;
    }
    if (graph.ops[object.allocation.value].exceptional == ExceptionalCompletion::kMayThrow)
      catches[object.allocation.value] = object.allocation;
    auto current = catches[allocation];
    bool partitioned = false;
    for (std::uint32_t p = 0; p < object.count; ++p) {
      const auto id = plan.literals->definitions[object.first + p];
      allocations[id.value] = object.allocation;
      if (!field_catches.empty()) field_catches[id.value] = current;
      if (const auto* stage = phases.LiteralStage(id)) {
        if (!current || !phases.SameCatch(*current, stage->prefix)) states[allocation].rejected = true;
        current = stage->tail;
        partitioned = true;
      }
    }
    if (partitioned) exits[allocation] = current;
    selected[object.allocation.value] = plan.literals->definitions[object.first + object.count - 1];
  }
  const auto member_owners = EvaluationMemberOwners(plan);
  // A staged child's allocation stays an effect boundary until its own
  // complete source tree is proved. Count observations at the canonical
  // value, ignoring only the private construction's own base occurrences.
  for (std::size_t u = 0; u < graph.uses.size(); ++u) {
    const auto& use = graph.uses[u];
    if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use)) continue;
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (owner && (plan.operations[owner->value].kind == EvaluationKind::kAlias ||
                  plan.operations[owner->value].kind == EvaluationKind::kElidedPure)) continue;
    const auto child = EvaluationProducer(graph, plan, UseId{static_cast<std::uint32_t>(u)});
    if (!child || !selected[child->value]) continue;
    if (owner && use.role == OperandRole::kBase && allocations[owner->value] == child &&
        graph.ops[owner->value].first_use.value == u) continue;
    // A native Reference's paired receiver consumes the same object already
    // evaluated at the property base. Other live observations still block
    // moving the construction into that operand.
    if (IsMemberReceiver(graph, plan, use) ||
        (owner && IsPrivateMemberReceiverUse(member_owners, *owner, *child, use.role))) continue;
    auto& input = result.operands[child->value];
    if (input) multiple[child->value] = 1;
    else input = UseId{static_cast<std::uint32_t>(u)};
  }
  for (std::size_t i = 0; i < result.operands.size(); ++i) {
    auto& input = result.operands[i]; if (!input) continue;
    const auto& occurrence = graph.uses[input->value];
    const auto* owner = std::get_if<OpId>(&occurrence.owner);
    if (index_members && !states[i].expression && !multiple[i] &&
        (EagerLiteralInput(graph, plan, *input) ||
         PublishedStagedFieldInput(graph, plan, OpId{static_cast<std::uint32_t>(i)}, *input)))
      result.eager_inputs[i] = input;
    const auto field = owner ? std::optional{roots[owner->value]} : std::nullopt;
    const auto parent = field ? allocations[field->value] : std::nullopt;
    const auto& placement = plan.operations[i];
    const auto* phi = std::get_if<ValueId>(&occurrence.owner);
    if (!multiple[i] && phi && occurrence.role == OperandRole::kPhiInput &&
        occurrence.incoming && std::holds_alternative<EdgeId>(*occurrence.incoming) &&
        !states[i].expression &&
        ((placement.kind == EvaluationKind::kPhiInput && placement.consumer == input) ||
         (!member_arguments.empty() && member_arguments[phi->value] &&
          member_arguments[phi->value] != ReferenceArguments::kUnowned &&
          placement.kind == EvaluationKind::kRoot && !plan.logical_values[phi->value])) &&
        graph.values[graph.ops[i].result->value].domain.IsLanguage()) continue;
    const bool inline_child = placement.kind == EvaluationKind::kInline && placement.consumer == input;
    const bool direct_rhs = owner && *owner == field && occurrence.role == OperandRole::kStoredValue;
    if (multiple[i] || !parent || states[parent->value].expression ||
        (!direct_rhs && !inline_child) ||
        !graph.values[graph.ops[i].result->value].domain.IsLanguage()) {
      input.reset();
      continue;
    }
    // A sealed operand of an inline RHS belongs inside that field. The
    // original operand remains the child's consumer (e.g. a call argument).
    child_fields[i] = field;
    if (owner && !selected_arms.empty() && selected_arms[owner->value]) {
      if (conditional_fields.empty()) conditional_fields.resize(graph.ops.size());
      conditional_fields[field->value] = 1;
    }
    ++pending[parent->value];
  }
  for (const auto& object : plan.literals->objects) {
    const auto i = object.allocation.value;
    if (states[i].expression && !result.operands[i]) selected[i].reset();
  }
  const auto event_owner = [&](OpId root) -> std::optional<OpId> {
    if (states[root.value].expression && selected[root.value]) return root;
    return allocations[root.value];
  };
  const auto catch_at = [&](OpId allocation, OpId field, OpId operation) -> std::optional<OpId> {
    if (exits.empty() || !exits[allocation.value]) return {};
    const auto* stage = phases.LiteralStage(field);
    if (!stage) return field_catches[field.value];
    const auto& event = graph.ops[operation.value];
    const bool after = operation == stage->tail || effects.Before(graph, stage->tail, event.block, event.order);
    return after ? stage->tail : stage->prefix;
  };
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto kind = plan.operations[i].kind;
    const auto member = kind == EvaluationKind::kMemberProjection
        ? ObjectInstallationOwner(graph, member_owners, i) : std::nullopt;
    const auto allocation = member && selected[member->value] ? member : event_owner(roots[i]);
    if (!allocation || kind == EvaluationKind::kReceiverGuard || !HasOrderedEffect(graph.ops[i]))
      continue;
    const auto id = OpId{static_cast<std::uint32_t>(i)};
    if (graph.ops[i].exceptional != ExceptionalCompletion::kMayThrow ||
        (plan.cells && IsInitializedCellGuard(graph, *plan.cells, id))) continue;
    if (const auto expected = catch_at(*allocation, roots[i], id)) {
      if (!phases.SameCatch(id, *expected)) states[allocation->value].rejected = true;
      continue;
    }
    auto& caught = catches[allocation->value];
    if (!caught) {
      // A nonthrowing allocation has no original throw port to host a local
      // save. Uniform staging can share the enclosing catch state. All
      // throwing members must still agree, and publication checks the value
      // reaching every original throw port after the individual field saves.
      if (phases.NeedsLocalStage(id)) states[allocation->value].rejected = 1;
      caught = id;
    }
    if (!phases.SameCatch(id, *caught)) states[allocation->value].rejected = 1;
  }
  const auto root_of = [&](ValueId value) -> std::optional<OpId> {
    const auto& origin = graph.values[value.value].origin;
    if (const auto* result = std::get_if<OpResult>(&origin)) return roots[result->op.value];
    if (value.value < plan.logical_values.size() && plan.logical_values[value.value])
      return roots[plan.logical_values[value.value]->value];
    return {};
  };
  // A late snapshot retains its original binding. Only a primitive already
  // spelled as an immediate, or proposed for an exact native construction,
  // can avoid moving that binding across the allocation.
  auto& immediate_scratch = *std::pmr::new_delete_resource();
  std::pmr::vector<std::pair<OpId, OpId>> candidate_leaves(&immediate_scratch);
  // Prove availability in the existing use census. Selected values and
  // checked nested expressions own their original leaves.
  for (std::size_t u = 0; u < graph.uses.size(); ++u) {
    const auto& use = graph.uses[u]; if (use.life != ValueLife::kLive) continue;
    std::optional<OpId> owner;
    if (const auto* op = std::get_if<OpId>(&use.owner)) {
      const auto kind = plan.operations[op->value].kind;
      if (graph.ops[op->value].life != ValueLife::kLive ||
          kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure ||
          kind == EvaluationKind::kReceiverGuard) continue;
      owner = roots[op->value];
      if (allocations[op->value] && use.role == OperandRole::kBase && u == graph.ops[op->value].first_use.value) continue;
      // The array proof consumes its allocation and cursor wires. Only the
      // stored element or spread iterable is a language leaf of this field.
      if (IsArrayInitialization(plan, *op) &&
          ArrayInitializationOperand(graph, *op) != UseId{static_cast<std::uint32_t>(u)}) continue;
    } else owner = root_of(std::get<ValueId>(use.owner));
    if (!owner) continue;
    const auto allocation = event_owner(*owner);
    if (!allocation || IsMemberReceiver(graph, plan, use)) continue;
    const auto operand = ResolveEvaluationOperand(plan, use.operand);
    const auto* value = std::get_if<ValueId>(&operand);
    if (!value) continue;
    const auto& site = graph.ops[allocation->value];
    const auto root = root_of(*value);
    const bool child_input = root && child_fields[root->value] == owner &&
        result.operands[root->value] == UseId{static_cast<std::uint32_t>(u)};
    const auto* producer = std::get_if<OpResult>(&graph.values[value->value].origin);
    // An optimized arm may save a primitive before allocating a nested
    // argument. Its original statement cannot remain inside a lazy field.
    // Only the verified field's phi occurrence can request this spelling.
    if (mode == ObjectMode::kExtendSelections && use.role == OperandRole::kPhiInput &&
        producer && IsRetainedImmediateCopy(graph, plan, producer->op) && !LiteralFieldPrefix(plan, producer->op)) {
      candidate_leaves.emplace_back(*allocation, producer->op);
      continue;
    }
    // ProveGuardedReads already proved guard success dominates every use of
    // this payload. Its raw domain still includes Hole at the lexical load.
    const bool checked = producer && GuardedInput(plan, producer->op);
    if ((!graph.values[value->value].domain.IsLanguage() && !checked) ||
        (root != owner && !child_input &&
            !ValueAvailableAt(graph, effects->Dominators(), *value, site.block, site.order))) {
      if (RepeatedEvaluationOperand(graph, plan, operand)) continue;
      if (immediate_leaves && producer && IsRetainedImmediateCopy(graph, plan, producer->op)) {
        const auto slot = std::ranges::lower_bound(native_projections, *allocation, {}, &std::pair<OpId, OpId>::first);
        if (slot != native_projections.end() && slot->first == *allocation) {
          candidate_leaves.emplace_back(*allocation, producer->op);
          continue;
        }
      }
      states[allocation->value].rejected = 1;
    }
  }
  const auto adjacent = [&](OpId first, OpId next) {
    return effects->after[first.value] == next && effects->before[next.value] == EffectPredecessor{first};
  };
  for (const auto& selection : plan.phase_selections) {
    if (!selection.input || std::holds_alternative<PhaseSelectionArm>(selection.owner)) continue;
    const auto field = roots[selection.Consumer().value];
    if (!allocations[field.value] || roots[selection.execution.value] != field) continue;
    // A sealed conditional field can have several incoming normal paths to
    // its write. The same owner-aware walk checks them all, including when
    // no nested literal allocation appears in the condition's arms.
    if (conditional_fields.empty()) conditional_fields.resize(graph.ops.size());
    conditional_fields[field.value] = 1;
  }
  FieldEffectOrder field_order(graph, effects, roots, plan.receiver_guards);
  // Discover the effect chain for each literal independently. A child span
  // may bridge the two anchors only at an owned operand of that field. The
  // exact successor index visits each such child once in execution order.
  for (const auto& object : plan.literals->objects) {
    const auto allocation = object.allocation;
    if (!selected[allocation.value] || states[allocation.value].expression) continue;
    auto previous = allocation;
    for (std::uint32_t p = 0; p < object.count; ++p) {
      const auto definition = plan.literals->definitions[object.first + p];
      auto next = effects->after[previous.value];
      while (next && child_fields[next->value] == definition && adjacent(previous, *next)) {
        const auto tail = states[next->value].expression ? *next : *selected[next->value];
        if (effects->position[tail.value] <= effects->position[previous.value]) break;
        previous = tail;
        next = effects->after[previous.value];
      }
      if (!adjacent(previous, definition) &&
          (conditional_fields.empty() || !conditional_fields[definition.value] ||
           !field_order.Follows(previous, definition, [&](OpId child) -> std::optional<OpId> {
             if (child_fields[child.value] != definition) return {};
             const auto input = *result.operands[child.value];
             const auto owner = std::get<OpId>(graph.uses[input.value].owner);
             if (!selected_arms[owner.value] &&
                 !effects.Before(graph, child, graph.ops[definition.value].block, graph.ops[definition.value].order))
               return {};
             return states[child.value].expression ? std::optional{child} : selected[child.value];
           }))) states[allocation.value].rejected = 1;
      previous = definition;
    }
  }
  // Propagate validity and a representative dispatch/catch-state signature
  // bottom-up. A failed child or unresolved dependency cycle invalidates its
  // containing construction. Each allocation has at most one parent use.
  std::vector<OpId> ready;
  ready.resize(graph.ops.size());
  if (!member_arguments.empty()) for (const auto& selection : plan.phase_selections) {
    if (!selection.input) continue;
    const auto* owner = std::get_if<OpId>(&graph.uses[selection.input->value].owner);
    if (owner) if (const auto allocation = allocations[roots[owner->value].value])
      states[allocation->value].selected_field = true;
  }
  std::size_t count = 0;
  for (const auto& object : plan.literals->objects) {
    const auto allocation = object.allocation;
    if (selected[allocation.value] && !pending[allocation.value]) ready[count++] = allocation;
  }
  for (std::size_t i = 0; i < count; ++i) {
    const auto child = ready[i];
    if (!child_fields[child.value]) continue;
    const auto parent = *allocations[child_fields[child.value]->value];
    if (states[child.value].rejected) states[parent.value].rejected = 1;
    states[parent.value].selected_field |= states[child.value].selected_field;
    if (const auto caught = catches[child.value]) {
      auto& enclosing = catches[parent.value];
      auto expected = catch_at(parent, *child_fields[child.value], child);
      if (!expected) expected = enclosing;
      const auto child_exit = exits.empty() ? std::nullopt : exits[child.value];
      if ((!expected && phases.NeedsLocalStage(*caught)) ||
          (expected && !phases.SameCatch(*caught, *expected)) ||
          (child_exit && !phases.SameCatch(*child_exit, expected.value_or(*caught))))
        states[parent.value].rejected = 1;
      if (!enclosing) enclosing = caught;
    }
    if (!--pending[parent.value]) ready[count++] = parent;
  }
  for (std::size_t i = 0; i < result.operands.size(); ++i) {
    auto& input = result.operands[i]; if (!input) continue;
    if (!child_fields[i]) {
      // The object interval has been proved independently of the conditional.
      // Only offer the existing phi occurrence. Selection replay still owns
      // the incoming edge, complete control path, and eager Reference order.
      const auto placement = plan.operations[i];
      if (selected[i] && !states[i].rejected && !pending[i]) {
        if (placement.kind == EvaluationKind::kPhiInput) continue;
        if (states[i].selected_field) {
          auto& arms = result.phi_arms;
          if (arms.size() == arms.capacity()) {
            const auto old = arms.capacity(), size = old ? old * 2 : 1;
            arms.reserve(size);
          }
          arms.push_back({OpId{static_cast<std::uint32_t>(i)}, *input, placement});
        }
      }
      input.reset();
      continue;
    }
    const auto parent = *allocations[child_fields[i]->value];
    if (states[parent.value].rejected || pending[parent.value]) {
      if (states[i].expression) selected[i].reset();
      input.reset();
    }
  }
  for (std::size_t i = 0; i < selected.size(); ++i) {
    if (states[i].rejected || pending[i]) selected[i].reset();
  }
  for (const auto& [allocation, producer] : candidate_leaves) {
    if (selected[allocation.value]) immediate_leaves->push_back(producer);
  }
  if (index_members) {
    // Walk the resolved dependency order in reverse to assign every original
    // event to the outermost construction that contains it. Field-prefix
    // forests are indexed by their separate proof below.
    std::vector<std::optional<OpId>> enclosing;
    enclosing.resize(graph.ops.size());
    result.members.resize(graph.ops.size());
    result.throwers.resize(graph.ops.size());
    if (!exits.empty()) result.prefix_throwers.resize(graph.ops.size());
    while (count) {
      const auto id = ready[--count];
      if (!selected[id.value]) continue;
      if (result.operands[id.value] && child_fields[id.value]) {
        const auto definition = *child_fields[id.value];
        const auto parent = *allocations[definition.value];
        enclosing[id.value] = enclosing[parent.value];
        if (staged_members && enclosing[id.value] && enclosing[id.value] != parent)
          staged_members->push_back({parent, id});
      }
      if (result.eager_inputs[id.value]) {
        if (catches[id.value] && phases.NeedsLocalStage(*catches[id.value])) result.eager_inputs[id.value].reset();
        else {
          if (!enclosing[id.value]) enclosing[id.value] = id;
          const auto exit = exits.empty() ? std::nullopt : exits[id.value];
          result.throwers[id.value] = exit ? exit : catches[id.value];
          if (exit) result.prefix_throwers[id.value] = catches[id.value];
        }
      }
    }
    for (std::size_t i = 0; i < roots.size(); ++i) {
      const auto root = roots[i];
      const auto allocation = allocations[root.value].value_or(root);
      result.members[i] = enclosing[allocation.value];
      if (staged_members && result.members[i] && result.members[i] != allocation && i != allocation.value)
        staged_members->push_back({allocation, OpId{static_cast<std::uint32_t>(i)}});
    }
  }
  for(const auto& object:plan.literal_fields.objects){selected[object.allocation.value]=object.last;}
  if (!plan.literal_fields.nested.empty()) {
    std::size_t next = 0;
    for (const auto& object : plan.literals->objects) {
      const auto id = object.allocation;
      if (plan.literal_fields.nested[next] != id) continue;
      selected[id.value] = plan.literals->definitions[object.first + object.count - 1];
      result.operands[id.value].reset();  // Executed by the containing field prefix.
      if (++next == plan.literal_fields.nested.size()) break;
    }
    Require(next == plan.literal_fields.nested.size());
  }
  return result;
}
}  // namespace

static std::vector<std::optional<LiteralReferenceView>> IndexLegacyLiteralReferences(
    const ValueProgram& graph, const EvaluationPlan& plan,
    std::vector<std::optional<OpId>>* members) {
  std::vector<std::optional<LiteralReferenceView>> result;
  if (plan.literal_arm_inputs.empty() || plan.logical_objects.empty() || !plan.literals) return result;
  const auto roots = Owners(graph, plan, true);
  auto checked = BuildEffectOrder(graph, roots);
  if (const auto* e = std::get_if<ValueAvailabilityError>(&checked)) {
    if (*e == ValueAvailabilityError::kResourceLimit)
      throw EvaluationError::kResourceLimit;
    if (*e == ValueAvailabilityError::kWorkLimit)
      throw EvaluationError::kWorkLimit;
    throw EvaluationError::kOwnership;
  }
  const auto& effects = std::get<EffectOrder>(checked);
  std::vector<std::optional<OpId>> fields;
  std::vector<std::optional<UseId>> external;
  std::vector<std::uint8_t> invalid, selected;
  fields.resize(graph.ops.size());
  external.resize(graph.ops.size());
  invalid.resize(graph.ops.size());
  selected.resize(graph.ops.size());
  result.resize(graph.ops.size());
  std::vector<std::optional<OpId>> local_members;
  auto& owned = members ? *members : local_members;
  owned.resize(graph.ops.size());
  for (auto& member : owned) {
    member.reset();
  }
  for (const auto& object : plan.literals->objects) {
    if (!plan.logical_objects[object.allocation.value]) continue;
    for (std::uint32_t i = 0; i < object.count; ++i) {
      fields[plan.literals->definitions[object.first + i].value] =
          object.allocation;
    }
  }
  for (const auto& selection : plan.phase_selections) {
    if (!selection.input) continue;
    const auto* owner =
        std::get_if<OpId>(&graph.uses[selection.input->value].owner);
    if (owner && fields[owner->value])
      selected[fields[owner->value]->value] = 1;
  }
  for (std::size_t u = 0; u < graph.uses.size(); ++u) {
    const auto& use = graph.uses[u];
    if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use)) continue;
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (owner &&
        (plan.operations[owner->value].kind == EvaluationKind::kAlias ||
         plan.operations[owner->value].kind == EvaluationKind::kElidedPure))
      continue;
    const auto value = ResolveEvaluationOperand(plan, use.operand);
    const auto* v = std::get_if<ValueId>(&value);
    const auto* origin =
        v ? std::get_if<OpResult>(&graph.values[v->value].origin) : nullptr;
    if (!origin || !selected[origin->op.value]) continue;
    if (owner && fields[owner->value] == origin->op &&
        use.role == OperandRole::kBase)
      continue;
    if (external[origin->op.value]) invalid[origin->op.value] = 1;
    external[origin->op.value] = UseId{static_cast<std::uint32_t>(u)};
  }
  for (const auto& object : plan.literals->objects) {
    const auto allocation = object.allocation;
    if (!selected[allocation.value] || invalid[allocation.value] ||
        !external[allocation.value])
      continue;
    const auto use = *external[allocation.value];
    const auto& occurrence = graph.uses[use.value];
    const auto* call = std::get_if<OpId>(&occurrence.owner);
    if (!call || occurrence.role != OperandRole::kArgument) continue;
    const auto callee = MemberProperty(graph, plan, *call);
    if (!callee) continue;
    const auto saved = BeforeLogicalFusion(graph, plan, callee->value);
    const bool proposed =
        saved.kind == EvaluationKind::kInline &&
        saved.consumer == graph.ops[call->value].first_use &&
        std::binary_search(plan.phase_compositions.begin(),
                           plan.phase_compositions.end(), *call);
    if (!proposed && (saved.kind != EvaluationKind::kRoot ||
                      saved.temporary != TemporaryReason::kCrossRegionValue))
      continue;
    const auto last = *plan.logical_objects[allocation.value];
    // The complete object proof contracts selected arms into their owning
    // definition. Original owner edges must leave no unrelated effect between
    // saved Reference, allocation, definitions and invocation.
    auto previous = allocation;
    bool ordered = true;
    for (std::uint32_t i = 0; i < object.count; ++i) {
      const auto definition = plan.literals->definitions[object.first + i];
      ordered &=
          effects->after[previous.value] == definition &&
          effects->before[definition.value] == EffectPredecessor{previous};
      previous = definition;
    }
    if (!ordered || previous != last ||
        effects->after[callee->value] != allocation ||
        effects->before[allocation.value] != EffectPredecessor{*callee} ||
        effects->after[last.value] != *call ||
        effects->before[call->value] != EffectPredecessor{last})
      continue;
    result[allocation.value] = LiteralReferenceView{last, use};
  }
  PhaseCorridors phases(graph, plan);
  // One pass charges each original forest event once. Source-owner roots also
  // include predicate prefixes, selected arm literals, nested values and calls.
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto root = roots[i];
    const auto allocation =
        fields[root.value] ? fields[root.value] : std::optional{root};
    if (!allocation || !result[allocation->value]) continue;
    owned[i] = allocation;
    if (!HasOrderedEffect(graph.ops[i])) continue;
    auto& proof = *result[allocation->value];
    const OpId id{static_cast<std::uint32_t>(i)};
    if(graph.ops[i].exceptional==ExceptionalCompletion::kMayThrow)proof.thrower=id;
    if (phases.HasCatchCopies(id) ||
        (graph.ops[i].exceptional == ExceptionalCompletion::kMayThrow &&
         !phases.SameCatch(id, std::get<OpId>(graph.uses[proof.input->value].owner))))
      invalid[allocation->value] = 1;
  }
  // Reprove ordinary operand trees BEFORE their membership can replace the
  // usual phase equations. Ownership flags alone cannot hide a reordered or
  // duplicated getter. LiteralPlan and selection certificates retain their
  // separate nested/protocol uses; implicit definition bases are not reads.
  std::vector<PhaseEffectInterval> intervals;
  std::vector<std::uint8_t> consumed;
  intervals.resize(graph.ops.size());
  consumed.resize(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const OpId id{static_cast<std::uint32_t>(i)};
    intervals[i] = phases.Interval(id);
    if (!owned[i]) continue;
    const auto allocation = *owned[i];
    const auto& op = graph.ops[i];
    const auto shape = DescribeEvaluation(op.operation);
    if (!shape || shape->Count() != op.use_count) {
      invalid[allocation.value] = 1;
      continue;
    }
    std::optional<PhaseEffectInterval> children;
    for (std::uint32_t j = 0; j < op.use_count; ++j) {
      const UseId use{op.first_use.value + j};
      const auto& occurrence = graph.uses[use.value];
      if (IsMemberReceiver(graph, plan, occurrence) ||
          (fields[i] && occurrence.role == OperandRole::kBase))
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
      if (interval.count > interval.end) invalid[allocation.value] = 1;
      if (std::holds_alternative<ValueBranch>(op.operation) && interval.count)
        invalid[allocation.value] = 1;
      if (!interval.count) continue;
      if (children) {
        if (children->end != interval.end - interval.count)
          invalid[allocation.value] = 1;
        children->count += interval.count;
        children->end = interval.end;
      } else
        children = interval;
    }
    if (children) {
      if (children->end != phases.EffectsBefore(id))
        invalid[allocation.value] = 1;
      intervals[i].count += children->count;
    }
  }
  for (std::size_t i = 0; i < owned.size(); ++i) {
    if (!owned[i] || i == owned[i]->value) continue;
    if (plan.operations[i].kind == EvaluationKind::kInline && !consumed[i] &&
        !CrossLogicalInline(graph, plan, {static_cast<std::uint32_t>(i)}))
      invalid[owned[i]->value] = 1;
  }
  for (std::size_t i = 0; i < result.size(); ++i) {
    if (invalid[i]) result[i].reset();
  }
  for (auto& member : owned) {
    if (member && !result[member->value]) member.reset();
  }
  return result;
}

static bool LiteralExpressionInput(const ValueProgram& graph, const EvaluationPlan& plan, OpId allocation, UseId input) {
  if (EagerLiteralInput(graph, plan, input)) return true;
  const auto& use = graph.uses[input.value];
  const auto* owner = std::get_if<OpId>(&use.owner);
  if (!owner) return false;
  const auto shape = DescribeEvaluation(graph.ops[owner->value].operation);
  if (!shape || shape->inputs != InputEvaluation::kEager || shape->NeedsSnapshot(plan, *owner, use.role)) return false;
  // A private field can consume a complete array's sole external occurrence.
  // Composition must still replay every event through the field definition.
  if (StoredLiteralField(graph, plan, input) && ArrayLiteralFor(plan, allocation)) return true;
  const auto placement = BeforeResultComposition(plan, allocation.value);
  // Borrow the literal's already owned occurrence through an eager wrapper.
  // The final expression must still replay the literal's full event interval.
  if (placement.kind == EvaluationKind::kInline && placement.consumer == input) return true;
  // The literal feeds the assignment's RHS. The assignment itself is the
  // producer at its consuming operand; both edges keep their original order.
  return owner->value < plan.assignment_consumers.size() && plan.assignment_consumers[owner->value] &&
      shape->assignment_result == use.role;
}

// Reuse published staged constructions at eager operands and at their
// already projected stored-value occurrences.
// Discovery can find additional objects after an operand changes ownership;
// those must enter the plan through PublishStagedObjectOperands before a
// composition can consume them during independent replay.
// The expression composer must still consume that entire interval in its
// original position relative to member lookup, other operands and invocation.
static void IndexStagedLiteralReferences(
    const ValueProgram& graph, const EvaluationPlan& plan, std::vector<std::optional<LiteralReferenceView>>& result,
    std::vector<std::optional<OpId>>& owned, std::vector<NestedLiteralMember>* staged_members) {
  if (plan.logical_objects.empty() || !plan.literals) return;
  bool has_candidate = false;
  for (std::size_t u = 0; u < graph.uses.size(); ++u) {
    const UseId input{static_cast<std::uint32_t>(u)};
    const auto& use = graph.uses[u];
    const bool eager = EagerLiteralInput(graph, plan, input);
    if (!eager && (use.life != ValueLife::kLive || use.role != OperandRole::kStoredValue)) continue;
    const auto producer = EvaluationProducer(graph, plan, input);
    if (producer && plan.logical_objects[producer->value] &&
        (result.empty() || !result[producer->value]) &&
        (eager || PublishedStagedFieldInput(graph, plan, *producer, input))) {
      has_candidate = true;
      break;
    }
  }
  if (!has_candidate) return;
  const auto objects = Objects(graph, plan, ObjectMode::kIndexEagerInputs, {}, {}, nullptr, staged_members);
  if (objects.members.empty()) return;
  std::vector<std::uint8_t> blocked;
  blocked.resize(graph.ops.size());
  for (std::size_t i = 0; i < objects.members.size(); ++i) {
    const auto owner = objects.members[i];
    if (owner && !owned.empty() && owned[i] && objects.members[owned[i]->value] != owner)
      blocked[owner->value] = 1;
  }
  if (result.empty()) result.resize(graph.ops.size());
  if (owned.empty()) owned.resize(graph.ops.size());
  for (std::size_t i = 0; i < objects.members.size(); ++i) {
    const auto id = OpId{static_cast<std::uint32_t>(i)};
    const auto input = objects.eager_inputs[i];
    if (blocked[i] || !objects.ends[i] || !input || !objects.members[i]) {
      blocked[i] = 1;
      continue;
    }
    if (!result[i]) result[i] = LiteralReferenceView{.last = *objects.ends[i], .input = *input,
        .thrower = objects.throwers[i],
        .prefix_thrower = objects.prefix_throwers.empty() ? std::nullopt : objects.prefix_throwers[i]};
  }
  for (std::size_t i = 0; i < objects.members.size(); ++i) {
    const auto owner = objects.members[i];
    if (owner && !blocked[owner->value]) owned[i] = owner;
  }
  if (staged_members) {
    std::erase_if(*staged_members, [&](const NestedLiteralMember& row) {
      const auto owner = objects.members[row.allocation.value];
      return !owner || blocked[owner->value] || objects.members[row.member.value] != owner;
    });
  }
}

// LiteralPlan has already proved the original property and operand owner
// tree. Count its only external observation and index its original event
// identities. The composer still checks contiguity, copies and catch state
// in the invocation's actual operand order.
static void IndexExpressionLiteralReferences(const ValueProgram& graph, const EvaluationPlan& plan,
    std::vector<std::optional<LiteralReferenceView>>& result,
    std::vector<std::optional<OpId>>& owned, bool ordinary = true,
    std::vector<std::optional<OpId>>* nested_intervals = nullptr) {
  if (!plan.literals) return;
  std::vector<std::optional<OpId>> ends;
  if (ordinary) for (const auto& object : plan.literals->objects) {
    const auto i = object.allocation.value;
    if (object.form != LiteralForm::kExpression ||
        (i < plan.literals->nested.size() && plan.literals->nested[i]) ||
        (i < result.size() && result[i])) continue;
    if (ends.empty()) ends.resize(graph.ops.size());
    ends[i] = plan.literals->definitions[object.first + object.count - 1];
  }
  std::vector<std::uint32_t> selected;
  if (const auto* arrays = ArrayInitializations(plan)) for (const auto& array : arrays->arrays) {
    if (!ordinary && !array.selected_inputs) continue;
    if (ends.empty()) ends.resize(graph.ops.size());
    ends[array.allocation.value] = arrays->steps[array.first + array.count - 1].operation;
    if (array.selected_inputs) {
      if (selected.empty()) selected.resize(graph.ops.size());
      selected[array.allocation.value] = array.selected_inputs;
    }
  }
  if (ends.empty()) return;
  // Use the same read/guard ownership as the phase interval verifier. An
  // explicit check inside a field is an original event of that literal.
  const auto events = BuildLiteralEventView(graph, plan);
  const auto member_owners = std::span(plan.member_owners);
  std::vector<std::optional<UseId>> arguments;
  std::vector<std::uint8_t> blocked;
  arguments.resize(graph.ops.size()); blocked.resize(graph.ops.size());
  for (std::size_t u = 0; u < graph.uses.size(); ++u) {
    const UseId input{static_cast<std::uint32_t>(u)};
    const auto& use = graph.uses[u];
    if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use)) continue;
    const auto* consumer = std::get_if<OpId>(&use.owner);
    if (consumer && (plan.operations[consumer->value].kind == EvaluationKind::kAlias ||
                     plan.operations[consumer->value].kind == EvaluationKind::kElidedPure)) continue;
    const auto allocation = EvaluationProducer(graph, plan, input);
    if (!allocation || !ends[allocation->value]) continue;
    // The VM receiver of a native Reference is the same observation as its
    // property base. The complete literal interval still has to fit there.
    if (IsMemberReceiver(graph, plan, use) ||
        (consumer && IsPrivateMemberReceiverUse(member_owners, *consumer, *allocation, use.role)))
      continue;
    if (consumer && use.role == OperandRole::kBase && events.events[consumer->value] &&
        events.events[consumer->value]->allocation == *allocation &&
        events.events[consumer->value]->role == LiteralEventRole::kDefinition) continue;
    if (consumer && IsArrayInitialization(plan, *consumer) &&
        ArrayInitializations(plan)->owners[consumer->value] == allocation &&
        graph.ops[consumer->value].first_use == input) continue;
    auto& argument = arguments[allocation->value];
    if (argument || !LiteralExpressionInput(graph, plan, *allocation, input)) blocked[allocation->value] = 1;
    else argument = input;
  }
  std::vector<std::size_t> counts;
  counts.resize(graph.ops.size());
  for (std::size_t i = 0; i < events.events.size(); ++i) {
    if (!events.events[i]) continue;
    const auto allocation = events.events[i]->allocation;
    const auto root = allocation.value;
    counts[root] += PhaseCorridors::Event(graph.ops[i], BeforeResultComposition(plan, i));
    if (owned.empty()) continue;
    const auto enclosing = nested_intervals && owned[root] != allocation ? owned[root] : std::nullopt;
    if (owned[i] != enclosing) blocked[root] = 1;
  }
  for (std::size_t i = 0; i < ends.size(); ++i) {
    if (!ends[i] || !counts[i]) continue;
    const auto selections = selected.empty() ? 0 : selected[i];
    if ((!arguments[i] || blocked[i]) && !selections) continue;
    if (nested_intervals && !selections && !owned.empty() && owned[i]) {
      // The enclosing construction keeps event ownership. Replay an inner
      // interval only through its exact, already published eager occurrence.
      const auto placement = BeforeResultComposition(plan, i);
      if (placement.kind != EvaluationKind::kInline || placement.consumer != arguments[i]) continue;
    }
    if (result.empty()) result.resize(graph.ops.size());
    const auto input = blocked[i] ? std::nullopt : arguments[i];
    result[i] = LiteralReferenceView{*ends[i], input, {}, counts[i], selections};
  }
  if (result.empty()) return;
  if (owned.empty()) owned.resize(graph.ops.size());
  for (std::size_t i = 0; i < events.events.size(); ++i) {
    const auto& event = events.events[i];
    if (!event) continue;
    const auto& view = result[event->allocation.value];
    if (!view || !view->ordered_events) continue;
    if (nested_intervals && view->input && owned[i] && owned[i] != event->allocation) {
      const auto placement = BeforeResultComposition(plan, event->allocation.value);
      if (placement.kind == EvaluationKind::kInline && placement.consumer == view->input) {
        // Keep the enclosing proof's coverage. The inner span, including any
        // selection joins, is replayed through this exact operand occurrence.
        if (nested_intervals->empty()) (*nested_intervals).resize(graph.ops.size());
        (*nested_intervals)[i] = event->allocation;
        continue;
      }
    }
    owned[i] = event->allocation;
  }
}

std::vector<std::optional<LiteralReferenceView>> IndexLiteralReferences(
    const ValueProgram& graph, const EvaluationPlan& plan,
    std::vector<std::optional<OpId>>* members,
    LiteralReferenceDomain domain, std::vector<std::optional<OpId>>* nested_intervals,
    std::vector<NestedLiteralMember>* staged_members) {
  std::vector<std::optional<OpId>> local;
  auto& owned=members?*members:local;
  if (domain == LiteralReferenceDomain::kNativeExpressions ||
      domain == LiteralReferenceDomain::kNativeWithStagedArguments) {
    std::vector<std::optional<LiteralReferenceView>> result;
    IndexExpressionLiteralReferences(graph, plan, result, owned);
    if (domain == LiteralReferenceDomain::kNativeWithStagedArguments)
      IndexStagedLiteralReferences(graph, plan, result, owned, staged_members);
    return result;
  }
  auto result=IndexLegacyLiteralReferences(graph,plan,&owned);
  if(!plan.literal_fields.objects.empty() && result.empty())result.resize(graph.ops.size());
  if(!plan.literal_fields.objects.empty() && owned.empty())owned.resize(graph.ops.size());
  for(const auto& object:plan.literal_fields.objects){
    result[object.allocation.value]=LiteralReferenceView{object.last,object.argument};
  }
  for(std::size_t i=0;i<plan.literal_fields.members.size();++i){
    const auto owner=plan.literal_fields.members[i];if(!owner)continue;
    Require(!owned[i]||owned[i]==owner);owned[i]=owner;
    if(!HasOrderedEffect(graph.ops[i]))continue;
    if(graph.ops[i].exceptional==ExceptionalCompletion::kMayThrow)
      result[owner->value]->thrower=OpId{static_cast<std::uint32_t>(i)};
  }
  if (domain == LiteralReferenceDomain::kEagerArguments) {
    IndexStagedLiteralReferences(graph, plan, result, owned, staged_members);
    IndexExpressionLiteralReferences(graph, plan, result, owned, true, nested_intervals);
  } else if (HasArraySelections(plan))
    IndexExpressionLiteralReferences(graph, plan, result, owned, false);
  return result;
}

static bool PublishObjects(const ValueProgram& graph, EvaluationPlan& plan, std::span<const std::pair<OpId, OpId>> required, std::span<const std::uint32_t> member_arguments = {},
    std::pmr::vector<OpId>* immediate_leaves = nullptr,
    std::span<const StagedArgumentDemand> staged_arguments = {},
    ObjectMode mode = ObjectMode::kDiscover) {
  std::vector<StagedPhiArm> arms;
  const auto accepted = [&] {
    auto objects = Objects(graph, plan, mode, member_arguments, required, immediate_leaves);
    auto& selected = objects.ends;
    // Objects has dropped its effect, corridor, and dependency checks.
    // Only returned columns belong to this operation.
    for (const auto& [allocation, last] : required) {
      if (selected.empty() || selected[allocation.value] != last) return false;
    }
    // Reopening discovery must preserve every committed end and prove a
    // new interval before changing either placements or immediate spelling.
    if (mode == ObjectMode::kExtendSelections) {
      bool extended = false;
      for (const auto& object : plan.literals->objects) {
        if (RetainedLiteralAllocation(plan, object.allocation)) continue;
        const auto id = object.allocation.value;
        if (!plan.logical_objects.empty() && plan.logical_objects[id]) {
          if (selected.empty() || selected[id] != plan.logical_objects[id]) return false;
        } else if (!selected.empty() && selected[id]) extended = true;
      }
      if (!extended) return false;
    }
    bool any = false;
    for (const auto& object : selected) { any |= object.has_value(); }
    if (!any) return true;
    for (const auto& object : plan.literals->objects) {
      // Discovery excludes arrays sealed at a retained write. Carry their
      // ends through publication without changing their operand placements.
      if (RetainedLiteralAllocation(plan, object.allocation)) {
        selected[object.allocation.value] = plan.logical_objects[object.allocation.value];
        continue;
      }
      if (!selected[object.allocation.value]) continue;
      for (std::uint32_t p = 0; p < object.count; ++p) {
        const auto id = plan.literals->definitions[object.first + p];
        plan.operations[id.value] = {EvaluationKind::kInitializer, {}, {}};
      }
      if (const auto input = objects.operands[object.allocation.value]) {
        const auto kind = graph.uses[input->value].role == OperandRole::kPhiInput
            ? EvaluationKind::kPhiInput : EvaluationKind::kInline;
        plan.operations[object.allocation.value] = {kind, input, {}};
      }
      else if (PhasedLiteralOperand(graph, plan, object.allocation))
        plan.operations[object.allocation.value] = {EvaluationKind::kRoot, {}, TemporaryReason::kMultipleUses};
    }
    plan.logical_objects = std::move(selected);
    arms = std::move(objects.phi_arms);
    return true;
  }();
  // The selected ends have transferred to the plan. Other discovery columns
  // are destroyed, even when no candidate committed.
  // The first pass can see a private definition before its construction
  // owns the interval. Revisit the operand proofs once the matching end is
  // published. A still-unproved or already placed argument adds no replay.
  const bool exposed = accepted && !plan.logical_objects.empty() &&
      std::ranges::any_of(staged_arguments, [&](const StagedArgumentDemand& demand) {
        return plan.logical_objects[demand.allocation.value] == demand.last &&
            plan.operations[demand.allocation.value].consumer != demand.input;
      });
  if (!arms.empty() || exposed) {
    for (const auto& arm : arms) {
      plan.operations[arm.allocation.value] = {EvaluationKind::kPhiInput, arm.input, {}};
    }
    if (!RefreshPhaseSelectionExecutions(graph, plan, true, arms))
      for (const auto& arm : arms) plan.operations[arm.allocation.value] = arm.original;
  }
  std::vector<StagedPhiArm>{}.swap(arms);
  return accepted;
}
bool PublishStagedObjectOperands(const ValueProgram& graph, EvaluationPlan& plan, std::span<const std::pair<OpId, OpId>> required, std::pmr::vector<OpId>* immediate_leaves) {
  return PublishObjects(graph, plan, required, {}, immediate_leaves);
}
void RefreshSelectedObjects(const ValueProgram& graph, EvaluationPlan& plan) {
  std::pmr::vector<OpId> repeated(std::pmr::new_delete_resource());
  if (!PublishObjects(graph, plan, {}, {}, &repeated, {}, ObjectMode::kExtendSelections)) return;
  for (const auto id : repeated)
    plan.operations[id.value] = {EvaluationKind::kElidedPure, {}, {}, LogicalObservations::kOrdinary, true};
}
void BuildPhasedObjectOperands(const ValueProgram& graph, EvaluationPlan& plan) {
  PublishObjects(graph, plan, {});
}
void BuildInitialStagedOperands(const ValueProgram& graph, EvaluationPlan& plan, const InitialPhaseSelections& initial) {
  PublishObjects(graph, plan, {}, initial.member_arguments, nullptr, initial.staged_arguments);
}
void VerifyPhasedObjectOperands(const ValueProgram& graph, const EvaluationPlan& plan) {
  // Validate field forests before any of their IDs can index the projection.
  VerifyLiteralFieldForests(graph, plan);
  Require(plan.logical_objects.empty() || plan.logical_objects.size() == graph.ops.size());
  const auto check = [&](bool condition, OpId id) {
    if (!condition) throw EvaluationFailure{EvaluationError::kOwnership,
        EvaluationAt(graph, plan, id, EvaluationObligation::kProjection)};
  };
  for (const auto& object : plan.literal_fields.objects) {
    check(!plan.logical_objects.empty() && plan.logical_objects[object.allocation.value] == object.last,
        object.allocation);
  }
  if (plan.literals) for (const auto& object : plan.literals->objects) {
    const auto allocation = object.allocation;
    if (RetainedLiteralAllocation(plan, allocation)) continue;
    const bool published = (!plan.logical_objects.empty() && plan.logical_objects[allocation.value]) ||
        ArrayOwnsStagedObject(*plan.literals, object);
    if (!published && object.form != LiteralForm::kStatements) continue;
    for (std::uint32_t p = 0; p < object.count; ++p) {
      const auto definition = plan.literals->definitions[object.first + p];
      const auto& placement = plan.operations[definition.value];
      // Unprojected staged writes remain visible to the normal effect and
      // catch-order verifier. kInitializer would suppress them there.
      check(published ? placement == OpEvaluation{EvaluationKind::kInitializer, {}, {}} :
                        placement.kind != EvaluationKind::kInitializer, definition);
    }
  }
  // Later composition can make an unclaimed literal eligible. Replay only
  // published claims, leaving independently valid statement plans intact.
  const auto published = [&](std::size_t i) {
    return plan.logical_objects[i] && !RetainedLiteralAllocation(plan, {static_cast<std::uint32_t>(i)});
  };
  std::size_t first = 0;
  for (; first < plan.logical_objects.size(); ++first) {
    if (published(first)) break;
  }
  if (first == plan.logical_objects.size()) return;
  const auto objects = Objects(graph, plan, ObjectMode::kVerifyPublished);
  for (std::size_t i = first; i < plan.logical_objects.size(); ++i) {
    if (!published(i)) continue;
    const OpId allocation{static_cast<std::uint32_t>(i)};
    check(!objects.ends.empty() && plan.logical_objects[i] == objects.ends[i], allocation);
    if (const auto input = objects.operands[i]) {
      const auto kind = graph.uses[input->value].role == OperandRole::kPhiInput
          ? EvaluationKind::kPhiInput : EvaluationKind::kInline;
      check(plan.operations[i] == OpEvaluation{kind, input, {}}, allocation);
    }
    else
      check(!PhasedLiteralOperand(graph, plan, allocation), allocation);
  }
}
}  // namespace abcd::source
