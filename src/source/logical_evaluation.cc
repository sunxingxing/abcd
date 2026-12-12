// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phase_composition.h"
#include "logical_evaluation.h"
#include "literal_field_forest.h"
#include "array_allocation_motion.h"
#include "assignment_values.h"
#include "construction_dependencies.h"
#include "selection_construction.h"
#include "selection_dependencies.h"
#include "evaluation_failure.h"
#include "evaluation_aliases.h"
#include "evaluation_liveness.h"
#include "expression_observation.h"
#include "logical_regions.h"
#include "literal_event_view.h"
#include "selection_consumer.h"
#include "selection_arm_coverage.h"
#include "phase_corridor.h"
#include "phase_evaluation.h"
#include "phase_predicate_prefix.h"
#include "call_plan.h"
#include "module_evaluation.h"
#include "normal_plan_checks.h"
#include "numeric_update.h"
#include "reference_arguments.h"
#include <bit>
#include <limits>
#include <tuple>
#include "../analysis/value_flow.h"

namespace abcd::source {
std::vector<std::optional<analysis::OpId>> IndexSelectionRoots(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, TreeCheckBudget& budget, PredicateCopies copies, SelectionRoots view,
    std::span<const std::optional<analysis::OpId>> module_peers) {
  using namespace analysis;
  enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
  const bool expression = view != SelectionRoots::kPurePredicate;
  const bool published = view == SelectionRoots::kPublishedInitializer;
  const bool initializer = view == SelectionRoots::kCandidateInitializer;
  const auto field = [&](OpId id) {
    return published ? plan.operations[id.value].kind == EvaluationKind::kInitializer
                     : initializer && NativeStagedField(graph, plan, id);
  };
  std::vector<std::optional<OpId>> roots;
  budget.Array(roots, graph.ops.size());
  const auto retained = budget.ActiveBytes();
  {
    std::vector<OpId> path;
    std::vector<Visit> state;
    budget.Array(path, graph.ops.size()); budget.Array(state, graph.ops.size());
    // Functional-graph memoization is linear in operations. Storage order is
    // not a dominance fact; an active cycle never acquires a branch owner.
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); if (state[i] == Visit::kDone) continue;
      OpId at{static_cast<std::uint32_t>(i)}; std::size_t count = 0;
      while (state[at.value] == Visit::kUnseen) {
        budget.Step(); state[at.value] = Visit::kActive; path[count++] = at;
        const auto original = published ? plan.operations[at.value] : BeforeLogicalFusion(graph, plan, at.value);
        const auto& op = graph.ops[at.value];
        if (!expression &&
            (op.normal != LanguageEffect::kNone || op.before_throw != LanguageEffect::kNone ||
             op.exceptional != ExceptionalCompletion::kImpossible)) break;
        std::optional<OpId> owner;
        if (expression && !module_peers.empty() &&
            plan.operations[at.value].kind == EvaluationKind::kModuleGuard) {
          // The checked live-binding read owns this exact throwing guard.
          // An unrelated guard has no expression consumer in this view.
          owner = module_peers[at.value];
        } else if (copies == PredicateCopies::kTransparent && std::holds_alternative<ValueCopy>(op.operation) &&
            op.result && op.use_count == 1) {
          // Original SSA identity, independent of a published transport's
          // restored placement. Multiple observations retain the snapshot.
          bool multiple = false;
          for (auto use = graph.values[op.result->value].first_use; use; use = graph.uses[use->value].next) {
            budget.Step(); const auto& input = graph.uses[use->value];
            if (input.life != ValueLife::kLive) continue;
            const auto* reader = std::get_if<OpId>(&input.owner);
            if (!reader || owner) { multiple = true; break; }
            owner = *reader;
          }
          if (multiple) break;
        } else {
          const auto& placement = plan.operations[at.value];
          // Follow the assignment occurrence in the candidate expression.
          // Other snapshot uses read its binding and own no evaluation event.
          const bool inline_operand = original.kind == EvaluationKind::kInline ||
              (published && (original.kind == EvaluationKind::kLogicalValue ||
                             original.kind == EvaluationKind::kLogicalLeft));
          auto consumer = expression && placement.kind == EvaluationKind::kPredicateSnapshot
              ? placement.consumer : inline_operand ? original.consumer : std::nullopt;
          if (expression && plan.argument_prefixes.Owns(at))
            consumer = plan.argument_prefixes.owners[at.value];
          // Literal replay restores a consumed RHS as an effect snapshot in
          // the local view. Its exact published operand still proposes the
          // same initializer, independently verified by the literal domain.
          if (!consumer && initializer && original.temporary == TemporaryReason::kEffectSnapshot &&
              placement.kind == EvaluationKind::kInline && placement.consumer) {
            const auto& use = graph.uses[placement.consumer->value];
            const auto* field = std::get_if<OpId>(&use.owner);
            if (field && NativeStagedFieldOperand(graph, plan, *field, use.role)) consumer = placement.consumer;
          }
          if (consumer && consumer->value < graph.uses.size())
            if (const auto& use = graph.uses[consumer->value]; const auto* reader = std::get_if<OpId>(&use.owner)) {
              if (!field(*reader) || use.role == OperandRole::kStoredValue ||
                  (use.role == OperandRole::kKey && IsComputedDataDefinition(graph.ops[reader->value].operation)))
                owner = *reader;
            }
        }
        if (!owner) break;
        at = *owner;
      }
      const bool boundary = std::holds_alternative<ValueBranch>(graph.ops[at.value].operation) ||
          (expression && plan.operations[at.value].kind == EvaluationKind::kPhiInput) ||
          field(at);
      const auto root = state[at.value] == Visit::kDone ? roots[at.value] :
          boundary ? std::optional{at} : std::nullopt;
      while (count) {
        budget.Step(); const auto id = path[--count]; roots[id.value] = root; state[id.value] = Visit::kDone;
      }
    }
  }
  budget.Release(budget.ActiveBytes() - retained);
  return roots;
}
namespace {
using namespace analysis;
void Require(bool condition) { if (!condition) throw EvaluationError::kOwnership; }
struct Interval { std::size_t count = 0, end = 0; };
struct ArrayIntervalStep {
  bool fits;
  std::optional<OpId> selection;
  std::optional<std::pair<OpId, UseId>> proposed{};
  std::optional<OpId> owned{};
  bool construction = false;
};
bool ArrayReferenceOperand(const ValueProgram& graph, const EvaluationPlan& plan, UseId input) {
  const auto* owner = std::get_if<OpId>(&graph.uses[input.value].owner);
  return owner && IsArrayInitialization(plan, *owner) && ArrayInitializationOperand(graph, *owner) == input;
}
bool Inputs(EvaluationKind kind) {
  return kind == EvaluationKind::kRoot || kind == EvaluationKind::kInline || kind == EvaluationKind::kPredicateSnapshot ||
      kind == EvaluationKind::kLogicalLeft || kind == EvaluationKind::kLogicalValue || kind == EvaluationKind::kPhiInput;
}
const ControlPlan* NormalSelectionControl(const ValueProgram& graph,
    const EvaluationPlan& plan, TreeCheckBudget& budget, std::optional<ControlPlan>& owned) {
  if (plan.flow != EvaluationFlow::kNormal || !plan.phis) return nullptr;
  bool predicate = false;
  for (const auto& op : graph.ops) {
    budget.Step(); const auto* branch = std::get_if<ValueBranch>(&op.operation);
    if (op.life == ValueLife::kLive && branch) { predicate = true; break; }
  }
  if (!predicate) return nullptr;
  if (const auto* borrowed = ScopedNormalPlans::SelectionControl(graph)) return borrowed;
  auto built = BuildControlPlan(graph, budget.Remaining());
  const auto* control = std::get_if<ControlPlan>(&built);
  if (!control) {
    const auto error = ControlResultError(built);
    if (error == ControlError::kResourceLimit) throw EvaluationError::kResourceLimit;
    if (error == ControlError::kWorkLimit) throw EvaluationError::kWorkLimit;
    return nullptr;
  }
  budget.Admit(control->allocated_bytes, 1);
  budget.Step(control->work);
  owned = std::get<ControlPlan>(std::move(built));
  return &*owned;
}
std::vector<SelectionRegion> Regions(const ValueProgram& graph, const EvaluationPlan& plan, TreeCheckBudget& budget,
    std::vector<DiscardedSelection>* discarded = nullptr) {
  std::optional<ControlPlan> owned;
  const auto* control = NormalSelectionControl(graph, plan, budget, owned);
  if (!control) return {};
  auto regions = FindSelectionExpressions(graph, *control, plan, budget, nullptr, {}, true,
      ConstructionArmDiscovery::kPublished, discarded);
  if (owned) {
    const auto bytes = owned->allocated_bytes;
    owned.reset();
    budget.Release(bytes);
  }
  return regions;
}
std::size_t Events(const ValueOp& op, const OpEvaluation& placement) {
  // Proven liveness omissions and guards have no separate event, as in the
  // main planner. A cell or module guard belongs to its paired read, and a
  // derived constructor's receiver guard to the native `this` access it
  // precedes. A proved private array cursor has no separate language effect.
  if (PostfixConstituent(placement.kind) || placement.kind == EvaluationKind::kElidedPure ||
      placement.kind == EvaluationKind::kCellGuard || placement.kind == EvaluationKind::kModuleGuard ||
      placement.kind == EvaluationKind::kReceiverGuard || placement.kind == EvaluationKind::kArrayCursor)
    return 0;
  if (std::holds_alternative<ValueModuleRead>(op.operation)) return 2;
  const auto shape = DescribeEvaluation(op.operation);
  // The corridor owns a pure control transfer as an anchor, not a language
  // effect. Keeping it on the effect clock would make block splitting change
  // expression ownership. Conditional transfers remain atomic events above.
  if (op.normal == LanguageEffect::kNone && op.before_throw == LanguageEffect::kNone &&
      op.exceptional == ExceptionalCompletion::kImpossible && shape &&
      shape->control == ControlEvaluation::kNormal && shape->Count() == 0) return 0;
  return OrderedEvaluation(op) || IsEnvironmentState(op.operation);
}
// A selected initializer may own its previously pinned local RHS. Restore that
// exact snapshot for the original local proof; the domain separately proves its
// movement and unique consumption into the property definition.
bool FieldValue(const ValueProgram& graph, const EvaluationPlan& plan, OpId id) {
  const auto& placement = plan.operations[id.value];
  if (placement.kind != EvaluationKind::kInline || !placement.consumer ||
      placement.consumer->value >= graph.uses.size()) return false;
  const auto& use = graph.uses[placement.consumer->value];
  const auto* owner = std::get_if<OpId>(&use.owner);
  return owner && owner->value < graph.ops.size() &&
      (use.role == OperandRole::kStoredValue || use.role == OperandRole::kKey) &&
      graph.ops[owner->value].block == graph.ops[id.value].block &&
      plan.operations[owner->value].kind == EvaluationKind::kInitializer &&
      IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, *owner);
}
struct SelectionBlock {
  bool header = false;
  std::optional<OpId> prefix_end;
};
bool Available(const ValueProgram& graph, const SelectionRegion& region, const std::vector<SelectionBlock>& used) {
  const auto& header = used[region.header.value]; const auto& join_block = used[region.join.value];
  if (!region.complete_phi || region.parent || header.header || join_block.header || join_block.prefix_end) return false;
  // A preceding selection ends at its join consumer, not at the end of that
  // block. The suffix may be another header; Domain still checks all intervening
  // events and exclusive dependencies. Each block is scanned at most twice.
  if (header.prefix_end && graph.ops[header.prefix_end->value].order >= graph.ops[region.boolean.value].order) return false;
  const auto join = graph.blocks[region.join.value].first_op.value;
  if (region.last_dependency) return region.last_dependency->value < join;
  if (region.branch.value >= join) return false;
  // The ordinary forest builds a fused selection at its join. A split
  // incoming edge may allocate its primitive leaf after that point: the
  // forest already spells that leaf on demand. Other producers still need
  // their syntax before the join. Neither check uses the arm block number.
  const auto* right = std::get_if<ValueId>(&region.right);
  const auto* producer = right ? std::get_if<OpResult>(&graph.values[right->value].origin) : nullptr;
  return producer && (producer->op.value < join || IsSelectionConstant(graph, producer->op));
}
std::optional<OpId> ScopedJoinPrefix(const ValueProgram& graph, WorkBlockId join, OpId end) {
  if (graph.ops[end.value].block == join) return end;
  // The shared consumer is beyond the next selection. This join has been
  // consumed completely; its prefix marker uses its own operation order.
  const auto& block = graph.blocks[join.value];
  if (!block.op_count) return {};
  return OpId{block.first_op.value + block.op_count - 1};
}
struct ObjectRange {
  std::size_t first_object = 0, object_count = 0, first_field = 0, field_count = 0;
};
struct SelectionIndex {
  std::vector<std::optional<std::size_t>> headers, objects;
  std::vector<SelectionConsumer> consumers;
  std::vector<std::optional<OpId>> fields, expressions, discarded_prefix_parents;
  std::vector<std::optional<std::size_t>> continuations;
  std::vector<std::uint8_t> scoped_continuations;
  std::vector<std::uint8_t> construction_consumers;
  std::vector<std::optional<OpId>> selection_fields;
  std::vector<std::optional<OpId>> first_selections;
  std::vector<std::optional<UseId>> object_consumers;
  std::vector<std::optional<OpId>> object_roots;
  std::vector<std::optional<OpId>> logical_object_consumers;
  std::vector<ObjectRange> groups;
  std::vector<OpId> group_objects, group_fields;
  std::vector<std::uint8_t> array_allocations;
  std::vector<std::optional<UseId>> array_inputs;
  std::vector<const SelectionRegion*> array_selections;
  struct ArrayRegion {
    const ArrayInitialization* starts = nullptr;
    std::size_t members = 0;
  };
  std::vector<ArrayRegion> array_regions;
  struct ArrayPrefix {
    const SelectionRegion* predecessor = nullptr;
    bool ambiguous = false;
  };
  // Reverse only checked logical continuations. Allocate on the first match,
  // using selection ordinals rather than allocating again per operation.
  std::vector<ArrayPrefix> array_prefixes;
  const ArrayPrefix* ArrayPredecessor(const SelectionRegion& region,
      std::span<const SelectionRegion> regions, const SelectionCorridors& corridors,
      WorkBlockId allocation) const {
    if (array_prefixes.empty()) return nullptr;
    const auto& prefix = array_prefixes[&region - regions.data()];
    // A completed selection available before the allocation can retain its
    // own expression. Moving it into the literal could cross its first spread.
    if (prefix.predecessor && !consumers[prefix.predecessor->branch.value].keep &&
        corridors.Follows(prefix.predecessor->join, allocation)) return nullptr;
    return &prefix;
  }
  std::optional<LiteralEventView> literal_events;
  bool ArrayInput(OpId owner, UseId use) const {
    return !array_inputs.empty() && array_inputs[owner.value] == use;
  }
  bool IsScopedContinuation(OpId branch) const {
    return !scoped_continuations.empty() && scoped_continuations[branch.value];
  }
  bool RequiresConstruction(OpId branch) const {
    return !construction_consumers.empty() && construction_consumers[branch.value];
  }
  std::optional<OpId> LogicalObjectConsumer(OpId allocation) const {
    return logical_object_consumers.empty() ? std::nullopt : logical_object_consumers[allocation.value];
  }
};
}  // namespace

CanonicalUses::CanonicalUses(const analysis::ValueProgram& graph, const EvaluationPlan& plan, TreeCheckBudget& budget) {
  using namespace analysis;
  budget.Array(heads, graph.values.size()); budget.Array(next, graph.uses.size());
  // Checked identity transports are not observations. Index their eventual
  // users at the common alias root, so copies cannot hide an early escape or
  // invent an extra consumer. Each live occurrence is indexed once.
  for (std::size_t i = 0; i < graph.uses.size(); ++i) {
    budget.Step(); const auto& use = graph.uses[i];
    if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use)) continue;
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (owner && (plan.operations[owner->value].kind == EvaluationKind::kAlias ||
        plan.operations[owner->value].kind == EvaluationKind::kElidedPure)) continue;
    const auto operand = ResolveEvaluationOperand(plan, use.operand);
    const auto* value = std::get_if<ValueId>(&operand); if (!value) continue;
    next[i] = heads[value->value]; heads[value->value] = UseId{static_cast<std::uint32_t>(i)};
  }
}

// A pending cross-region value still has its original single use. Index
// these eager ancestors once so a run of sibling selections can be offered
// to the interval proof even when an intermediate operand is still saved.
std::vector<analysis::OpId> ScopedExpressionRoots(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, TreeCheckBudget& budget, std::span<std::optional<analysis::UseId>> observations,
    const CanonicalUses* admitted_uses) {
  using namespace analysis;
  Require(observations.empty() || observations.size() == graph.values.size());
  std::vector<OpId> roots;
  budget.Array(roots, graph.ops.size());
  const auto retained = budget.ActiveBytes();
  {
    std::optional<CanonicalUses> local;
    const auto& uses = admitted_uses ? *admitted_uses : local.emplace(graph, plan, budget);
    for (std::size_t i = 0; i < observations.size(); ++i) {
      budget.Step();
      const auto use = uses.heads[i];
      observations[i] = use && !uses.next[use->value] ? use : std::nullopt;
    }
    std::vector<std::optional<OpId>> parents;
    std::vector<std::uint8_t> visited;
    std::vector<OpId> path;
    budget.Array(parents, graph.ops.size()); budget.Array(visited, graph.ops.size()); budget.Array(path, graph.ops.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step();
      const auto placement = BeforeLogicalFusion(graph, plan, i);
      auto use = placement.kind == EvaluationKind::kInline ? placement.consumer : std::nullopt;
      if (!use && placement.kind == EvaluationKind::kRoot &&
          placement.temporary == TemporaryReason::kCrossRegionValue && graph.ops[i].result) {
        use = uses.heads[ResolveEvaluationValue(plan, *graph.ops[i].result).value];
        if (use && uses.next[use->value]) use.reset();
      }
      if (!use) continue;
      const auto& occurrence = graph.uses[use->value];
      const auto* owner = std::get_if<OpId>(&occurrence.owner);
      if (!owner || occurrence.role == OperandRole::kReceiver) continue;
      const auto& op = graph.ops[owner->value];
      const auto shape = DescribeEvaluation(op.operation);
      if (shape && !shape->NeedsSnapshot(plan, *owner, occurrence.role) &&
          !PredicateSnapshot(graph, op, occurrence.operand)) parents[i] = *owner;
    }
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step();
      auto at = OpId{static_cast<std::uint32_t>(i)};
      std::size_t length = 0;
      while (!visited[at.value]) {
        budget.Step(); visited[at.value] = 1; roots[at.value] = at; path[length++] = at;
        if (!parents[at.value]) break;
        at = *parents[at.value];
      }
      const auto root = roots[at.value];
      while (length) { budget.Step(); roots[path[--length].value] = root; }
    }
  }
  budget.Release(budget.ActiveBytes() - retained);
  return roots;
}

namespace {
bool PrivateObjectUse(const ValueProgram& graph, const SelectionIndex& index,
    std::span<const std::optional<OpId>> member_owners, OpId allocation, UseId id, OpId owner) {
  return (index.fields[owner.value] == allocation && id == graph.ops[owner.value].first_use) ||
      IsPrivateMemberReceiverUse(member_owners, owner, allocation, graph.uses[id.value].role);
}
std::optional<UseId> ObjectConsumer(const ValueProgram& graph, const EvaluationPlan& plan, const ObjectInit& object,
    const LiteralPlan& literals, const SelectionIndex& index, const CanonicalUses& uses,
    std::span<const std::optional<OpId>> member_owners, TreeCheckBudget& budget) {
  if (!object.count) return {};
  const auto last = literals.definitions[object.first + object.count - 1];
  std::optional<UseId> external;
  for (auto at = uses.heads[graph.ops[object.allocation.value].result->value];
       at; at = uses.next[at->value]) {
    budget.Step(); const auto& use = graph.uses[at->value];
    if (use.life != ValueLife::kLive) continue;
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (owner && PrivateObjectUse(graph, index, member_owners, object.allocation, *at, *owner)) continue;
    // The member lookup owns the aggregate's evaluation. Its matching VM
    // receiver belongs to the same source occurrence; other uses still escape.
    if (IsMemberReceiver(graph, plan, use)) continue;
    if (external) return {};
    if (!owner) {
      const auto* phi=std::get_if<ValueId>(&use.owner);
      const auto* edge=use.incoming?std::get_if<EdgeId>(&*use.incoming):nullptr;
      const auto* definition=phi?std::get_if<PhiDefinition>(&graph.values[phi->value].origin):nullptr;
      if(!definition || !edge || use.role!=OperandRole::kPhiInput ||
          graph.edges[edge->value].target!=definition->block) return {};
      external=*at; continue;
    }
    if (*owner <= last) return {};
    const auto shape = DescribeEvaluation(graph.ops[owner->value].operation);
    // An array step exposes its eager value through the checked construction
    // operand, including spreads that have no standalone evaluation shape.
    if (!ArrayReferenceOperand(graph, plan, *at) &&
        (!shape || shape->NeedsSnapshot(use.role) || use.role == OperandRole::kReceiver ||
         PredicateSnapshot(graph, graph.ops[owner->value], use.operand))) return {};
    external = *at;
  }
  return external;
}
template <typename T> void AppendScratch(std::vector<T>& values, T value, TreeCheckBudget& budget);

// A literal can be evaluated once as the left operand of a native logical
// expression. Count the checked pure tests and the exact keep edge together.
// The construction and every intervening effect still belong to one Domain.
bool ObservesLogicalObject(const ValueProgram& graph, const SelectionIndex& index,
    const CanonicalUses& uses, std::span<const std::optional<OpId>> member_owners,
    OpId allocation, const SelectionRegion& region, std::span<const OpId> tests,
    TreeCheckBudget& budget) {
  const auto& logical = *region.logical;
  const auto keep = logical.keep_consequent ? region.keep_input : region.evaluate_input;
  if (!keep) return false;
  bool saw_input = false, saw_keep = false;
  for (auto at = uses.heads[logical.value.value]; at; at = uses.next[at->value]) {
    budget.Step();
    const auto& use = graph.uses[at->value];
    if (const auto* owner = std::get_if<OpId>(&use.owner)) {
      if (PrivateObjectUse(graph, index, member_owners, allocation, *at, *owner)) continue;
      if (!std::binary_search(tests.begin(), tests.end(), *owner, [&](OpId left, OpId right) {
            budget.Step();
            return left < right;
          })) return false;
      saw_input |= *at == logical.input;
    } else {
      const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
      if (saw_keep || use.owner != decltype(use.owner){region.merged} || !edge || *edge != *keep ||
          use.role != OperandRole::kPhiInput || use.purpose != ReadPurpose::kOperand) return false;
      saw_keep = true;
    }
  }
  return saw_input && saw_keep;
}

void IndexLogicalObjectConsumers(const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const SelectionRegion> regions, const CanonicalUses& uses,
    std::span<const std::optional<OpId>> member_owners, std::span<std::size_t> candidates,
    SelectionIndex& index, TreeCheckBudget& budget) {
  const auto ambiguous = regions.size() + 1;
  bool initialized = false;
  for (std::size_t i = 0; i < regions.size(); ++i) {
    budget.Step();
    const auto& region = regions[i];
    if (!region.logical || region.parent || !region.complete_phi ||
        region.logical->shared_owner || region.logical->shared_right) continue;
    const auto* result = std::get_if<OpResult>(&graph.values[region.logical->value.value].origin);
    if (!result || !index.objects[result->op.value] || index.object_consumers[result->op.value] ||
        !plan.literals->objects[*index.objects[result->op.value]].count) continue;
    if (!initialized) {
      budget.Step(candidates.size());
      std::ranges::fill(candidates, 0);
      initialized = true;
    }
    // Competing placements cannot both consume one original construction.
    auto& candidate = candidates[result->op.value];
    candidate = candidate ? ambiguous : i + 1;
  }
  if (!initialized) return;
  std::size_t scratch_bytes = 0;
  {
    std::vector<OpId> tests;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
      budget.Step();
      if (!candidates[i] || candidates[i] == ambiguous) continue;
      const auto& region = regions[candidates[i] - 1];
      const OpId allocation{static_cast<std::uint32_t>(i)};
      tests.clear();
      for (const auto test : region.logical->truths) {
        budget.Step();
        AppendScratch(tests, test, budget);
      }
      budget.Step(tests.size() * std::bit_width(tests.size()));
      std::ranges::sort(tests);
      if (!ObservesLogicalObject(graph, index, uses, member_owners, allocation, region, tests, budget)) continue;
      if (index.logical_object_consumers.empty())
        budget.Array(index.logical_object_consumers, graph.ops.size());
      index.logical_object_consumers[i] = region.branch;
      index.object_consumers[i] = region.logical->input;
    }
    scratch_bytes = tests.capacity() * sizeof(OpId);
  }
  budget.Release(scratch_bytes);
}

void IndexObjectGroups(const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const SelectionRegion> regions, const SelectionCorridors& corridors,
    SelectionIndex& index, TreeCheckBudget& budget, ConstructionArmDiscovery constructions) {
  if (!plan.literals) return;
  const CanonicalUses uses(graph, plan, budget);
  // A nested allocation can complete at the parent's stored RHS even when
  // the parent began in a separate control domain. Merge only along the
  // intervals that a native construction can visit: linear CFG edges and
  // complete selections with an eager consumer. This is candidate ancestry.
  // Domain still proves the original effects, dependencies and placements.
  auto previous = std::vector<std::optional<WorkBlockId>>{};
  std::vector<std::optional<WorkBlockId>> domains;
  std::vector<WorkBlockId> path;
  budget.Array(previous, graph.blocks.size());
  budget.Array(domains, graph.blocks.size());
  budget.Array(path, graph.blocks.size());
  budget.Step(previous.size());
  std::copy(corridors.previous.begin(), corridors.previous.end(), previous.begin());
  for (const auto& region : regions) {
    budget.Step();
    if (region.parent || !region.complete_phi || !index.consumers[region.branch.value].InlineUse()) continue;
    // A newly discoverable selection cannot join two construction domains
    // during verification. Only a published selection may bridge its CFG
    // arms, and the verifier still checks that selection and its interval.
    if (constructions == ConstructionArmDiscovery::kPublished &&
        plan.logical_values[region.merged.value] != region.branch) continue;
    previous[region.join.value] = region.header;
  }
  for (std::size_t i = 0; i < domains.size(); ++i) {
    budget.Step();
    auto block = WorkBlockId{static_cast<std::uint32_t>(i)};
    std::size_t count = 0;
    while (!domains[block.value]) {
      budget.Step();
      domains[block.value] = block;
      path[count++] = block;
      if (!previous[block.value]) break;
      block = *previous[block.value];
    }
    const auto root = *domains[block.value];
    while (count) {
      budget.Step();
      domains[path[--count].value] = root;
    }
  }
  budget.Array(index.object_consumers, graph.ops.size()); budget.Array(index.object_roots, graph.ops.size());
  budget.Array(index.groups, graph.ops.size());
  budget.Array(index.group_objects, plan.literals->objects.size());
  budget.Array(index.group_fields, plan.literals->definitions.size());
  // Parent allocations precede child allocations. Resolve each ownership edge
  // once, rather than walking every child's ancestor chain. The edge must be
  // the parent's actual stored RHS. A staged array can close at its own final
  // definition even if there is no single consumer of the finished value.
  const auto member_owners = EvaluationMemberOwners(plan);
  const auto published_construction = [&](OpId allocation) {
    return constructions == ConstructionArmDiscovery::kPublished &&
        !plan.logical_objects.empty() && plan.logical_objects[allocation.value] &&
        !RetainedLiteralAllocation(plan, allocation);
  };
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step(); if (!index.objects[i]) continue;
    const auto& object = plan.literals->objects[*index.objects[i]];
    const auto use = ObjectConsumer(graph, plan, object, *plan.literals, index, uses, member_owners, budget);
    index.object_consumers[i] = use; index.object_roots[i] = object.allocation;
    if (use) {
      const auto& occurrence = graph.uses[use->value]; const auto* owner = std::get_if<OpId>(&occurrence.owner);
      const auto parent = owner ? index.fields[owner->value] : std::nullopt;
      // Publishing a selection can connect two previously separate
      // corridors. Replay a sealed child inside the parent only when the
      // published child actually belongs to that native operand.
      if (parent && parent->value < i && occurrence.role == OperandRole::kStoredValue &&
          (!published_construction(object.allocation) ||
           (published_construction(*parent) && plan.operations[i].consumer == use)) &&
          (index.object_consumers[parent->value] ||
           plan.literals->objects[*index.objects[parent->value]].indexed_first) &&
          domains[graph.ops[parent->value].block.value] == domains[graph.ops[i].block.value])
        index.object_roots[i] = index.object_roots[parent->value];
    }
    auto& group = index.groups[index.object_roots[i]->value];
    ++group.object_count; group.field_count += object.count;
  }
  std::size_t objects = 0, fields = 0;
  std::vector<std::size_t> next; budget.Array(next, graph.ops.size());
  for (std::size_t i = 0; i < index.groups.size(); ++i) {
    budget.Step(); auto& group = index.groups[i];
    group.first_object = objects; group.first_field = fields;
    next[i] = objects; objects += group.object_count; fields += group.field_count;
  }
  Require(objects <= index.group_objects.size() && fields <= index.group_fields.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step(); if (index.object_roots[i])
      index.group_objects[next[index.object_roots[i]->value]++] = OpId{static_cast<std::uint32_t>(i)};
  }
  for (std::size_t i = 0; i < index.groups.size(); ++i) { budget.Step(); next[i] = index.groups[i].first_field; }
  // One operation-order pass merges every group's definitions, including
  // interleaved child and parent fields. No per-root sort or descendant scan.
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step(); if (index.fields[i])
      index.group_fields[next[index.object_roots[index.fields[i]->value]->value]++] = OpId{static_cast<std::uint32_t>(i)};
  }
  // The group cursors are finished. Reuse that storage for candidate lookup.
  IndexLogicalObjectConsumers(graph, plan, regions, uses, member_owners, next, index, budget);
}
bool KeepsSelection(const ValueProgram& graph, const SelectionConsumer& consumer, ValueId merged) {
  if (!consumer.keep) return false;
  const auto* owner = std::get_if<ValueId>(&graph.uses[consumer.keep->value].owner);
  return owner && *owner == merged;
}
SelectionIndex IndexSelections(const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const SelectionRegion> regions, TreeCheckBudget& budget, const SelectionCorridors& corridors,
    std::span<const JointSelectionUse> joints = {}, ConstructionArmDiscovery constructions = ConstructionArmDiscovery::kCandidates) {
  SelectionIndex index;
  budget.Array(index.headers, graph.blocks.size()); budget.Array(index.objects, graph.ops.size());
  budget.Array(index.consumers, graph.ops.size()); budget.Array(index.fields, graph.ops.size());
  budget.Array(index.expressions, graph.ops.size());
  budget.Array(index.first_selections, graph.ops.size());
  budget.Array(index.continuations, graph.ops.size());
  budget.Array(index.selection_fields, graph.ops.size());
  for (std::size_t i = 0; i < regions.size(); ++i) {
    budget.Step(); const auto& region = regions[i];
    if (region.parent || !region.complete_phi) continue;
    Require(!index.headers[region.header.value]); index.headers[region.header.value] = i;
  }
  bool staged_objects = false;
  if (plan.literals) for (std::size_t i = 0; i < plan.literals->objects.size(); ++i) {
    budget.Step(); const auto& object = plan.literals->objects[i];
    if (object.form != LiteralForm::kStatements || ArrayOwnsStagedObject(*plan.literals, object)) continue;
    staged_objects = true;
    index.objects[object.allocation.value] = i;
    for (std::uint32_t j = 0; j < object.count; ++j) {
      budget.Step(); index.fields[plan.literals->definitions[object.first + j].value] = object.allocation;
    }
  }
  std::vector<WorkBlockId> terminals;
  if(!joints.empty()) {
  // Empty sole-entry corridors preserve the occurrence and execution count;
  // block splitting must not manufacture a materialization boundary.
  std::vector<std::optional<WorkBlockId>> next_header; std::vector<WorkBlockId> header_path;
  std::vector<std::uint8_t> header_state;
  budget.Array(terminals,graph.blocks.size());
  budget.Array(next_header,graph.blocks.size());budget.Array(header_path,graph.blocks.size());budget.Array(header_state,graph.blocks.size());
  std::vector<std::size_t> incoming;budget.Array(incoming,graph.blocks.size());
  for(const auto& edge:graph.edges){budget.Step();++incoming[edge.target.value];}
  for(std::size_t b=0;b<graph.blocks.size();++b) {
    budget.Step();const auto& block=graph.blocks[b];if(index.headers[b] || block.edge_count!=1)continue;
    const auto& edge=graph.edges[block.first_edge.value];if(incoming[edge.target.value]!=1)continue;
    bool empty=true;for(std::uint32_t j=0;j<block.op_count;++j){budget.Step();const auto id=block.first_op.value+j;const auto& op=graph.ops[id];
      if(op.life==ValueLife::kLive && plan.operations[id].kind!=EvaluationKind::kAlias && plan.operations[id].kind!=EvaluationKind::kElidedPure &&
          !std::holds_alternative<ValueJump>(op.operation))empty=false;}
    if(empty)next_header[b]=edge.target;
  }
  for(std::size_t b=0;b<graph.blocks.size();++b) {
    budget.Step();if(header_state[b]==2)continue;WorkBlockId at{static_cast<std::uint32_t>(b)};std::size_t count=0;
    while(!header_state[at.value]){budget.Step();header_state[at.value]=1;header_path[count++]=at;if(!next_header[at.value])break;at=*next_header[at.value];}
    const auto header=(!next_header[at.value] || header_state[at.value]==2)?index.headers[at.value]:std::nullopt;
    const auto terminal=header_state[at.value]==2?terminals[at.value]:at;
    while(count){budget.Step();const auto id=header_path[--count];index.headers[id.value]=header;terminals[id.value]=terminal;header_state[id.value]=2;}
  }
  }
  const ReferenceArguments references(graph, plan, budget, {}, ReferenceArgumentCalls::kUnplaced, regions);
  std::vector<std::uint8_t> array_calls;
  if (const auto* arrays = ArrayInitializations(plan); arrays && !regions.empty()) {
    budget.Array(index.array_inputs, graph.ops.size());
    budget.Array(index.array_allocations, graph.ops.size());
    if (HasArraySelections(plan)) {
      budget.Array(index.array_selections, graph.uses.size());
      budget.Array(index.array_regions, graph.ops.size());
      index.literal_events = BuildLiteralEventView(graph, plan, budget);
      for (const auto& event : index.literal_events->events) {
        budget.Step();
        if (event) ++index.array_regions[event->allocation.value].members;
      }
    }
    for (const auto& array : arrays->arrays) {
      budget.Step();
      index.array_allocations[array.allocation.value] = 1;
      const auto owner = references.arguments[array.allocation.value];
      if (owner && owner != ReferenceArguments::kUnowned) {
        if (array_calls.empty()) budget.Array(array_calls, graph.ops.size());
        array_calls[owner - 1] = 1;
      }
    }
    for (const auto& step : arrays->steps) {
      budget.Step();
      index.array_inputs[step.operation.value] = step.value;
    }
  }
  for (const auto& region : regions) {
    budget.Step(); if (region.parent || !region.complete_phi) continue;
    const auto next = index.headers[region.join.value];
    const auto* logical_left = next && ((!regions[*next].consequent && regions[*next].left == region.merged) ||
        (regions[*next].logical && regions[*next].logical->value == region.merged && !regions[*next].logical->shared_owner)) ? &regions[*next] : nullptr;
    index.consumers[region.branch.value] = FindSelectionConsumer(graph, region, budget, logical_left, &corridors, &plan, &references);
    auto& consumer=index.consumers[region.branch.value];
    // Two selected operands of one array element can reach their sole reader
    // after different joins. The array plan names each original occurrence;
    // admit it only as a candidate for replay of the complete array interval.
    if (consumer.reason == SelectionExitReason::kCrossBlock && consumer.witness &&
        SelectedArrayInput(plan, *consumer.witness) == region.merged &&
        ReferenceArguments::SoleUse(graph, region.merged, budget) == &graph.uses[consumer.witness->value])
      consumer = {SelectionExitKind::kUnique, SelectionExitReason::kNone, consumer.witness, {}, {}, {}};
    const auto rejected_input = consumer.reason == SelectionExitReason::kProtocolRole ||
        consumer.reason == SelectionExitReason::kCrossBlock ? consumer.witness : std::nullopt;
    const auto array_input = consumer.use ? consumer.use : rejected_input;
    if (array_input && !index.array_inputs.empty()) {
      const auto& use = graph.uses[array_input->value];
      if (const auto* owner = std::get_if<OpId>(&use.owner);
          owner && index.ArrayInput(*owner, *array_input) && !SelectedArrayInput(plan, *array_input) &&
          references.ArgumentCall(use) &&
          ReferenceArguments::SoleUse(graph, region.merged, budget) == &use) {
        consumer = {SelectionExitKind::kUnique, SelectionExitReason::kNone, array_input, {}, {}, {}};
        consumer.reference_only = true;
        if (!index.literal_events) index.literal_events = BuildLiteralEventView(graph, plan, budget);
      }
    }
    if(consumer.reason==SelectionExitReason::kCrossBlock && consumer.witness && !consumer.use) {
      const auto& use=graph.uses[consumer.witness->value];
      const auto* owner=std::get_if<OpId>(&use.owner);
      // Any occurrence in an unmet Reference's argument tree, evaluated after
      // that callee read; the route's interval proof decides the rest.
      const auto call=owner ? references.ArgumentCall(use) : std::nullopt;
      const auto read=call ? MemberProperty(graph,plan,*call) : std::nullopt;
      if(read && *read<region.branch) {
        std::size_t count=0;for(auto at=graph.values[region.merged.value].first_use;at;at=graph.uses[at->value].next){budget.Step();if(graph.uses[at->value].life==ValueLife::kLive)++count;}
        const auto shape=DescribeEvaluation(graph.ops[owner->value].operation);
        if(count==1 &&
            shape && !shape->NeedsSnapshot(plan, *owner, use.role) && !PredicateSnapshot(graph,graph.ops[owner->value],use.operand)) {
          consumer={SelectionExitKind::kUnique,SelectionExitReason::kNone,consumer.witness,{},{},{}};
          consumer.reference_only=true;
        }
      }
    }
    if (consumer.reason == SelectionExitReason::kCrossBlock && consumer.witness && !consumer.use) {
      const auto& use = graph.uses[consumer.witness->value];
      const auto* owner = std::get_if<OpId>(&use.owner);
      // A selected field key can stay live across a later selected value.
      // This proposes the original operand only. The complete construction
      // domain must own both selections and the effects between them.
      if (owner && index.fields[owner->value] &&
          IsComputedDataDefinition(graph.ops[owner->value].operation) &&
          (use.role == OperandRole::kKey || use.role == OperandRole::kStoredValue) &&
          ReferenceArguments::SoleUse(graph, region.merged, budget) == &use) {
        const auto& definition = graph.ops[owner->value];
        const auto shape = DescribeEvaluation(definition.operation);
        if (shape && !shape->NeedsSnapshot(plan, *owner, use.role) &&
            !PredicateSnapshot(graph, definition, use.operand)) {
          if (index.construction_consumers.empty()) budget.Array(index.construction_consumers, graph.ops.size());
          index.construction_consumers[region.branch.value] = 1;
          consumer = {SelectionExitKind::kUnique, SelectionExitReason::kNone, consumer.witness, {}, {}, {}};
        }
      }
    }
    if(!joints.empty() && consumer.reason==SelectionExitReason::kCrossBlock && consumer.witness && !consumer.use) {
      const auto owner=std::get<OpId>(graph.uses[consumer.witness->value].owner);
      if(terminals[region.join.value]==graph.ops[owner.value].block) {
        // Recount all observations; a witness alone does not prove uniqueness.
        std::size_t count=0;for(auto at=graph.values[region.merged.value].first_use;at;at=graph.uses[at->value].next){budget.Step();if(graph.uses[at->value].life==ValueLife::kLive)++count;}
        const auto shape=DescribeEvaluation(graph.ops[owner.value].operation);const auto& use=graph.uses[consumer.witness->value];
        if(count==1 && shape && !shape->NeedsSnapshot(plan, owner, use.role) && use.role!=OperandRole::kReceiver && !PredicateSnapshot(graph,graph.ops[owner.value],use.operand))
          consumer={SelectionExitKind::kUnique,SelectionExitReason::kNone,consumer.witness,{},{},{}};
      }
    }
    if (const auto input = consumer.InlineUse(); input && SelectedArrayInput(plan, *input) == region.merged)
      index.array_selections[input->value] = &region;
    // The selected operand can be inside a nested operation (such as the
    // base of a member call) feeding a spread. Index the enclosing argument's
    // construction events once, even when no selection feeds a step directly.
    if (!index.literal_events && !array_calls.empty()) {
      const auto input = consumer.InlineUse();
      const auto call = input ? references.ArgumentCall(graph.uses[input->value]) : std::nullopt;
      if (call && array_calls[call->value]) index.literal_events = BuildLiteralEventView(graph, plan, budget);
    }
  }
  // Reverse value order propagates field ownership through existing local
  // inline trees and pinned key/value roots. The field reads a projected
  // assignment's result from the write, just as the interval replay does.
  for (std::size_t i = graph.ops.size(); i-- > 0;) {
    budget.Step(); const auto& op = graph.ops[i];
    if (index.fields[i]) index.expressions[i] = OpId{static_cast<std::uint32_t>(i)};
    if (!index.expressions[i]) continue;
    for (std::uint32_t j = 0; j < op.use_count; ++j) {
      budget.Step(); const UseId use{op.first_use.value + j};
      if (index.fields[i] && graph.uses[use.value].role != OperandRole::kStoredValue &&
          graph.uses[use.value].role != OperandRole::kKey) continue;
      const auto producer = EvaluationProducer(graph, plan, use);
      if (!producer || producer->value >= i || graph.ops[producer->value].block != op.block) continue;
      const auto placement = BeforeLogicalFusion(graph, plan, producer->value);
      const bool root = index.fields[i] && placement.kind == EvaluationKind::kRoot &&
          placement.temporary == TemporaryReason::kEffectSnapshot;
      const bool owned = placement.kind == EvaluationKind::kInline && placement.consumer == use;
      if (root || owned) {
        if (index.expressions[producer->value]) {
          auto evidence = EvaluationAt(graph, plan, *producer, EvaluationObligation::kProducerOwnership);
          evidence.expected_consumer = use; evidence.expected_owner = OperationLocation(graph, {static_cast<std::uint32_t>(i)});
          throw EvaluationFailure{EvaluationError::kOwnership, evidence};
        }
        index.expressions[producer->value] = index.expressions[i];
      }
    }
  }
  if(!joints.empty()) {
  // Joint discovery is not a generic phi-use exemption. The later region's
  // independently derived truth projection must own every predicate and the
  // exact unchanged keep edge, beginning at this selection's original join.
  std::vector<std::optional<std::size_t>> joint_headers; budget.Array(joint_headers, graph.blocks.size());
  for(std::size_t i=0;i<regions.size();++i) {budget.Step(); joint_headers[regions[i].header.value]=i;}
  std::vector<std::optional<std::size_t>> joint_values; budget.Array(joint_values, graph.values.size());
  for (std::size_t i=0;i<joints.size();++i) {budget.Step();joint_values[joints[i].value.value]=i;}
  std::vector<std::optional<OpId>> truth_owners;budget.Array(truth_owners,graph.ops.size());
  for(const auto& region:regions) if(region.logical) for(const auto op:region.logical->truths) {
    budget.Step();truth_owners[op.value]=region.logical->shared_owner.value_or(region.branch);
  }
  const auto native_field_scope = [&](OpId branch) {
    const auto use = index.consumers[branch.value].InlineUse();
    if (!use) return false;
    const auto* operand = std::get_if<OpId>(&graph.uses[use->value].owner);
    const auto field = operand ? index.expressions[operand->value] : std::nullopt;
    if (!field || !IsComputedDataDefinition(graph.ops[field->value].operation)) return false;
    const auto allocation = index.fields[field->value];
    return allocation && plan.literals->objects[*index.objects[allocation->value]].requires_native;
  };
  for (const auto& region:regions) {
    budget.Step();if(region.parent || !region.complete_phi || !joint_values[region.merged.value])continue;
    const auto& proof=joints[*joint_values[region.merged.value]];
    auto& consumer = index.consumers[region.branch.value];
    if(proof.snapshot) {
      // The save happens where the join first looks at the value; every other
      // occurrence is dominated by it and reads the saved symbol.
      const auto owner=std::get<OpId>(graph.uses[proof.keep.value].owner);
      if(corridors.Follows(region.join, graph.ops[owner.value].block)) {
        consumer={SelectionExitKind::kPredicateKeep,SelectionExitReason::kNone,proof.keep,{},proof.keep,{}};
        consumer.saves_value = true;
      }
      continue;
    }
    const auto& keep=graph.uses[proof.keep.value];
    const auto* edge=keep.incoming?std::get_if<EdgeId>(&*keep.incoming):nullptr;
    const auto next=joint_headers[terminals[region.join.value].value];
    if (!next || !edge) continue;
    const auto& later=regions[*next];
    if (keep.owner != decltype(keep.owner){later.merged}) continue;
    const auto& departure = graph.edges[edge->value];
    const bool scoped = region.prefix_parent && later.parent == region.prefix_parent &&
        departure.target == later.join && native_field_scope(*region.prefix_parent);
    // A child of the enclosing expression does not publish its phi as a
    // separate local route. Save the prefix at its first test in the same
    // arm. The shared-phi and tree proofs still cover the actual keep edge.
    if (!scoped && later.logical && later.logical->value == region.merged) {
      const auto incoming=later.logical->shared_keep
          ? std::optional{std::get<EdgeId>(*graph.uses[later.logical->shared_keep->value].incoming)}
          : later.logical->keep_consequent?later.keep_input:later.evaluate_input;
      if (!incoming || *incoming != *edge) continue;
      bool covered=true;
      for(const auto use:proof.predicates) {
        budget.Step();const auto owner=std::get<OpId>(graph.uses[use.value].owner);
        if(truth_owners[owner.value]!=later.branch)covered=false;
      }
      if(!covered || !std::binary_search(proof.predicates.begin(),proof.predicates.end(),later.logical->input))continue;
      consumer={SelectionExitKind::kPredicateKeep,SelectionExitReason::kNone,later.logical->input,{},proof.keep,*edge};
      continue;
    }
    // A joint keep can also occur in an explicit conditional whose tests
    // cannot be folded, for example because a later test executes effects.
    // Put the save at the first observation on the original join corridor.
    // Its unique continuation makes all later uses read that saved value.
    // The conditional can supply part of an enclosing phi; the original
    // scope keeps those other incoming values and no edge gets reassigned.
    if (!later.consequent) continue;
    std::optional<UseId> first_test;
    const auto position = [&](UseId use) {
      const auto& op = graph.ops[std::get<OpId>(graph.uses[use.value].owner).value];
      return std::tuple{corridors.position[op.block.value], op.order, use};
    };
    for (const auto use : proof.predicates) {
      budget.Step();
      const auto& test = graph.ops[std::get<OpId>(graph.uses[use.value].owner).value];
      if (!corridors.Follows(region.join, test.block) ||
          (departure.source != test.block && corridors.Follows(departure.source, test.block))) continue;
      if (!first_test || position(use) < position(*first_test)) first_test = use;
    }
    if (first_test) {
      consumer = {SelectionExitKind::kPredicateKeep, SelectionExitReason::kNone, first_test, {}, proof.keep,
          scoped ? std::optional{*edge} : std::nullopt};
      consumer.saves_value = true;
    }
  }
  }
  IndexObjectGroups(graph, plan, regions, corridors, index, budget, constructions);
  std::vector<OpId> expression_roots; budget.Array(expression_roots, graph.ops.size());
  for (std::size_t i = graph.ops.size(); i-- > 0;) {
    budget.Step(); expression_roots[i] = OpId{static_cast<std::uint32_t>(i)};
    const auto placement = BeforeLogicalFusion(graph, plan, i);
    if ((placement.kind != EvaluationKind::kInline && placement.kind != EvaluationKind::kLogicalLeft) || !placement.consumer) continue;
    const auto* owner = std::get_if<OpId>(&graph.uses[placement.consumer->value].owner);
    if (owner && owner->value > i && graph.ops[owner->value].block == graph.ops[i].block)
      expression_roots[i] = expression_roots[owner->value];
  }
  for (const auto& region : regions) {
    budget.Step(); const auto use = index.consumers[region.branch.value].InlineUse();
    const auto next = index.headers[region.join.value];
    if (!use || !next) continue;
    const auto owner = std::get<OpId>(graph.uses[use->value].owner);
    const auto& following = regions[*next];
    if (expression_roots[owner.value] != following.branch || following.branch <= region.branch) continue;
    index.continuations[region.branch.value] = next;
    const auto& exit = index.consumers[region.branch.value];
    // A saved value can supply the next selection at its checked first
    // observation, or have a proved keep edge into that selection. The array
    // domain still checks the full interval, including the saving expression.
    const bool saved_at_input = exit.saves_value && exit.keep == use;
    if (index.array_regions.empty() || SelectedArrayInput(plan, *use) ||
        (exit.keep && !saved_at_input && !KeepsSelection(graph, exit, following.merged))) continue;
    if (index.array_prefixes.empty()) budget.Array(index.array_prefixes, regions.size());
    auto& prefix = index.array_prefixes[*next];
    if (prefix.predecessor) prefix.ambiguous = true;
    else prefix.predecessor = &region;
  }
  if (!index.array_regions.empty()) {
    const auto& arrays = *ArrayInitializations(plan);
    for (const auto& array : arrays.arrays) {
      budget.Step();
      if (!array.selected_inputs) continue;
      const auto* first = index.array_selections[arrays.Selections(array).front().value];
      if (!first) continue;
      const auto allocation = graph.ops[array.allocation.value].block;
      while (const auto* prefix = index.ArrayPredecessor(*first, regions, corridors, allocation)) {
        if (!prefix->predecessor || prefix->ambiguous) break;
        budget.Step();
        first = prefix->predecessor;
      }
      index.array_regions[first->branch.value].starts = &array;
    }
  }
  std::size_t scoped_bytes = 0;
  {
    std::vector<OpId> scoped_roots;
    std::vector<std::optional<OpId>> published_fields;
    // An earlier sibling may have to cross a later sibling's branch before
    // its first eager observation. Reuse the exact operand witness only as
    // a proposal here. Domain checks the shared interval, not this lookup.
    const auto scoped_use = [&](const SelectionRegion& region) -> std::optional<UseId> {
      const auto& consumer = index.consumers[region.branch.value];
      if (const auto use = consumer.InlineUse()) return use;
      if (consumer.reason != SelectionExitReason::kCrossBlock || !consumer.witness) return {};
      const auto& use = graph.uses[consumer.witness->value];
      const auto* owner = std::get_if<OpId>(&use.owner);
      if (!owner || use.role == OperandRole::kReceiver ||
          ReferenceArguments::SoleUse(graph, region.merged, budget) != &use) return {};
      const auto& op = graph.ops[owner->value];
      const auto shape = DescribeEvaluation(op.operation);
      return shape && !shape->NeedsSnapshot(plan, *owner, use.role) &&
          !PredicateSnapshot(graph, op, use.operand) ? consumer.witness : std::nullopt;
    };
    const auto published = [&](const SelectionRegion& region) {
      return constructions == ConstructionArmDiscovery::kPublished && !plan.logical_values.empty() &&
          plan.logical_values[region.merged.value] == region.branch;
    };
    for (const auto& region : regions) {
      budget.Step();
      // A discovery-only enclosing selection may remain a statement at
      // publication. Its independently placed prefixes still need to replay
      // their common eager interval when an observation crosses a selection.
      const bool detached = !region.prefix_parent;
      if (detached && !published(region)) continue;
      const auto continuation = index.continuations[region.branch.value];
      const auto corridor = corridors.corridor[region.join.value];
      const auto end = corridor ? *corridors.tails[corridor->value] : region.join;
      const auto successor = index.headers[end.value];
      if (!successor || (continuation && continuation != successor) ||
          regions[*successor].prefix_parent != region.prefix_parent) continue;
      const auto& following = regions[*successor];
      if (detached && !published(following)) continue;
      const auto use = scoped_use(region);
      const auto later_use = scoped_use(following);
      if (!use || !later_use) continue;
      const auto owner = std::get<OpId>(graph.uses[use->value].owner);
      const auto later_owner = std::get<OpId>(graph.uses[later_use->value].owner);
      bool common_field = false;
      if (detached && corridors.Follows(region.join, graph.ops[owner.value].block)) {
        // Both observations must reach the same published field through
        // their actual operand owners. A retained result read by a later
        // field has its own completed expression and ends this ancestry.
        const auto field = index.expressions[later_owner.value];
        const auto allocation = field ? index.fields[field->value] : std::nullopt;
        if (!allocation || plan.logical_objects.empty() || !plan.logical_objects[allocation->value] ||
            RetainedLiteralAllocation(plan, *allocation) ||
            plan.operations[field->value].kind != EvaluationKind::kInitializer) continue;
        if (published_fields.empty())
          published_fields = IndexSelectionRoots(graph, plan, budget, PredicateCopies::kRetained,
              SelectionRoots::kPublishedInitializer);
        common_field = published_fields[owner.value] == field && published_fields[later_owner.value] == field;
        if (!common_field) continue;
      }
      // A proved predicate continuation can also belong to the same enclosing
      // arm. Keep that scope so a tested-and-kept value and its next selection
      // can seal together. Independent siblings instead need a common eager
      // root. Domain accounts for every selection and intervening event.
      if (!corridors.Follows(region.join, following.header)) continue;
      if (!continuation && !common_field && expression_roots[owner.value] != expression_roots[later_owner.value]) {
        if (scoped_roots.empty()) scoped_roots = ScopedExpressionRoots(graph, plan, budget);
        if (scoped_roots[owner.value] != scoped_roots[later_owner.value]) continue;
      }
      if (index.scoped_continuations.empty()) budget.Array(index.scoped_continuations, graph.ops.size());
      index.continuations[region.branch.value] = successor;
      index.scoped_continuations[region.branch.value] = 1;
      auto& consumer = index.consumers[region.branch.value];
      if (!consumer.InlineUse()) {
        consumer = {SelectionExitKind::kUnique, SelectionExitReason::kNone, use, {}, {}, {}};
        consumer.reference_only = true;
      }
    }
    scoped_bytes = scoped_roots.capacity() * sizeof(OpId) +
        published_fields.capacity() * sizeof(published_fields.front());
  }
  budget.Release(scoped_bytes);
  // Only the first selected field can start an object's route. Index this once
  // so ordinary prefix/suffix fields do not cause a whole-object retry at each
  // later selection. All selections of one RHS share the same field owner;
  // the complete domain proves their effects and execution order together.
  // Lowering an independently selected expression can expose a new field
  // candidate. Replay indexes only published selection ownership, then
  // rechecks the operands and original construction interval independently.
  const auto owns_field = [&](const SelectionRegion& region) {
    return constructions != ConstructionArmDiscovery::kPublished ||
        plan.logical_values[region.merged.value] == region.branch;
  };
  for (std::size_t i = 0; i < regions.size(); ++i) {
    budget.Step(); const auto& region = regions[i];
    const auto use = index.consumers[region.branch.value].InlineUse();
    if (!use || !owns_field(region)) continue;
    const auto owner = std::get<OpId>(graph.uses[use->value].owner);
    const auto field = index.expressions[owner.value];
    if (!field || !index.fields[field->value]) continue;
    index.selection_fields[region.branch.value] = field;
    // An early indexed definition has no standalone source statement if the
    // array is emitted at its final write. Fuse the selection only when the
    // whole construction owns that direct operand. Otherwise the original
    // phi stores its value before the later elements are evaluated.
    if (owner != *field || graph.uses[use->value].role != OperandRole::kStoredValue) continue;
    const auto allocation = *index.fields[field->value];
    const auto& literal = plan.literals->objects[*index.objects[allocation.value]];
    if (literal.indexed_first && owner != plan.literals->definitions[literal.first + literal.count - 1]) {
      if (index.construction_consumers.empty())
        budget.Array(index.construction_consumers, graph.ops.size());
      index.construction_consumers[region.branch.value] = 1;
    }
  }
  // A selected value can feed the next selector's predicate before the field
  // receives the final value. Propagate the field owner backwards once.
  std::vector<std::optional<OpId>> candidate_roots;
  for (std::size_t i = graph.ops.size(); i-- > 0;) {
    budget.Step();
    const auto header = index.headers[graph.ops[i].block.value];
    if (constructions == ConstructionArmDiscovery::kPublished &&
        (!header || regions[*header].branch.value != i || !owns_field(regions[*header]))) continue;
    if (!index.selection_fields[i] && index.continuations[i])
      index.selection_fields[i] = index.selection_fields[regions[*index.continuations[i]].branch.value];
    if (!index.selection_fields[i] && index.consumers[i].InlineUse() && plan.literals) {
      if (header && regions[*header].branch.value == i) {
        const auto following = index.headers[regions[*header].join.value];
        if (following && regions[*following].branch.value > i) {
          const auto branch = regions[*following].branch;
          if (const auto field = index.selection_fields[branch.value]) {
            // Follow the actual assignment occurrence of a saved predicate
            // operand. This adds a dependency to the complete literal proof,
            // without turning the snapshot into a movable standalone chain.
            if (candidate_roots.empty()) candidate_roots = IndexSelectionRoots(graph, plan, budget,
                PredicateCopies::kRetained, SelectionRoots::kCandidateExpression);
            const auto input = *index.consumers[i].InlineUse();
            const auto owner = std::get<OpId>(graph.uses[input.value].owner);
            if (candidate_roots[owner.value] == branch) index.selection_fields[i] = field;
          }
        }
      }
    }
    const auto field = index.selection_fields[i];
    if (!field) continue;
    const auto allocation = *index.fields[field->value];
    const OpId branch{static_cast<std::uint32_t>(i)};
    index.first_selections[allocation.value] = branch;
    index.first_selections[index.object_roots[allocation.value]->value] = branch;
  }
  budget.Release(candidate_roots.capacity() * sizeof(std::optional<OpId>));
  if (staged_objects && !regions.empty() && std::ranges::any_of(references.calls, [&](bool call) {
        budget.Step(); return call;
      })) {
    const auto discarded = [&](OpId id) {
      return NormalDiscardedExpression(graph.ops[id.value], BeforeLogicalFusion(graph, plan, id.value));
    };
    // A discarded expression can reach the next staged field directly or
    // through the discarded result of the selection terminating this corridor.
    // These links only propose an owner. The reference domain still consumes
    // and checks the entire event interval in its original order.
    for (const auto tail : corridors.tails) {
      budget.Step();
      std::optional<OpId> parent;
      if (tail && index.headers[tail->value]) {
        const auto& region = regions[*index.headers[tail->value]];
        if (const auto use = index.consumers[region.branch.value].InlineUse()) {
          const auto owner = std::get<OpId>(graph.uses[use->value].owner);
          const auto block = graph.ops[owner.value].block;
          if (discarded(owner) && corridors.Follows(region.join, block) &&
              corridors.corridor[block.value] != corridors.corridor[tail->value])
            parent = owner;
        }
      }
      for (auto at = tail; at; at = corridors.previous[at->value]) {
        budget.Step();
        const auto& block = graph.blocks[at->value];
        for (auto n = block.op_count; n != 0; --n) {
          budget.Step();
          const OpId id{block.first_op.value + n - 1};
          if (index.fields[id.value]) {
            parent = NormalLiteralPrefixField(graph.ops[id.value]) ? std::optional{id} : std::nullopt;
          } else if (parent && discarded(id)) {
            if (index.discarded_prefix_parents.empty()) budget.Array(index.discarded_prefix_parents, graph.ops.size());
            index.discarded_prefix_parents[id.value] = parent;
          }
        }
      }
    }
  }
  return index;
}
std::vector<std::size_t> SelectionOrder(const ValueProgram& graph, std::span<const SelectionRegion> regions,
    TreeCheckBudget& budget) {
  std::vector<std::optional<std::size_t>> branches;
  std::vector<std::size_t> order, roots, depths;
  budget.Array(branches, graph.ops.size()); budget.Array(order, regions.size());
  budget.Array(roots, regions.size()); budget.Array(depths, regions.size());
  for (std::size_t i = 0; i < regions.size(); ++i) { budget.Step(); branches[regions[i].branch.value] = i; order[i] = i; }
  // Resolve the containment forest once, then preserve
  // operation order between independent roots while preparing prefix values
  // before their containing decision. No whole-graph fixed-point rescans.
  enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
  std::vector<Visit> state;
  std::vector<std::size_t> path;
  budget.Array(state, regions.size()); budget.Array(path, regions.size());
  const auto parent = [&](std::size_t i) -> std::optional<std::size_t> {
    const auto branch = regions[i].prefix_parent ? regions[i].prefix_parent : regions[i].parent;
    if (!branch) return {};
    Require(branches[branch->value].has_value()); return branches[branch->value];
  };
  for (std::size_t i = 0; i < regions.size(); ++i) {
    budget.Step(); if (state[i] == Visit::kDone) continue;
    auto current = i; std::size_t count = 0;
    while (state[current] != Visit::kDone) {
      budget.Step(); Require(state[current] == Visit::kUnseen); state[current] = Visit::kActive; path[count++] = current;
      const auto next = parent(current);
      if (!next) { roots[current] = regions[current].branch.value; state[current] = Visit::kDone; --count; break; }
      current = *next;
    }
    while (count) {
      budget.Step(); const auto child = path[--count], p = *parent(child);
      roots[child] = roots[p]; depths[child] = depths[p] + 1; state[child] = Visit::kDone;
    }
  }
  std::sort(order.begin(), order.end(), [&](auto a, auto b) {
    budget.Step();
    if (roots[a] != roots[b]) return roots[a] < roots[b];
    if (depths[a] != depths[b]) return depths[a] > depths[b];
    return regions[a].branch < regions[b].branch;
  });
  return order;
}
// A literal route may start before a later field's contained dependencies.
// Schedule those prefixes before the entry, preserving independent field proof
// order. Only continuation chains are grouped. This is ordering, not admission:
// every attempted domain still checks readiness and the full effect interval.
std::vector<std::size_t> EvaluationOrder(const ValueProgram& graph,
    std::span<const SelectionRegion> regions, const SelectionIndex& index, TreeCheckBudget& budget,
    std::span<const std::optional<OpId>> published = {}) {
  auto order = SelectionOrder(graph, regions, budget);
  const auto retained = budget.ActiveBytes();
  {
    const auto count = regions.size();
    std::vector<std::optional<std::size_t>> branches;
    std::vector<std::size_t> groups, ranks, starts, cursor, members, incoming, outgoing, targets, queue, result;
    std::vector<std::uint8_t> emitted;
    budget.Array(branches, graph.ops.size()); budget.Array(groups, count); budget.Array(ranks, count);
    budget.Array(starts, count + 1); budget.Array(cursor, count); budget.Array(members, count);
    budget.Array(incoming, count); budget.Array(outgoing, count + 1);
    budget.Array(queue, count); queue.clear(); budget.Array(result, count); budget.Array(emitted, count);
    for (std::size_t i = 0; i < count; ++i) { budget.Step(); branches[regions[i].branch.value] = i; groups[i] = i; ranks[i] = 1; }
    const auto root_of = [&](std::size_t i) {
      while (groups[i] != i) { budget.Step(); groups[i] = groups[groups[i]]; i = groups[i]; }
      return i;
    };
    const auto join = [&](std::size_t a, std::size_t b) {
      budget.Step(); a = root_of(a); b = root_of(b); if (a == b) return;
      if (ranks[a] < ranks[b]) std::swap(a, b);
      groups[b] = a; ranks[a] += ranks[b];
    };
    for (std::size_t i = 0; i < count; ++i) {
      budget.Step();
      if (const auto next = index.continuations[regions[i].branch.value]) join(i, *next);
    }
    for (std::size_t i = 0; i < count; ++i) { budget.Step(); groups[i] = root_of(i); ++starts[groups[i] + 1]; ranks[i] = count; }
    for (std::size_t i = 0; i < count; ++i) {
      budget.Step(); starts[i + 1] += starts[i]; cursor[i] = starts[i];
    }
    for (std::size_t rank = 0; rank < count; ++rank) {
      budget.Step(); const auto i = order[rank], group = groups[i];
      members[cursor[group]++] = i; ranks[group] = std::min(ranks[group], rank);
    }
    std::vector<std::optional<std::size_t>> prior;
    budget.Array(prior, graph.ops.size());
    const auto literal_root = [&](std::size_t i) -> std::optional<OpId> {
      const auto field = index.selection_fields[regions[i].branch.value];
      const auto allocation = field ? index.fields[field->value] : std::nullopt;
      return allocation ? index.object_roots[allocation->value] : std::nullopt;
    };
    const auto edges = [&](const auto& add) {
      for (std::size_t i = 0; i < count; ++i) {
        budget.Step(); const auto& region = regions[i];
        // The earlier interval claims the join prefix before the later one
        // claims its header. Once a literal field stays in statement form,
        // its unpublished selections may disappear from the field order.
        if (!published.empty() && !region.parent && published[region.merged.value] == region.branch) {
          if (const auto next = index.headers[region.join.value]; next && groups[i] != groups[*next]) {
            const auto& following = regions[*next];
            if (following.header == region.join && published[following.merged.value] == following.branch)
              add(groups[i], groups[*next]);
          }
        }
        const auto branch = region.prefix_parent ? region.prefix_parent : region.parent;
        if (!branch) continue;
        Require(branches[branch->value].has_value()); const auto parent = *branches[branch->value];
        if (groups[i] != groups[parent]) add(groups[i], groups[parent]);
        const auto root = literal_root(parent);
        const auto first = root ? index.first_selections[root->value] : std::nullopt;
        if (first) {
          Require(branches[first->value].has_value()); const auto entry = groups[*branches[first->value]];
          if (groups[i] != entry && entry != groups[parent]) add(groups[i], entry);
        }
      }
      budget.Step(prior.size()); std::fill(prior.begin(), prior.end(), std::nullopt);
      // Keep field selections in their original proof order. They are not one
      // atomic group: a selected call argument between fields may need its own
      // interval before the later field can be attempted.
      for (const auto i : order) {
        budget.Step(); const auto root = literal_root(i); if (!root) continue;
        auto& previous = prior[root->value];
        if (previous && *previous != groups[i]) add(*previous, groups[i]);
        previous = groups[i];
      }
    };
    edges([&](std::size_t from, std::size_t to) { ++outgoing[from + 1]; ++incoming[to]; });
    for (std::size_t i = 0; i < count; ++i) { budget.Step(); outgoing[i + 1] += outgoing[i]; cursor[i] = outgoing[i]; }
    budget.Array(targets, outgoing.back());
    edges([&](std::size_t from, std::size_t to) { targets[cursor[from]++] = to; });
    const auto later = [&](std::size_t a, std::size_t b) { budget.Step(); return ranks[a] > ranks[b]; };
    for (std::size_t i = 0; i < count; ++i) {
      budget.Step(); if (starts[i] == starts[i + 1] || incoming[i]) continue;
      queue.push_back(i); std::push_heap(queue.begin(), queue.end(), later);
    }
    std::size_t placed = 0;
    while (!queue.empty()) {
      budget.Step(); std::pop_heap(queue.begin(), queue.end(), later); const auto group = queue.back(); queue.pop_back();
      emitted[group] = 1;
      for (auto i = starts[group]; i < starts[group + 1]; ++i) { budget.Step(); result[placed++] = members[i]; }
      for (auto i = outgoing[group]; i < outgoing[group + 1]; ++i) {
        budget.Step(); const auto target = targets[i]; Require(incoming[target] != 0);
        if (!--incoming[target]) { queue.push_back(target); std::push_heap(queue.begin(), queue.end(), later); }
      }
    }
    // A conservative grouping cycle proves no movement. Keep the established
    // order for those candidates; independent readiness/domain checks decide.
    for (const auto i : order) { budget.Step(); if (!emitted[groups[i]]) result[placed++] = i; }
    Require(placed == count); budget.Step(count); std::copy(result.begin(), result.end(), order.begin());
  }
  budget.Release(budget.ActiveBytes() - retained);
  return order;
}
// A construction may finish at an ordinary operand or at its original phi
// edge. The edge remains an edge: no synthetic operation/consumer is invented.
struct SelectedObject {
  OpId allocation;
  std::span<const OpId> allocations, definitions;
  std::optional<UseId> consumer;
  std::variant<OpId,EdgeId> exit;
  bool computed_fields = false;
};
OpId ObjectTail(const ValueProgram& graph,const SelectedObject& object) {
  if(const auto* op=std::get_if<OpId>(&object.exit))return *op;
  const auto& block=graph.blocks[graph.edges[std::get<EdgeId>(object.exit).value].source.value];
  return OpId{block.first_op.value+block.op_count-1};
}
EvaluationKind ObjectPlacement(const ValueProgram& graph, const SelectionIndex& index, OpId allocation) {
  if (index.LogicalObjectConsumer(allocation)) return EvaluationKind::kLogicalLeft;
  const auto use = *index.object_consumers[allocation.value];
  return std::holds_alternative<ValueId>(graph.uses[use.value].owner)?EvaluationKind::kPhiInput:EvaluationKind::kInline;
}
struct DomainIndex;
bool CorridorAfter(const DomainIndex&,WorkBlockId,WorkBlockId);
WorkBlockId CorridorTail(const DomainIndex&,WorkBlockId);
// Follow adjacent complete selections and intervening ordinary definitions in
// original field order. Only the first-selection candidate visits the object's
// fields/use chain; no per-field whole-object or whole-CFG search is needed.
std::optional<SelectedObject> OwnDefinitionRoute(const ValueProgram& graph, const EvaluationPlan& plan,
    const SelectionIndex& index, SelectedObject object) {
  // These definitions require native syntax. If their private construction
  // closes before a later observation, replay that smaller effect interval.
  // Named fields that already have a statement representation keep it.
  const auto& root = plan.literals->objects[*index.objects[object.allocation.value]];
  if ((!object.computed_fields && !root.indexed_first) ||
      BeforeLogicalFusion(graph, plan, object.allocation.value).kind != EvaluationKind::kRoot) return {};
  object.consumer.reset();
  object.exit = object.definitions.back();
  return object;
}
enum class ObjectRouteExtent : std::uint8_t { kGroup, kIndependentChild };
std::optional<SelectedObject> ObjectRoute(const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const SelectionRegion> regions, const SelectionIndex& index,
    const std::vector<SelectionBlock>& used, std::vector<const SelectionRegion*>& route,
    TreeCheckBudget& budget, const DomainIndex& domain_index,
    ObjectRouteExtent extent = ObjectRouteExtent::kGroup) {
  const auto first_use = index.consumers[route.front()->branch.value].InlineUse();
  if (!first_use || !plan.literals) return {};
  if (!index.selection_fields[route.front()->branch.value]) return {};
  const auto first = *index.selection_fields[route.front()->branch.value];
  if (!index.fields[first.value]) return {};
  const auto owner = *index.fields[first.value];
  const auto root = *index.object_roots[owner.value];
  const auto& literal = plan.literals->objects[*index.objects[owner.value]];
  const bool independent = extent == ObjectRouteExtent::kIndependentChild;
  // A speculative group can cross a control or effect boundary that the
  // child alone does not cross. Try the child's original definitions only
  // at its entry, and let Domain prove that smaller construction as usual.
  if (independent && (root == owner || !literal.requires_native ||
      index.first_selections[owner.value] != route.front()->branch)) return {};
  const auto allocation = independent ? owner : root;
  // The retained array owns only its indexed definitions at the final
  // commit. Its element expressions keep their independently proved
  // selections. A later retained commit cannot publish an object route.
  if (RetainedLiteralAllocation(plan, allocation)) return {};
  const auto& group = index.groups[allocation.value];
  const auto definitions = independent
      ? std::span(plan.literals->definitions).subspan(literal.first, literal.count)
      : std::span(index.group_fields).subspan(group.first_field, group.field_count);
  const auto allocations = independent ? std::span{&literal.allocation, 1}
      : std::span(index.group_objects).subspan(group.first_object, group.object_count);
  // Domain owns availability, execution count and effect order, including the
  // common linear prefix. Allocation/header block identity proves none of them.
  if (definitions.empty()) return {};
  const auto first_selection = index.first_selections[allocation.value];
  if (first_selection != route.front()->branch) {
    // A far key or value can be a candidate for this construction without
    // fitting its interval. If it stayed materialized, the first decision in
    // the allocation's own corridor can still carry the native definitions.
    // That corridor has at most one branching header. Domain will replay the
    // original definitions and their reads from the unmodified snapshots.
    if (!first_selection || !index.RequiresConstruction(*first_selection) ||
        (!plan.logical_objects.empty() && plan.logical_objects[allocation.value]) ||
        !CorridorAfter(domain_index, graph.ops[allocation.value].block, route.front()->header)) return {};
  }
  const auto storage = [&](OpId id) {
    const auto* object =
        std::get_if<ValueObjectAllocation>(&graph.ops[id.value].operation);
    return object ||
           (index.objects[id.value] &&
            plan.literals->objects[*index.objects[id.value]].indexed_first);
  };
  if (!storage(allocation)) return {};
  auto block = route.front()->header;
  bool selected = false;
  bool native_only = false;
  bool computed_fields = false;
  for (const auto definition : definitions) {
    budget.Step();
    const auto& field = graph.ops[definition.value];
    const auto owner = index.fields[definition.value];
    const bool indexed =
        owner && index.objects[owner->value] &&
        plan.literals->objects[*index.objects[owner->value]].indexed_first &&
        std::holds_alternative<ValueIndexedWrite>(field.operation);
    const bool spread = std::holds_alternative<ValueCopyProperties>(field.operation);
    const bool computed = IsComputedDataDefinition(field.operation);
    if (field.use_count != (computed ? 3U : 2U) ||
        (!std::holds_alternative<ValueOwnWrite>(field.operation) && !indexed && !spread && !computed)) return {};
    native_only |= spread;
    computed_fields |= computed;
    // Domain includes the proven linear prefix before the first conditional.
    // Its original definitions participate in the same effect interval.
    if (!selected && field.block != block && CorridorAfter(domain_index, field.block, block)) continue;
    while (field.block != block) {
      budget.Step();
      if(CorridorAfter(domain_index,block,field.block)){block=field.block;break;}
      block=CorridorTail(domain_index,block);
      const auto next = index.headers[block.value];
      if (!next) return {};
      const auto& region = regions[*next];
      if (index.selection_fields[region.branch.value] != definition || !Available(graph, region, used)) return {};
      if (selected) {
        if (region.branch <= route.back()->branch) return {};
        route.push_back(&region);
      } else if (&region != route.front()) return {};
      selected = true; block = region.join;
    }
  }
  if (!selected) return {};
  for (const auto id : allocations) {
    budget.Step();
    if (!storage(id) || (id != allocation && !index.object_consumers[id.value])) return {};
  }
  // A whole logical operand can move only with its consuming selection.
  // Independent construction still ends at its last original definition.
  const auto external = index.LogicalObjectConsumer(allocation)
      ? std::nullopt : index.object_consumers[allocation.value];
  // Own construction can end at its last definition. Later observations
  // need no common consumer when the original allocation stays a root.
  if (native_only || independent) {
    if (BeforeLogicalFusion(graph, plan, allocation.value).kind != EvaluationKind::kRoot) return {};
    return SelectedObject{allocation, allocations, definitions, {}, definitions.back()};
  }
  const auto at_definitions = [&] {
    return OwnDefinitionRoute(graph, plan, index,
        {allocation, allocations, definitions, {}, definitions.back(), computed_fields});
  };
  if (!external) return at_definitions();
  const auto& occurrence=graph.uses[external->value];
  std::variant<OpId,EdgeId> exit;
  if(const auto* owner=std::get_if<OpId>(&occurrence.owner)) {
    if(!CorridorAfter(domain_index,route.back()->join,graph.ops[owner->value].block) ||
        *owner<=definitions.back())return at_definitions();
    exit=*owner;
  } else {
    const auto* edge=occurrence.incoming?std::get_if<EdgeId>(&*occurrence.incoming):nullptr;
    if(!edge)return at_definitions();
    const auto& transfer=graph.edges[edge->value];
    const auto& tail=graph.blocks[transfer.source.value];
    // Moving a private construction to its phi input must preserve execution
    // count. This original edge is the tail's only normal completion; Domain
    // proves the equal-count corridor and the entire ordered suffix.
    if(!CorridorAfter(domain_index,route.back()->join,transfer.source) ||
        !tail.op_count || tail.edge_count!=1 || tail.first_edge!=*edge ||
        (transfer.kind!=FlowEdgeKind::kTaken && transfer.kind!=FlowEdgeKind::kFallthrough))return at_definitions();
    exit=*edge;
  }
  return SelectedObject{allocation, allocations, definitions, external, exit, computed_fields};
}
// A construction returned by a selection arm exits at its original use,
// even when its result's allocation precedes the arm's remaining effects.
std::optional<EdgeId> ConstructionLiteralExit(const ValueProgram& graph, const SelectionIndex& index,
    OpId id, const SelectionConstructionArm* arm) {
  if (!arm || id != arm->producer || index.object_consumers[id.value] != arm->input) return {};
  const auto& use = graph.uses[arm->input.value];
  const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
  if (!std::holds_alternative<ValueId>(use.owner) || !edge || *edge != arm->exit) return {};
  return *edge;
}
// A root literal allocation with an external consumer and its own field
// group (the same storage ObjectRoute admits).
bool LiteralAllocation(const ValueProgram& graph, const EvaluationPlan& plan, const SelectionIndex& index,
    OpId id, const SelectionConstructionArm* arm = nullptr) {
  if (!plan.literals || !index.object_consumers[id.value] || !index.object_roots[id.value] ||
      *index.object_roots[id.value] != id ||
      (!std::holds_alternative<OpId>(graph.uses[index.object_consumers[id.value]->value].owner) &&
       !ConstructionLiteralExit(graph, index, id, arm))) return false;
  const auto& group = index.groups[id.value];
  // Nested aggregates (`[[k, v]]`) share the root's group, as in ObjectRoute.
  if (!group.field_count || !group.object_count) return false;
  const auto* object = std::get_if<ValueObjectAllocation>(&graph.ops[id.value].operation);
  return object ||
         (index.objects[id.value] && plan.literals->objects[*index.objects[id.value]].indexed_first);
}
// Own the disjoint aggregate groups in one reference operand forest. The
// selected view borrows these buffers only during this route's interval proof.
struct ConstructionMembers { std::vector<OpId> allocations, definitions; };
// The Domain already has the closed interval's original blocks and operation
// bounds. Construction ownership borrows this view before claiming fields.
enum class OperandBlock : std::uint8_t { kOutside, kBeforeReference, kInside };
struct OperandInterval {
  std::span<const OperandBlock> blocks;
  std::span<const std::uint32_t> starts;
  OpId last;
  bool Contains(const ValueProgram& graph, OpId id) const {
    const auto& op = graph.ops[id.value];
    const auto& end = graph.ops[last.value];
    return blocks[op.block.value] != OperandBlock::kOutside && op.order >= starts[op.block.value] &&
        (op.block != end.block || op.order <= end.order);
  }
  bool ExcludesConstructionEvent(const ValueProgram& graph, OpId id, OpId lookup) const {
    if (!Contains(graph, id)) return true;
    const auto& op = graph.ops[id.value];
    const auto& read = graph.ops[lookup.value];
    return Contains(graph, lookup) && (blocks[op.block.value] == OperandBlock::kBeforeReference ||
        (op.block == read.block && op.order < read.order));
  }
};
// Every aggregate field must belong to the same eager consumer tree. Calls and
// constructors may connect groups without turning their definitions into Set.
std::optional<SelectedObject> ReferenceObject(const ValueProgram& graph, const EvaluationPlan& plan,
    const SelectionIndex& index, std::span<const OpId> owners, ConstructionMembers& members, TreeCheckBudget& budget,
    const SelectionConstructionArm* arm = nullptr, const OperandInterval* interval = nullptr,
    std::optional<OpId> lookup = {}) {
  // ReferenceRouteIndex fills each owner range in increasing OpId order.
  // Membership is logarithmic per field, with every comparison charged; do
  // not restore a full owner scan inside the field loop.
  std::optional<SelectedObject> found;
  members.allocations.clear();
  members.definitions.clear();
  for (const auto owner : owners) {
    budget.Step(); if (!LiteralAllocation(graph, plan, index, owner, arm)) continue;
    const auto& group = index.groups[owner.value];
    const auto definitions = std::span(index.group_fields).subspan(group.first_field, group.field_count);
    const auto allocations = std::span(index.group_objects).subspan(group.first_object, group.object_count);
    const auto result = graph.ops[owner.value].result;
    if (interval && lookup && interval->ExcludesConstructionEvent(graph, owner, *lookup) && result &&
        HasRetainedEvaluationValue(graph, plan, *result)) {
      const auto outside = [&](OpId id) {
        budget.Step(); return interval->ExcludesConstructionEvent(graph, id, *lookup);
      };
      // A group built before the member lookup contributes its stored value.
      // The original interval still counts its effects, including any between
      // the lookup's base/key and the property read. A partially included
      // group keeps its full construction obligation.
      if (std::ranges::all_of(allocations, outside) && std::ranges::all_of(definitions, outside)) continue;
    }
    for (const auto field : definitions) {
      budget.Step();
      const auto& op = graph.ops[field.value];
      // A staged indexed array stores its elements by index (ObjectRoute's
      // storage); a nested aggregate's field belongs to its own allocation.
      const auto base = index.fields[field.value].value_or(owner);
      const bool indexed = index.objects[base.value] && plan.literals->objects[*index.objects[base.value]].indexed_first &&
          std::holds_alternative<ValueIndexedWrite>(op.operation);
      const bool computed = IsComputedDataDefinition(op.operation);
      // The literal plan already proved the private receiver. Keep the spread
      // as a distinct field event when replaying the full reference interval.
      const auto* mutation = std::get_if<ValueCopyProperties>(&op.operation);
      const bool spread = mutation && mutation->kind == ObjectMutationKind::kCopyProperties;
      if (op.use_count != (computed ? 3U : 2U) ||
          (!std::holds_alternative<ValueOwnWrite>(op.operation) && !indexed && !computed && !spread) ||
          !std::binary_search(owners.begin(), owners.end(), field, [&](OpId left, OpId right) {
            budget.Step(); return left < right;
          })) return {};
    }
    for (const auto allocation : allocations) { budget.Step(); AppendScratch(members.allocations, allocation, budget); }
    for (const auto field : definitions) { budget.Step(); AppendScratch(members.definitions, field, budget); }
    const auto exit = ConstructionLiteralExit(graph, index, owner, arm);
    if (!found || exit) {
      const auto use = *index.object_consumers[owner.value];
      found = SelectedObject{owner, allocations, definitions, use, exit ? std::variant<OpId, EdgeId>{*exit} :
              std::variant<OpId, EdgeId>{std::get<OpId>(graph.uses[use.value].owner)}};
    }
  }
  if (!found) return {};
  const auto field_count = members.definitions.size();
  // Groups may interleave through constructors; preserve original event order.
  budget.Step(field_count*std::bit_width(field_count));
  std::sort(members.definitions.begin(),members.definitions.end());
  found->allocations=members.allocations;found->definitions=members.definitions;
  return found;
}
struct DomainIndex : SelectionCorridors {
  std::vector<OperandBlock> blocks;
  std::vector<std::uint8_t> owners, needed, constructed;
  std::vector<OpId> needed_ops;
  std::vector<OpId> prefix_roots;
  std::vector<WorkBlockId> order;
  std::vector<std::uint32_t> starts;
  std::vector<std::optional<OpId>> values;
  std::vector<std::optional<UseId>> branches;
  DomainIndex(const ValueProgram& graph, TreeCheckBudget& budget) : SelectionCorridors(graph,budget) {
    budget.Array(blocks, graph.blocks.size()); budget.Array(owners, graph.ops.size());
    budget.Array(values, graph.values.size()); budget.Array(branches, graph.ops.size());
    budget.Array(needed, graph.ops.size()); budget.Array(constructed, graph.ops.size()); budget.Array(needed_ops, graph.ops.size()); needed_ops.clear();
    budget.Array(order, graph.blocks.size()); order.clear();
    budget.Array(starts, graph.blocks.size());

  }
};
bool CorridorAfter(const DomainIndex& index,WorkBlockId start,WorkBlockId end) {
  return index.Follows(start,end);
}
WorkBlockId CorridorTail(const DomainIndex& index,WorkBlockId block) {
  return index.corridor[block.value] ? *index.tails[index.corridor[block.value]->value] : block;
}
// The selection's consumer may itself be an inline operand of a larger
// expression in the same block (e.g. the argument call of `o.f(G(x?.y))`).
// That whole expression is the transformation's final consumer: its earlier
// operands, such as a member callee read before the selection, belong to the
// same eager evaluation and join the same interval proof. Only actual inline
// consumer edges extend it, forward within the block; any root or other
// placement ends it. Returns the final consumer; collects the ancestors.
OpId InlineAncestors(const ValueProgram& graph, const EvaluationPlan& plan, OpId consumer,
    TreeCheckBudget& budget, std::vector<OpId>* chain = nullptr) {
  for (;;) {
    budget.Step();
    const auto& placement = plan.operations[consumer.value];
    if (placement.kind != EvaluationKind::kInline || !placement.consumer) return consumer;
    const auto* owner = std::get_if<OpId>(&graph.uses[placement.consumer->value].owner);
    if (!owner || graph.ops[owner->value].block != graph.ops[consumer.value].block ||
        graph.ops[owner->value].order <= graph.ops[consumer.value].order) return consumer;
    consumer = *owner;
    if (chain) { budget.Admit(1, sizeof(OpId)); chain->push_back(consumer); }
  }
}
// A missing consumer is a missing proof, not operation zero. Keep the
// selected branch as the obligation owner; never dereference absent evidence
// while constructing a diagnostic (an empty optional previously leaked PC 0).
OpId LogicalOwner(const ValueProgram& graph, const EvaluationPlan& plan,
    std::optional<UseId> use, OpId branch) {
  auto evidence = EvaluationAt(graph, plan, branch, EvaluationObligation::kLogicalInput);
  evidence.expected_consumer = use;
  if (!use || use->value >= graph.uses.size())
    throw EvaluationFailure{EvaluationError::kOwnership, evidence};
  const auto* owner = std::get_if<OpId>(&graph.uses[use->value].owner);
  if (!owner || owner->value >= graph.ops.size())
    throw EvaluationFailure{EvaluationError::kOwnership, evidence};
  return *owner;
}
OpId ArrayTail(const EvaluationPlan& plan, const ArrayInitialization& array) {
  return ArrayInitializations(plan)->steps[array.first + array.count - 1].operation;
}

// Use the construction's original operand order. Include prerequisite
// selections in its predicate and retain any proved incoming keep edge.
// Between selections the normal corridor still has to be exact.
const ArrayInitialization* SelectedArrayRoute(const ValueProgram& graph, const EvaluationPlan& plan,
    const SelectionIndex& index, const DomainIndex& domain, std::span<const SelectionRegion> regions,
    const SelectionRegion& first, std::vector<const SelectionRegion*>& route, TreeCheckBudget& budget) {
  if (index.array_regions.empty()) return nullptr;
  const auto* array = index.array_regions[first.branch.value].starts;
  if (!array) return nullptr;
  const auto* arrays = ArrayInitializations(plan);
  // A sole phi input owns the complete expression on its original edge.
  // Its independently verified tail still follows the last array event.
  const auto placement = plan.operations[array->allocation.value].kind;
  if (arrays->nested[array->allocation.value] ||
      (placement != EvaluationKind::kRoot && placement != EvaluationKind::kPhiInput)) return nullptr;
  const auto& last = graph.ops[ArrayTail(plan, *array).value];
  const auto allocation = graph.ops[array->allocation.value].block;
  const SelectionRegion* previous = nullptr;
  for (const auto input : arrays->Selections(*array)) {
    budget.Step();
    const auto* region = index.array_selections[input.value];
    if (!region) return nullptr;
    const auto begin = route.size();
    route.push_back(region);
    auto* at = region;
    while (const auto* prefix = index.ArrayPredecessor(*at, regions, domain, allocation)) {
      if (!prefix->predecessor) break;
      budget.Step();
      if (prefix->ambiguous || !domain.Follows(prefix->predecessor->join, at->header)) return nullptr;
      at = prefix->predecessor;
      route.push_back(at);
    }
    if (previous && !domain.Follows(previous->join, at->header)) return nullptr;
    std::reverse(route.begin() + begin, route.end());
    previous = region;
  }
  if (route.front() != &first || !domain.Follows(route.back()->join, last.block)) return nullptr;
  return array;
}

// Prove an eager interval in a linear corridor or across verified selections.
// Each selection is one conditional event; its arms remain independently checked. A private
// object interval grows at each own definition and is consumed exactly once.
// Shared header/join blocks are visited once, so fields cannot duplicate effects.
struct ReferenceOperandReplay {
  std::span<std::optional<OpId>> verified;
  std::optional<OpId> reference;
  std::span<const OpId> enclosing;
  bool Reuses(OpId operation, TreeCheckBudget& budget) const {
    const auto checked = verified.empty() ? std::nullopt : verified[operation.value];
    return checked && std::binary_search(enclosing.begin(), enclosing.end(), *checked,
        [&](OpId a, OpId b) { budget.Step(); return a < b; });
  }
  void Record(OpId operation) const {
    if (!verified.empty() && reference) verified[operation.value] = reference;
  }
};
struct BoundFieldSelection { OpId field; const DiscardedSelection* selection; };
struct ReferenceFieldPrefix { OpId field, root; };
struct ReferenceArgumentPrefix { UseId argument; OpId root; };

class Domain {
 public:
  Domain(const ValueProgram& graph, const EvaluationPlan& plan, const SelectionIndex& selections,
      std::span<const SelectionRegion* const> route, std::vector<Interval>& intervals, DomainIndex& index,
      const std::vector<SelectionBlock>& used, TreeCheckBudget& budget, const ArrayInitialization& array)
      : Domain(graph, plan, selections, route, intervals, index, used, budget, {}, {}, {}, {}, &array) {}

  Domain(const ValueProgram& graph, const EvaluationPlan& plan, const SelectionIndex& selections,
      std::span<const SelectionRegion* const> route, std::vector<Interval>& intervals, DomainIndex& index,
      const std::vector<SelectionBlock>& used, TreeCheckBudget& budget,
      ConstructionMembers* reference_members, std::span<const OpId> reference_owners, OpId reference,
      OpId argument_lookup)
      : Domain(graph, plan, selections, route, intervals, index, used, budget, {}, reference_owners,
            reference, {}, nullptr, {}, {}, {}, reference_members, argument_lookup) {}

  Domain(const ValueProgram& graph, const EvaluationPlan& plan, const SelectionIndex& selections,
      std::span<const SelectionRegion* const> route, std::vector<Interval>& intervals,
      DomainIndex& index, const std::vector<SelectionBlock>& used, TreeCheckBudget& budget,
      std::optional<SelectedObject> object = {}, std::span<const OpId> reference_owners = {},
      std::optional<OpId> reference = {}, std::optional<OpId> linear_start = {}, const ArrayInitialization* array = nullptr,
      std::optional<WorkBlockId> arm_entry = {}, std::span<const WorkBlockId> arm_path = {},
      std::span<const BoundFieldSelection> effects = {}, ConstructionMembers* reference_members = nullptr,
      std::optional<OpId> argument_lookup = {})
      : graph_(graph), plan_(plan), selections_(selections), route_(route), intervals_(intervals),
        index_(index), budget_(budget), object_(object), array_(array), field_selections_(effects),
        last_owner_(reference ? *reference : object ? ObjectTail(graph, *object) : array ? ArrayTail(plan, *array) :
            LogicalOwner(graph, plan, selections.consumers[route.back()->branch.value].InlineUse(), route.back()->branch)),
        linear_(linear_start.has_value()),
        reference_fields_(linear_ || reference_members != nullptr), argument_lookup_(argument_lookup) {
    witness_ = EvaluationAt(graph_, plan_, last_owner_, EvaluationObligation::kLogicalJoin);
    const auto owner_block=graph.ops[last_owner_.value].block;
    if (!linear_) Require(!reference_owners.empty() || index.Follows(route.back()->join, owner_block));
    // Object routes keep their literal consumer as the final consumer.
    if (!reference_owners.empty()) {
      budget.Step(reference_owners.size());
      budget.Admit(reference_owners.size(), sizeof(OpId));
      chain_.assign(reference_owners.begin(), reference_owners.end());
      budget.Admit(chain_.capacity() - reference_owners.size(), sizeof(OpId));
      Require(reference.has_value());
    } else if (!object_ && !array_) {
      InlineAncestors(graph, plan, last_owner_, budget_, &chain_);
      if (!chain_.empty()) last_owner_ = chain_.back();
    }
    // A saved member uses its original read as the lower bound. A selection
    // includes its unconsumed prefix and restores its verified join corridor.
    if (!arm_path.empty()) {
      Require(arm_entry && arm_path.front() == arm_entry && arm_path.back() == owner_block &&
          arm_path.size() <= index_.blocks.size());
      for (const auto block : arm_path) {
        budget_.Step(); index_.order.push_back(block); index_.starts[block.value] = 0;
      }
    } else if (linear_start) {
      const auto& first = graph.ops[linear_start->value];
      Require(index.Follows(first.block, owner_block));
      AppendCorridor(first.block, owner_block);
      index_.starts[first.block.value] = first.order;
    } else {
      if (arm_entry) AppendCorridor(*arm_entry, route.front()->header);
      else {
        auto block = route.front()->header;
        index_.order.push_back(block); index_.starts[block.value] = 0;
        while (const auto preceding = index_.previous[block.value]) {
          budget_.Step(); if (used[preceding->value].header) break;
          const auto end = used[preceding->value].prefix_end;
          const auto start = end ? graph.ops[end->value].order + 1 : 0;
          if (start < graph.blocks[preceding->value].op_count) {
            index_.order.push_back(*preceding); index_.starts[preceding->value] = start;
          }
          if (end) break;
          block = *preceding;
        }
        std::reverse(index_.order.begin(), index_.order.end());
      }
      for (std::size_t r = 1; r < route.size(); ++r) {
        budget_.Step(); const auto at = route[r]->header;
        if (!reference_owners.empty() || object_ || array_ || selections.IsScopedContinuation(route[r-1]->branch))
          AppendCorridor(route[r-1]->join, at);
        else {
          index_.order.push_back(at); index_.starts[at.value] = 0;
        }
      }
      AppendCorridor(route.back()->join, graph.ops[last_owner_.value].block);
    }
    // Prepay the nonthrowing cleanup as well as index construction.
    budget_.Step(2 * (index_.order.size() + route.size()));
    const auto lookup = reference_members && reference ? MemberProperty(graph, plan, *reference) : std::nullopt;
    auto block_role = lookup ? OperandBlock::kBeforeReference : OperandBlock::kInside;
    for (const auto id : index_.order) {
      witness_ = {}; witness_.obligation = EvaluationObligation::kDuplicateVisit; witness_.location.block = id;
      Require(index_.blocks[id.value] == OperandBlock::kOutside);
      if (lookup && id == graph.ops[lookup->value].block) block_role = OperandBlock::kInside;
      index_.blocks[id.value] = block_role;
    }
    if (reference_members) {
      const OperandInterval interval{index_.blocks, index_.starts, last_owner_};
      object_ = ReferenceObject(graph, plan, selections, reference_owners, *reference_members, budget_, nullptr, &interval, lookup);
    }
    for (const auto* region : route) {
      index_.values[region->merged.value] = region->branch;
      const auto use = *selections.consumers[region->branch.value].InlineUse();
      index_.branches[region->branch.value] = use;
      const auto owner = std::get<OpId>(graph.uses[use.value].owner);
      index_.owners[owner.value] = 1;
      if (reference && !reference_arrays_ && SelectedArrayInput(plan, use)) reference_arrays_ = true;
    }
    if (object_) {
      budget_.Step(2 * object_->definitions.size());
      index_.owners[last_owner_.value] = 1;
      for (const auto field : object_->definitions) index_.owners[field.value] = 1;
      for(const auto allocation:object_->allocations) {budget_.Step(2);Require(!index_.constructed[allocation.value]);index_.constructed[allocation.value]=1;}
    }
    for (const auto owner : chain_) { budget_.Step(); index_.owners[owner.value] = 1; }
    Dependencies(!reference && !object_ && !array_);
  }
  std::optional<SelectedObject> Construction() const { return object_; }
  ~Domain() {
    for (const auto op : index_.needed_ops) index_.needed[op.value] = 0;
    index_.needed_ops.clear();
    for (const auto* region : route_) {
      index_.values[region->merged.value].reset();
      const auto use = *index_.branches[region->branch.value]; index_.branches[region->branch.value].reset();
      index_.owners[std::get<OpId>(graph_.uses[use.value].owner).value] = 0;
    }
    for (const auto block : index_.order) index_.blocks[block.value] = OperandBlock::kOutside;
    index_.order.clear();
    if (object_) {
      index_.owners[last_owner_.value] = 0;
      for (const auto field : object_->definitions) index_.owners[field.value] = 0;
      for(const auto allocation:object_->allocations) index_.constructed[allocation.value]=0;
    }
    for (const auto owner : chain_) index_.owners[owner.value] = 0;
  }
  bool Build(std::vector<std::pair<OpId, UseId>>& selected, std::optional<ValueId> enclosed_keep = {},
      std::vector<ReferenceFieldPrefix>* field_prefixes = nullptr,
      std::vector<ReferenceArgumentPrefix>* argument_prefixes = nullptr) {
    Require(!field_prefixes || (reference_fields_ && object_));
    Require(!argument_prefixes || (argument_lookup_ && !linear_));
    if (!OwnsConstructionConsumers() || !OwnsKeepEdges(enclosed_keep)) return false;
    auto& prefix_roots = index_.prefix_roots;
    if (field_prefixes || argument_prefixes) prefix_roots.clear();
    bool after_lookup = false;
    std::size_t last_field_prefix = 0;
    std::size_t serial = 0, definition = 0, objects_consumed = 0, selections_consumed = 0, array_members = 0, expected_array_members = 0;
    std::size_t next_effect = 0;
    for (std::size_t b = 0; b < index_.order.size(); ++b) {
      const auto& range = Block(b);
      for (auto j = Start(b); j < Count(b); ++j) {
        budget_.Step(); const OpId id{range.first_op.value + j}; const auto& op = graph_.ops[id.value];
        witness_ = EvaluationAt(graph_, plan_, id, EvaluationObligation::kLogicalInterval);
        if (op.life != ValueLife::kLive) continue;
        if (const auto array = ArrayOwner(id)) {
          if (array_ || reference_arrays_) {
            ++array_members;
            if (reference_arrays_ && id == *array) expected_array_members += selections_.array_regions[array->value].members;
          }
          const auto step = ArrayEvent(id, *array, serial, /*proposing=*/true);
          if (!step.fits) return false;
          selections_consumed += step.selection.has_value();
          objects_consumed += step.construction;
          if (step.proposed) selected.push_back(*step.proposed);
          continue;
        }
        if (const auto owner = ObjectMemberOwner(id)) {
          if (!AppendObjectMember(id, *owner, serial)) return false;
          continue;
        }
        const bool field = object_ && definition < object_->definitions.size() && id == object_->definitions[definition];
        const auto field_effects = field ? FieldEffects(id, next_effect) : std::span<const BoundFieldSelection>{};
        const auto count = Event(id); intervals_[id.value] = {count, serial + count};
        if (!index_.needed[id.value]) { serial += count; continue; }
        auto expected = serial;
        const auto consume = [&](Interval interval) {
          if (interval.count && interval.end != expected) return false;
          Require(interval.count <= expected);
          expected -= interval.count;
          intervals_[id.value].count += interval.count;
          return true;
        };
        // The original event clock already proves the intervening corridor.
        // Accept only its consecutive unclaimed suffix after the lower bound.
        const auto take_prefix_suffix = [&](std::size_t lower, const auto& eligible, const auto& add) {
          if (expected <= lower) return;
          auto at = std::upper_bound(prefix_roots.begin(), prefix_roots.end(), expected,
              [&](std::size_t end, OpId root) { budget_.Step(); return end < intervals_[root.value].end; });
          while (expected > lower && at != prefix_roots.begin()) {
            budget_.Step();
            const auto root = *--at;
            const auto interval = intervals_[root.value];
            if (interval.end != expected || interval.count > expected - lower || !eligible(root)) break;
            Require(consume(interval));
            add(root);
          }
        };
        const auto operand = [&](UseId use, const OperandUse& occurrence) {
          const auto producer = Producer(use);
          if (!producer || !Inside(*producer)) return true;
          const auto& placement = plan_.operations[producer->value];
          const bool logical = index_.branches[producer->value] == use;
          const bool base = field && selections_.fields[id.value] == *producer;
          const bool literal = Object(*producer) && selections_.object_consumers[producer->value] == use;
          const bool owned = (placement.kind == EvaluationKind::kInline || placement.kind == EvaluationKind::kLogicalLeft || placement.kind == EvaluationKind::kPredicateSnapshot) && placement.consumer == use;
          const bool candidate = Candidate(id, occurrence, *producer, field);
          if (!owned && !logical && !candidate && !base && !literal) return true;
          if (!consume(intervals_[producer->value])) return !owned && !logical && !base && !literal;
          if (candidate && !base && !literal) selected.emplace_back(*producer, use);
          if (literal) ++objects_consumed;
          if (logical) ++selections_consumed;
          return true;
        };
        for (auto ordinal = op.use_count; HasInputs(id, field) && ordinal != 0; --ordinal) {
          budget_.Step(); const UseId use{op.first_use.value + ordinal - 1}; const auto& occurrence = graph_.uses[use.value];
          if (InternalReferenceOperand(use, occurrence)) continue;
          const auto after_operand = expected;
          if (!operand(use, occurrence)) return false;
          // An already owned argument prefix runs before the value, including
          // an immediate with no producer. Keep it inside the original call's
          // interval when that call is nested in a selection or construction.
          const auto prefixes = plan_.argument_prefixes.For(use);
          for (auto prefix = prefixes.rbegin(); prefix != prefixes.rend(); ++prefix) {
            budget_.Step();
            if (Inside(*prefix) && (!intervals_[prefix->value].count || !consume(intervals_[prefix->value])))
              return false;
          }
          if (argument_prefixes && after_lookup && id == last_owner_ && prefixes.empty() &&
              after_operand != expected && EagerCallArgument(op, occurrence)) {
            take_prefix_suffix(intervals_[argument_lookup_->value].end, [&](OpId root) {
              return PrefixRoot(root, DiscardedArgumentEffect);
            }, [&](OpId root) {
              AppendScratch(*argument_prefixes, ReferenceArgumentPrefix{use, root}, budget_);
            });
          }
          if (occurrence.role == OperandRole::kStoredValue) {
            for (auto effect = field_effects.rbegin(); effect != field_effects.rend(); ++effect) {
              budget_.Step(); const auto branch = effect->selection->branch;
              if (!intervals_[branch.value].count || !consume(intervals_[branch.value])) return false;
            }
            const auto published = field ? ReferenceFieldPrefixes(id) : std::span<const OpId>{};
            for (auto prefix = published.rbegin(); prefix != published.rend(); ++prefix) {
              budget_.Step();
              if (!intervals_[prefix->value].count || !consume(intervals_[prefix->value])) return false;
            }
            if (field && field_prefixes && published.empty() && NormalLiteralPrefixField(op)) {
              // The base already owns the allocation and all earlier
              // fields. Fill only the exact unclaimed suffix before the RHS.
              // Its saved values and property sets retain their own syntax.
              const auto lower = std::max(last_field_prefix, intervals_[selections_.fields[id.value]->value].end);
              const auto begin = field_prefixes->size();
              const auto end = expected;
              take_prefix_suffix(lower, [&](OpId root) {
                return PrefixRoot(root, LinearArgumentEffect);
              }, [&](OpId root) {
                AppendScratch(*field_prefixes, ReferenceFieldPrefix{id, root}, budget_);
              });
              budget_.Step(field_prefixes->size() - begin);
              std::reverse(field_prefixes->begin() + begin, field_prefixes->end());
              if (field_prefixes->size() != begin) last_field_prefix = end;
            }
          }
        }
        if (field) { intervals_[selections_.fields[id.value]->value] = intervals_[id.value]; ++definition; }
        if (intervals_[id.value].count &&
            ((field_prefixes && definition < object_->definitions.size() && PrefixRoot(id, LinearArgumentEffect)) ||
             (argument_prefixes && after_lookup && PrefixRoot(id, DiscardedArgumentEffect))))
          AppendScratch(prefix_roots, id, budget_);
        after_lookup |= argument_lookup_ == id;
        if (const auto array = ArraySelection(id)) {
          if (!AppendArraySelection(id, *array)) return false;
          ++selections_consumed;
        }
        serial += count;
      }
    }
    // Route registration and operand movement commit together. Discovering a
    // consumer does not prove that this domain owns its inputs (a literal may
    // already own them). Each unique selection occurrence must actually pass
    // the reverse interval proof before any member is published. The forward
    // verifier independently accounts for those same occurrences.
    if (object_ && (!object_->consumer || std::holds_alternative<EdgeId>(object_->exit))) {
      if(!Inside(object_->allocation) || intervals_[object_->allocation.value].end!=serial)return false;
      ++objects_consumed;
    }
    return next_effect == field_selections_.size() && selections_consumed == route_.size() && ArrayCovers(serial, array_members, expected_array_members) &&
        (!object_ || (objects_consumed == object_->allocations.size() && definition == object_->definitions.size()));
  }
  void Verify(std::vector<std::uint8_t>& consumed, std::optional<ValueId> enclosed_keep = {},
              ReferenceOperandReplay references = {}) {
    Require(OwnsConstructionConsumers() && OwnsKeepEdges(enclosed_keep));
    std::size_t serial = 0, definition = 0, array_members = 0, expected_array_members = 0;
    std::size_t next_effect = 0;
    for (std::size_t b = 0; b < index_.order.size(); ++b) {
      const auto& range = Block(b);
      for (auto j = Start(b); j < Count(b); ++j) {
        budget_.Step(); const OpId id{range.first_op.value + j}; const auto& op = graph_.ops[id.value];
        witness_ = EvaluationAt(graph_, plan_, id, EvaluationObligation::kLogicalInterval);
        if (op.life != ValueLife::kLive) continue;
        if (const auto array = ArrayOwner(id)) {
          if (array_ || reference_arrays_) {
            ++array_members;
            if (reference_arrays_ && id == *array) expected_array_members += selections_.array_regions[array->value].members;
          }
          const auto step = ArrayEvent(id, *array, serial, /*proposing=*/false);
          Require(step.fits);
          for (const auto producer : {step.selection, step.owned}) {
            if (!producer) continue;
            Require(!consumed[producer->value]);
            consumed[producer->value] = 1;
          }
          continue;
        }
        if (const auto owner = ObjectMemberOwner(id)) {
          Require(AppendObjectMember(id, *owner, serial));
          continue;
        }
        const bool field = object_ && definition < object_->definitions.size() && id == object_->definitions[definition];
        const auto field_effects = field ? FieldEffects(id, next_effect) : std::span<const BoundFieldSelection>{};
        const auto count = Event(id); intervals_[id.value] = {count, serial + count};
        if (!index_.needed[id.value]) { serial += count; continue; }
        std::optional<Interval> children;
        const auto append = [&](Interval interval) {
          Require(interval.count <= interval.end);
          if (!interval.count) return;
          if (children) {
            Require(children->end == interval.end - interval.count);
            children->count += interval.count; children->end = interval.end;
          } else children = interval;
        };
        for (std::uint32_t ordinal = 0; HasInputs(id, field) && ordinal < op.use_count; ++ordinal) {
          budget_.Step(); const UseId use{op.first_use.value + ordinal}; const auto& occurrence = graph_.uses[use.value];
          if (InternalReferenceOperand(use, occurrence)) continue;
          if (field && occurrence.role == OperandRole::kStoredValue) {
            for (const auto prefix : ReferenceFieldPrefixes(id)) {
              budget_.Step();
              Require(Inside(prefix) && intervals_[prefix.value].count != 0 && !consumed[prefix.value]);
              append(intervals_[prefix.value]);
              consumed[prefix.value] = 1;
            }
          }
          if (occurrence.role == OperandRole::kStoredValue) for (const auto& effect : field_effects) {
            budget_.Step(); const auto branch = effect.selection->branch;
            Require(intervals_[branch.value].count != 0 && !consumed[branch.value]);
            append(intervals_[branch.value]); consumed[branch.value] = 1;
          }
          for (const auto prefix : plan_.argument_prefixes.For(use)) {
            budget_.Step();
            Require(prefix.value < graph_.ops.size() && plan_.argument_prefixes.Owns(prefix) &&
                plan_.argument_prefixes.owners[prefix.value] == use);
            if (!Inside(prefix)) continue;
            Require(intervals_[prefix.value].count != 0);
            if (plan_.argument_prefixes.InLogicalReference(use) && references.reference == id) {
              Require(!linear_ && !consumed[prefix.value]);
              consumed[prefix.value] = 1;
            }
            append(intervals_[prefix.value]);
          }
          const auto producer = Producer(use); if (!producer || !Inside(*producer)) continue;
          const auto& placement = plan_.operations[producer->value];
          if (placement.kind == EvaluationKind::kPredicateSnapshot && placement.consumer != use) continue;
          const bool base = field && selections_.fields[id.value] == *producer;
          if (!base && placement.kind != EvaluationKind::kInline && placement.kind != EvaluationKind::kLogicalLeft &&
              placement.kind != EvaluationKind::kLogicalValue && placement.kind != EvaluationKind::kPredicateSnapshot) continue;
          witness_ = EvaluationAt(graph_, plan_, *producer, EvaluationObligation::kOperandOwnership);
          witness_.use = witness_.expected_consumer = use; witness_.expected_owner = OperationLocation(graph_, id);
          Require(base || placement.consumer == use);
          if (producer->value < plan_.linear_reference_operands.size() &&
              plan_.linear_reference_operands[producer->value])
            Require(linear_ && plan_.linear_reference_operands[producer->value] == use);
          const bool literal = Object(*producer) && selections_.object_consumers[producer->value] == use;
          if (!base && (literal || placement.kind == EvaluationKind::kLogicalValue ||
              placement.projected_snapshot || CrossLogicalInline(graph_, plan_, *producer) ||
              FieldValue(graph_, plan_, *producer))) {
            Require(OwnsOperands(id));
            if (consumed[producer->value]) {
              // The original operand placement still has the exact use checked
              // above. Reuse its proof only inside the arm containing that
              // Reference's actual call. Every interval must account for it.
              Require(references.Reuses(*producer, budget_));
            } else references.Record(*producer);
            const auto shape = DescribeEvaluation(op.operation);
            Require(shape && !shape->NeedsSnapshot(plan_, id, occurrence.role) && occurrence.role != OperandRole::kReceiver &&
                !PredicateSnapshot(graph_, op, occurrence.operand));
            consumed[producer->value] = 1;
          }
          append(intervals_[producer->value]);
        }
        if (children) { Require(children->end == serial); intervals_[id.value].count += children->count; }
        if (field) {
          // The containing arm still visits the original definition in
          // order. Only the same verified enclosed Reference may share it.
          if (consumed[id.value]) Require(references.Reuses(id, budget_));
          else references.Record(id);
          consumed[id.value] = 1;
          intervals_[selections_.fields[id.value]->value] = intervals_[id.value]; ++definition;
        }
        if (const auto array = ArraySelection(id)) {
          Require(AppendArraySelection(id, *array) && !consumed[id.value]);
          consumed[id.value] = 1;
        }
        serial += count;
      }
    }
    Require(next_effect == field_selections_.size() && ArrayCovers(serial, array_members, expected_array_members));
    Require(!object_ || definition == object_->definitions.size());
    if (object_ && (!object_->consumer || std::holds_alternative<EdgeId>(object_->exit))) {
      const auto allocation=object_->allocation;
      Require(Inside(allocation) && intervals_[allocation.value].end==serial && !consumed[allocation.value]);
      const auto& placement=plan_.operations[allocation.value];
      if (object_->consumer)
        Require(placement.kind==EvaluationKind::kPhiInput && placement.consumer==object_->consumer && !placement.temporary);
      else Require(placement.kind == EvaluationKind::kRoot && !placement.consumer);
      consumed[allocation.value]=1;
    }
  }
 private:
  std::span<const BoundFieldSelection> FieldEffects(OpId field, std::size_t& next) const {
    const auto start = next;
    while (next < field_selections_.size() && field_selections_[next].field == field) { budget_.Step(); ++next; }
    return field_selections_.subspan(start, next - start);
  }
  EvaluationEvidence witness_;
  void Require(bool ok) const { if (!ok) throw EvaluationFailure{EvaluationError::kOwnership, witness_}; }
  bool OwnsKeepEdges(std::optional<ValueId> enclosed_keep) {
    for (const auto* region : route_) {
      budget_.Step();
      const auto& consumer = selections_.consumers[region->branch.value];
      if (!consumer.keep || consumer.saves_value) continue;
      const auto* phi = std::get_if<ValueId>(&graph_.uses[consumer.keep->value].owner);
      // An arm can forward the kept result directly into its enclosing
      // selection's phi. The checked consumer supplies the exact keep edge.
      // The enclosing reference and all its prefix intervals commit together.
      const bool enclosed = phi && enclosed_keep == *phi;
      // A native logical continuation supplies the kept value itself. If
      // its original phi still owns the transfer, preserve the evaluated
      // selection and its binding rather than move just the predicate read.
      if (phi && !enclosed && !index_.values[phi->value] &&
          (plan_.logical_values.empty() || !plan_.logical_values[phi->value])) return false;
    }
    return true;
  }
  void AppendCorridor(WorkBlockId first, WorkBlockId last) {
    const auto begin = index_.order.size();
    for (auto at = last;; at = *index_.previous[at.value]) {
      budget_.Step(); Require(index_.order.size() < index_.blocks.size());
      index_.order.push_back(at); index_.starts[at.value] = 0;
      if (at == first) break;
      Require(index_.previous[at.value].has_value());
    }
    std::reverse(index_.order.begin() + begin, index_.order.end());
  }
  bool OwnsOperands(OpId owner) const {
    if (index_.owners[owner.value]) return true;
    if (!object_) return false;
    // Follow the original eager expression to its stored field. An operand
    // of that expression can join only a construction this domain owns.
    const auto field = selections_.expressions[owner.value];
    const auto allocation = field ? selections_.fields[field->value] : std::nullopt;
    return allocation && index_.constructed[allocation->value];
  }
  bool Candidate(OpId id, const OperandUse& occurrence, OpId producer, bool field) const {
    const auto& op = graph_.ops[id.value]; const auto& placement = plan_.operations[producer.value];
    // A staged allocation and its own definitions move as a group. A plain
    // operand candidate cannot remove the binding used by retained writes.
    if (!chain_.empty() && !Object(producer) && selections_.objects[producer.value]) return false;
    const UseId input{static_cast<std::uint32_t>(&occurrence - graph_.uses.data())};
    if (selections_.ArrayInput(id, input) && index_.owners[id.value] && placement.kind == EvaluationKind::kRoot &&
        (placement.temporary == TemporaryReason::kCrossRegionValue || placement.temporary == TemporaryReason::kEffectSnapshot))
      return true;
    const auto shape = DescribeEvaluation(op.operation);
    const bool field_value = field &&
        (occurrence.role == OperandRole::kStoredValue || occurrence.role == OperandRole::kKey) &&
        graph_.ops[producer.value].block == op.block && placement.temporary == TemporaryReason::kEffectSnapshot;
    return OwnsOperands(id) && placement.kind == EvaluationKind::kRoot &&
        (placement.temporary == TemporaryReason::kCrossRegionValue || field_value ||
         (linear_ && placement.temporary == TemporaryReason::kEffectSnapshot)) && shape &&
        !shape->NeedsSnapshot(plan_, id, occurrence.role) && occurrence.role != OperandRole::kReceiver &&
        !PredicateSnapshot(graph_, op, occurrence.operand);
  }
  std::optional<OpId> ArraySelection(OpId branch) const {
    if (!array_ && !reference_arrays_) return {};
    const auto input = index_.branches[branch.value];
    if (!input || !SelectedArrayInput(plan_, *input)) return {};
    if (array_) return array_->allocation;
    return ArrayOwner(std::get<OpId>(graph_.uses[input->value].owner));
  }
  bool AppendArraySelection(OpId branch, OpId allocation) {
    auto& prefix = intervals_[allocation.value];
    const auto selected = intervals_[branch.value];
    // Attach only the original array operand. Any earlier logical left input
    // is already part of this interval through its checked predicate use.
    // A later sibling must start after the complete selected expression.
    if (!selected.count || selected.count > selected.end || prefix.end != selected.end - selected.count)
      return false;
    prefix = {prefix.count + selected.count, selected.end};
    return true;
  }
  // A reference may own several complete arrays. Check their existing
  // event census and leave no definition outside the verified interval.
  bool ArrayCovers(std::size_t serial, std::size_t members, std::size_t expected) const {
    if (reference_arrays_ && members != expected) return false;
    if (!array_) return true;
    const auto allocation = array_->allocation;
    return Inside(allocation) && intervals_[allocation.value].end == serial &&
        members == selections_.array_regions[allocation.value].members;
  }
  std::optional<OpId> ArrayOwner(OpId id) const {
    if (!selections_.literal_events) return {};
    const auto& event = selections_.literal_events->events[id.value];
    if (!event || !selections_.array_allocations[event->allocation.value] ||
        (array_ ? array_->allocation != event->allocation : !index_.needed[event->allocation.value])) return {};
    return event->allocation;
  }
  // The existing construction proof owns all internal events. Merge its
  // prefix with each selected syntax operand at the original event boundary.
  // This also checks eager operand order relative to earlier spread steps:
  // a selected value cannot move past a previously executed iterator.
  ArrayIntervalStep ArrayEvent(OpId id, OpId array, std::size_t& serial, bool proposing) {
    // The census is a sum over disjoint event owners. Count a member only
    // when its allocation is also inside the reference's replay interval.
    if (reference_arrays_ && !Inside(array)) return {false, {}};
    const auto& op = graph_.ops[id.value];
    auto& prefix = intervals_[array.value];
    if (id == array) {
      // ArrayInitialization has checked the buffered prefix against the
      // descriptor. Use the same resource-only rule as allocation motion
      // when replaying the private array's original argument evaluations.
      const bool resource_only = (op.normal == LanguageEffect::kAllocation &&
          op.before_throw == LanguageEffect::kNone && op.exceptional == ExceptionalCompletion::kImpossible) ||
          BufferedArrayAllocationOnly(op);
      const auto count = kSourceResourceFailures == ResourceFailureScope::kExcluded && resource_only
          ? 0 : Events(op, plan_.operations[id.value]);
      serial += count;
      prefix = {count, serial};
      return {true, {}};
    }
    const auto input = selections_.array_inputs[id.value];
    const auto producer = input ? Producer(*input) : std::nullopt;
    const bool selected = producer && index_.branches[producer->value] == input;
    // Replay of a complete array attaches its checked selection at the
    // branch. An independent reference may still prove an ordinary operand.
    const bool attached = selected && (array_ || (reference_arrays_ && SelectedArrayInput(plan_, *input)));
    const bool logical = selected && !attached;
    const bool retained = producer && !selected && Inside(*producer);
    // A sealed child construction contributes all of its original effects at
    // its exact array operand, just as it does at an ordinary eager consumer.
    const bool construction = retained && Object(*producer) && selections_.object_consumers[producer->value] == input;
    const auto proposed = retained && !construction && proposing && Candidate(id, graph_.uses[input->value], *producer, false) ?
        std::optional{std::pair{*producer, *input}} : std::nullopt;
    const auto owned = retained && (construction || (plan_.operations[producer->value].kind == EvaluationKind::kInline &&
        plan_.operations[producer->value].consumer == input)) ? producer : std::nullopt;
    const ArrayIntervalStep result{true, logical ? producer : std::nullopt, proposed, owned, construction};
    const bool consumes = logical || proposed || owned;
    // Allocation motion can place a private data write after a selection.
    // Its value's evaluation still belongs at the original point. Keep that
    // interval pending until the next observable step, which must follow it
    // without a gap. Iteration and key coercion still contribute events.
    if (kSourceResourceFailures == ResourceFailureScope::kExcluded && PrivateArrayIndexDefinition(graph_, id)) {
      if (!consumes) return result;
      const auto operand = intervals_[producer->value];
      if (!Inside(*producer) || operand.end > serial || operand.count > operand.end ||
          ((array_ || (prefix.count && operand.count)) &&
           prefix.end != operand.end - operand.count)) return {false, {}};
      if (operand.count) prefix = {prefix.count + operand.count, operand.end};
      return result;
    }
    auto expected = serial;
    if (consumes) {
      const auto selected = intervals_[producer->value];
      if (!Inside(*producer) || !selected.count || selected.end != expected ||
          selected.count > expected) return {false, {}};
      expected -= selected.count;
    }
    if ((array_ || prefix.count) && prefix.end != expected) return {false, {}};
    const auto count = Events(op, plan_.operations[id.value]);
    serial += count;
    prefix = {prefix.count + (serial - expected), serial};
    return result;
  }
  void Needed(OpId id) {
    if (index_.needed[id.value]) return;
    budget_.Step(2); // Mark now and prepay nonthrowing cleanup.
    index_.needed[id.value] = 1; index_.needed_ops.push_back(id);
  }
  bool PrefixRoot(OpId id, bool (*eligible)(const ValueOp&, const OpEvaluation&)) const {
    return !plan_.argument_prefixes.Owns(id) && !LiteralFieldPrefix(plan_, id) &&
        eligible(graph_.ops[id.value], plan_.operations[id.value]);
  }
  std::span<const OpId> ReferenceFieldPrefixes(OpId field) const {
    if (!reference_fields_ || field.value >= plan_.literal_fields.fields.size()) return {};
    const auto range = plan_.literal_fields.fields[field.value];
    Require(range.first <= plan_.literal_fields.prefixes.size() &&
        range.count <= plan_.literal_fields.prefixes.size() - range.first);
    return std::span(plan_.literal_fields.prefixes).subspan(range.first, range.count);
  }
  void Dependencies(bool local) {
    Needed(last_owner_);
    for (const auto& effect : field_selections_) { budget_.Step(); Needed(effect.selection->branch); }
    for (std::size_t i = 0; i < route_.size(); ++i) {
      budget_.Step(); const auto& region = *route_[i]; Needed(region.branch);
      if (!local || i + 1 == route_.size() || !selections_.IsScopedContinuation(region.branch)) continue;
      // A retained intermediate can separate this exact consumer from the
      // tail's movable operand tree. Check the original observation here;
      // its result and any intervening effects keep their existing schedule.
      const auto use = *index_.branches[region.branch.value];
      const auto owner = std::get<OpId>(graph_.uses[use.value].owner);
      if (Inside(owner)) Needed(owner);
    }
    if (object_) {
      for (const auto allocation : object_->allocations) { budget_.Step(); Needed(allocation); }
      for (const auto field : object_->definitions) { budget_.Step(); Needed(field); }
    }
    // The verifying pass visits the published prefix roots. Discovery
    // also needs the standalone expression intervals that could fill a gap.
    const bool discover_prefixes = reference_fields_ && object_ &&
        (plan_.logical_objects.empty() || !plan_.logical_objects[object_->allocation.value]);
    auto definition = object_ ? object_->definitions.size() : 0;
    bool argument_suffix = argument_lookup_ && Inside(*argument_lookup_);
    // Reverse the contracted region order once. Only the final consumers and
    // the trees they own need the additional composition proof; all intervening
    // effects still advance the forward event clock in Build and Verify.
    for (auto b = index_.order.size(); b != 0; --b) {
      const auto& range = Block(b - 1);
      for (auto j = Count(b - 1); j != Start(b - 1); --j) {
        budget_.Step(); const OpId id{range.first_op.value + j - 1}; const auto& op = graph_.ops[id.value];
        const bool field = definition && id == object_->definitions[definition - 1];
        if (field) --definition;
        if (op.life != ValueLife::kLive) continue;
        if (field) for (const auto prefix : ReferenceFieldPrefixes(id)) {
          Require(prefix.value < graph_.ops.size() && Inside(prefix));
          Needed(prefix);
        }
        if (argument_lookup_ == id) argument_suffix = false;
        if ((discover_prefixes && !field && definition < object_->definitions.size() && PrefixRoot(id, LinearArgumentEffect)) ||
            (argument_suffix && PrefixRoot(id, DiscardedArgumentEffect)))
          Needed(id);
        if (ArrayOwner(id)) if (const auto input = selections_.array_inputs[id.value]) {
          const auto& use = graph_.uses[input->value];
          const auto producer = Producer(*input);
          if (producer && Inside(*producer) && (Candidate(id, use, *producer, false) ||
              plan_.operations[producer->value].consumer == input)) Needed(*producer);
        }
        if (!index_.needed[id.value]) continue;
        for (std::uint32_t k = 0; HasInputs(id, field) && k < op.use_count; ++k) {
          budget_.Step(); const UseId use{op.first_use.value + k}; const auto& occurrence = graph_.uses[use.value];
          if (InternalReferenceOperand(use, occurrence)) continue;
          for (const auto prefix : plan_.argument_prefixes.For(use)) {
            budget_.Step();
            Require(prefix.value < graph_.ops.size());
            if (Inside(prefix)) Needed(prefix);
          }
          const auto producer = Producer(use); if (!producer || !Inside(*producer)) continue;
          const auto& placement = plan_.operations[producer->value];
          const bool owned = (placement.kind == EvaluationKind::kInline || placement.kind == EvaluationKind::kLogicalLeft ||
              placement.kind == EvaluationKind::kLogicalValue || placement.kind == EvaluationKind::kPredicateSnapshot) && placement.consumer == use;
          const bool object = Object(*producer) && ((field && selections_.fields[id.value] == *producer) ||
              selections_.object_consumers[producer->value] == use);
          if (owned || object || index_.branches[producer->value] == use || Candidate(id, occurrence, *producer, field)) Needed(*producer);
        }
      }
    }
  }
  const WorkBlock& Block(std::size_t index) const {
    return graph_.blocks[index_.order[index].value];
  }
  bool InternalReferenceOperand(UseId use, const OperandUse& occurrence) const {
    // Replay the Get, calculation and Set events in their original order.
    // The member-update proof already owns the Set's repeated base/key;
    // treating either as an operand here would evaluate the Reference twice.
    return MemberUpdateWire(plan_, use) || IsMemberReceiver(graph_, plan_, occurrence);
  }
  bool HasInputs(OpId id, bool field) const {
    // A retained array's final own definition still executes its inline RHS.
    // Replaying a logical expression ending here must account for that same
    // operand even after the outer projection publishes the definition.
    return field || Inputs(plan_.operations[id.value].kind) || RetainedLiteralCommitOwner(plan_, id).has_value();
  }
  std::optional<OpId> ObjectMemberOwner(OpId id) const {
    if (plan_.object_definitions.empty() || plan_.operations[id.value].kind != EvaluationKind::kMemberProjection) return {};
    const auto owner = EvaluationMemberOwners(plan_)[id.value];
    return owner && index_.needed[owner->value] && Inside(*owner) &&
        std::holds_alternative<ValueObjectAllocation>(graph_.ops[owner->value].operation) ? owner : std::nullopt;
  }
  bool AppendObjectMember(OpId id, OpId owner, std::size_t& serial) {
    // The checked member projection owns the method creation and its install.
    // Extend that object's existing interval at the actual operation, so this
    // effect is retained and cannot cross an unrelated event or selection.
    const auto count = Event(id);
    if (!count) return true;
    auto& object = intervals_[owner.value];
    if (object.end != serial) return false;
    object.count += count;
    serial += count;
    object.end = serial;
    return true;
  }
  bool OwnsConstructionConsumers() const {
    if (object_ && object_->consumer && !selections_.logical_object_consumers.empty()) {
      for (const auto allocation : object_->allocations) {
        budget_.Step();
        const auto branch = selections_.LogicalObjectConsumer(allocation);
        if (branch && !index_.branches[branch->value]) return false;
      }
    }
    if (selections_.construction_consumers.empty()) return true;
    for (const auto* region : route_) {
      budget_.Step();
      if (!selections_.RequiresConstruction(region->branch)) continue;
      const auto field = selections_.selection_fields[region->branch.value];
      const auto allocation = field ? selections_.fields[field->value] : std::nullopt;
      if (!object_ || !allocation || !index_.constructed[allocation->value]) return false;
    }
    return true;
  }
  std::uint32_t Start(std::size_t block) const { return index_.starts[index_.order[block].value]; }
  std::uint32_t Count(std::size_t block) const {
    // The transformation ends at its final consumer. Later join operations keep
    // their separately verified local schedule, including other literal groups.
    return block + 1 < index_.order.size() ? Block(block).op_count : graph_.ops[last_owner_.value].order + 1;
  }
  std::size_t Event(OpId id) const {
    if (index_.branches[id.value]) return 1;
    // A checked local literal is an atomic expression in this outer domain.
    // Its owned children/definitions have already been ordered by LiteralPlan;
    // counting them again would split that expression. Staged outer fields
    // remain distinct events, including after conversion to kInitializer.
    if (LocalLiteralMember(graph_, plan_, id)) return 0;
    return Events(graph_.ops[id.value], plan_.operations[id.value]);
  }
  std::optional<OpId> Producer(UseId use) const {
    // The argument consumes the write's result. Its RHS selection is consumed
    // at the write, so replay the setter before the invoking call.
    if (const auto store = AssignmentProducer(plan_, use)) return store;
    const auto operand = ResolveEvaluationOperand(plan_, graph_.uses[use.value].operand);
    const auto* value = std::get_if<ValueId>(&operand); if (!value) return {};
    if (const auto branch = index_.values[value->value]; branch && index_.branches[branch->value] == use)
      return branch;
    const auto* result = std::get_if<OpResult>(&graph_.values[value->value].origin);
    return result ? std::optional{result->op} : std::nullopt;
  }
  bool Inside(OpId id) const {
    return OperandInterval{index_.blocks, index_.starts, last_owner_}.Contains(graph_, id);
  }
  bool Object(OpId id) const {
    return index_.constructed[id.value];
  }
  const ValueProgram& graph_; const EvaluationPlan& plan_;
  const SelectionIndex& selections_;
  std::span<const SelectionRegion* const> route_; std::vector<Interval>& intervals_;
  DomainIndex& index_; TreeCheckBudget& budget_; std::optional<SelectedObject> object_;
  const ArrayInitialization* array_;
  std::span<const BoundFieldSelection> field_selections_;
  OpId last_owner_;
  bool linear_;
  bool reference_fields_ = false;
  std::optional<OpId> argument_lookup_;
  bool reference_arrays_ = false;
  // Inline ancestors of the selection consumer, outermost last (see ctor).
  std::vector<OpId> chain_;
};

template <typename T> void AppendScratch(std::vector<T>& values, T value, TreeCheckBudget& budget) {
  if (values.size() == values.capacity()) {
    const auto previous = values.capacity();
    const auto capacity = previous + previous / 2 + 1;
    budget.Admit(capacity, sizeof(T));
    values.reserve(capacity);
    budget.Admit(values.capacity() - capacity, sizeof(T));
    budget.Release(previous * sizeof(T));
  }
  values.push_back(value);
}

struct ConstructionArmRoute {
  WorkBlockId entry;
  OpId tail;
  std::vector<const SelectionRegion*> selections;
  std::vector<OpId> owners;
  std::vector<WorkBlockId> path;
  std::vector<const DiscardedSelection*> effects;
};

bool MemberReferencesReady(const ValueProgram& graph, const EvaluationPlan& plan,
    const SelectionRegion& region, TreeCheckBudget& budget) {
  for (const auto call : region.pending_references) {
    budget.Step(); const auto property = MemberProperty(graph, plan, call);
    if (!property || !MemberReferenceInline(graph, plan, call, *property)) return false;
  }
  return true;
}

std::optional<ConstructionArmRoute> FindConstructionArmRoute(const ValueProgram& graph,
    const EvaluationPlan& plan, const SelectionIndex& index, const DomainIndex& domain,
    std::span<const SelectionRegion> regions, const SelectionRegion& scope,
    const SelectionConstructionArm& arm, TreeCheckBudget& budget, bool allow_unpublished = false,
    std::span<const DiscardedSelection> effects = {}) {
  ConstructionArmRoute route{graph.edges[arm.entry.value].target, arm.producer};
  // An object may be the published phi input well after its allocation.
  // Keep the same arm/operand proof and finish at its original edge.
  if (LiteralAllocation(graph, plan, index, arm.producer, &arm)) {
    if (const auto edge = ConstructionLiteralExit(graph, index, arm.producer, &arm)) {
      const auto& block = graph.blocks[graph.edges[edge->value].source.value];
      if (!block.op_count || block.edge_count != 1 || block.first_edge != *edge) return {};
      route.tail = OpId{block.first_op.value + block.op_count - 1};
    }
  }
  auto at = route.entry;
  const auto finish = graph.ops[route.tail.value].block;
  const auto append = [&](WorkBlockId end) {
    // SelectionCorridors already owns the original single-entry/successor
    // relation. A selected subexpression is one event in this outer interval.
    const auto start = route.path.size();
    for (auto block = end;; block = *domain.previous[block.value]) {
      budget.Step();
      if (!effects.empty()) AppendScratch(route.path, block, budget);
      const auto& row = graph.blocks[block.value];
      for (std::uint32_t i = 0; i < row.op_count; ++i) {
        budget.Step(); const OpId id{row.first_op.value + i};
        if (graph.ops[id.value].life == ValueLife::kLive && (block != finish || id <= route.tail))
          AppendScratch(route.owners, id, budget);
      }
      if (block == at) break;
    }
    budget.Step(route.path.size() - start);
    std::reverse(route.path.begin() + start, route.path.end());
  };
  for (std::size_t visited = 0; visited <= regions.size() + effects.size(); ++visited) {
    budget.Step();
    if (domain.Follows(at, finish)) {
      if (route.selections.empty() && route.effects.empty()) return {};
      append(finish);
      budget.Step(route.owners.size() * (std::bit_width(route.owners.size()) + 1));
      std::sort(route.owners.begin(), route.owners.end());
      if (std::adjacent_find(route.owners.begin(), route.owners.end()) != route.owners.end()) return {};
      return route;
    }
    const auto tail = CorridorTail(domain, at);
    const auto choice = index.headers[tail.value];
    if (!domain.Follows(at, tail)) return {};
    if (!choice) {
      const auto& block = graph.blocks[tail.value];
      if (effects.empty() || !block.op_count) return {};
      const OpId branch{block.first_op.value + block.op_count - 1};
      const auto effect = std::lower_bound(effects.begin(), effects.end(), branch,
          [&](const DiscardedSelection& row, OpId key) { budget.Step(); return row.branch < key; });
      if (effect == effects.end() || effect->branch != branch) return {};
      append(tail);
      AppendScratch(route.effects, &*effect, budget);
      at = effect->join;
      continue;
    }
    const auto& selection = regions[*choice];
    const auto& consumer = index.consumers[selection.branch.value];
    if (selection.prefix_parent != scope.branch || !selection.complete_phi ||
        !consumer.InlineUse() || plan.logical_values.empty()) return {};
    const auto published = plan.logical_values[selection.merged.value];
    // The complete arm can place a tested-and-kept selection and its
    // continuation together. Domain checks the exact keep edge as well as
    // the eager observation before publishing either member.
    if (published ? published != selection.branch : !allow_unpublished) return {};
    append(tail);
    AppendScratch(route.selections, &selection, budget);
    at = selection.join;
  }
  return {};
}

bool BindDiscardedFields(const ValueProgram& graph, const EvaluationPlan& plan,
    const ConstructionArmRoute& route, const std::optional<SelectedObject>& object,
    std::vector<BoundFieldSelection>& bound, TreeCheckBudget& budget) {
  if (route.effects.empty()) return true;
  if (!object) return false;
  budget.Array(bound, route.effects.size());
  std::size_t branch = 0, field = 0, placed = 0;
  for (const auto block : route.path) {
    const auto& row = graph.blocks[block.value];
    for (std::uint32_t i = 0; i < row.op_count; ++i) {
      budget.Step(); const OpId id{row.first_op.value + i};
      if (branch < route.effects.size() && id == route.effects[branch]->branch) ++branch;
      if (field == object->definitions.size() || id != object->definitions[field]) continue;
      ++field;
      if (placed == branch) continue;
      if (!NormalLiteralPrefixField(graph.ops[id.value]) ||
          (id.value < plan.literal_fields.fields.size() && plan.literal_fields.fields[id.value].count)) return false;
      for (; placed < branch; ++placed) {
        budget.Step(); bound[placed] = {id, route.effects[placed]};
      }
    }
  }
  return placed == route.effects.size();
}

// The one-consumer forest is a proposal, not movement permission. The
// Domain's reverse construction and independent forward verification must both
// cover its original event interval. Every value/operand is indexed once.
enum class ReferenceSelections : std::uint8_t { kPublished, kKeepPrefixes, kCandidates };
enum class CompletedReferences : std::uint8_t { kIndependent, kEnclosingOperand };
struct ReferenceRouteIndex {
  struct EnclosedReference {
    std::optional<OpId> call;
    std::size_t selections = 0;
  };
  std::vector<std::optional<OpId>> roots;
  std::vector<EnclosedReference> enclosed_references;
  std::vector<std::size_t> owner_starts, region_starts;
  std::vector<OpId> owners;
  std::vector<std::size_t> members;
  ReferenceRouteIndex(const ValueProgram& graph, const EvaluationPlan& plan,
      std::span<const SelectionRegion> regions, const SelectionIndex& index, TreeCheckBudget& budget,
      ReferenceSelections selections, bool literals = false, bool linear = false,
      CompletedReferences completed = CompletedReferences::kIndependent) {
    budget.Array(roots, graph.ops.size());
    budget.Array(owner_starts, graph.ops.size()+1); budget.Array(region_starts, graph.ops.size()+1);
    std::vector<std::uint8_t> allocations; budget.Array(allocations, graph.ops.size());
    if (plan.literals) for (const auto& object: plan.literals->objects) {
      budget.Step(); allocations[object.allocation.value] = 1;
    }
    const auto module_result = IndexModuleEvaluations(graph, plan.modules, budget.Remaining());
    const auto* modules = std::get_if<ModuleEvaluationIndex>(&module_result);
    if (!modules) throw std::get<EvaluationFailure>(module_result);
    budget.Admit(modules->allocated_bytes, 1); budget.Step(modules->work);
    const auto uses = IndexEvaluationUses(graph, plan, *modules, allocations, EvaluationMemberOwners(plan),
        plan.cells ? &*plan.cells : nullptr, plan.receiver_guards, budget);
    std::vector<std::optional<OpId>> parents;
    enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
    std::vector<Visit> state;
    std::vector<OpId> path;
    budget.Array(parents, graph.ops.size()); budget.Array(state, graph.ops.size());
    budget.Array(path, graph.ops.size());
    const bool proposed = selections == ReferenceSelections::kCandidates;
    const auto selection_use = [&](const SelectionRegion& region) -> std::optional<UseId> {
      const auto& consumer = index.consumers[region.branch.value];
      if (region.parent || !region.complete_phi) return {};
      if (!proposed && !consumer.reference_only &&
          (plan.logical_values.empty() || plan.logical_values[region.merged.value] != region.branch)) {
        // A predicate result kept by the next selection can require their
        // joint interval before either publishes. Follow the checked use into
        // the same parent forest. Its roots and Domain decide call ownership
        // and order independently of branch numbering.
        const auto next = index.continuations[region.branch.value];
        if (selections != ReferenceSelections::kKeepPrefixes || !next || consumer.saves_value ||
            !KeepsSelection(graph, consumer, regions[*next].merged)) return {};
      }
      const auto input = consumer.InlineUse();
      // A reference can only inherit a selection already placed by the
      // array. Discovering an array argument never admits an unproved branch.
      if (!input || !SelectedArrayInput(plan, *input)) return input;
      return !plan.logical_values.empty() && plan.logical_values[region.merged.value] == region.branch &&
          plan.operations[region.branch.value].consumer == input ? input : std::nullopt;
    };
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); const OpId id{static_cast<std::uint32_t>(i)};
      if (const auto property = MemberProperty(graph, plan, id)) {
        const auto original = BeforeLogicalFusion(graph, plan, property->value);
        if (original.kind == EvaluationKind::kRoot &&
            (original.temporary == TemporaryReason::kCrossRegionValue ||
             (linear && original.temporary == TemporaryReason::kEffectSnapshot)))
          roots[i] = id;
      }
      const auto original = BeforeLogicalFusion(graph, plan, i);
      const auto& placement = plan.operations[i];
      const bool snapshot = placement.kind == EvaluationKind::kPredicateSnapshot;
      // A predicate snapshot has an independently checked assignment site.
      // Its other uses read the binding; only the assignment contributes an
      // event to this Reference. Follow that exact use into the predicate.
      const auto use = snapshot ? placement.consumer : uses[i].first;
      // A saved member invocation may itself be an inline argument of a
      // surrounding saved member invocation. Its result has one real use;
      // keep following that eager ancestry so ONE interval checks both
      // references, rather than committing only the innermost callee.
      // Literal RHS ownership was already indexed for the shared object
      // domain. Preserve that edge in the reference ancestry too: a saved
      // field value is not an unrelated statement between two arguments.
      // Discovery grants no fusion; Domain rechecks the complete effect suffix.
      const bool field_value = literals && index.expressions[i].has_value();
      const bool retained = original.kind == EvaluationKind::kRoot &&
          (original.temporary == TemporaryReason::kCrossRegionValue || field_value ||
           (linear && original.temporary == TemporaryReason::kEffectSnapshot));
      if (!use || use->value >= graph.uses.size()) continue;
      const auto& occurrence = graph.uses[use->value];
      const auto* owner = std::get_if<OpId>(&occurrence.owner);
      const bool array_input = owner && index.ArrayInput(*owner, *use);
      const bool ordinary = !uses[i].multiple && (original.kind == EvaluationKind::kInline || retained ||
          (array_input && original.kind == EvaluationKind::kRoot && original.temporary));
      if (!snapshot && !ordinary) continue;
      const auto shape = owner ? DescribeEvaluation(graph.ops[owner->value].operation) : std::nullopt;
      if (!owner || (!shape && !array_input) || occurrence.role == OperandRole::kReceiver ||
          (!array_input && !snapshot && (shape->NeedsSnapshot(plan, *owner, occurrence.role) ||
                        PredicateSnapshot(graph, graph.ops[owner->value], occurrence.operand)))) continue;
      parents[i] = *owner;
    }
    for (const auto& region : regions) {
      budget.Step();
      // A selection yields a phi rather than an OpResult of its branch.
      // Follow its exact use through a predicate or nested expression just
      // as we do for eager operations, before collecting the reference route.
      if (const auto use = selection_use(region)) {
        const auto owner = std::get<OpId>(graph.uses[use->value].owner);
        parents[region.branch.value] = owner;
        if (SelectedArrayInput(plan, *use) && index.literal_events && !parents[owner.value]) {
          // A staged field can own an operand without having a separate
          // executable expression. Borrow its checked array event owner.
          const auto& event = index.literal_events->events[owner.value];
          if (event && event->allocation != owner && index.array_allocations[event->allocation.value])
            parents[owner.value] = event->allocation;
        }
      }
    }
    if (index.literal_events) {
      const auto& arrays = *ArrayInitializations(plan);
      for (const auto& array : arrays.arrays) {
        budget.Step();
        const auto i = array.allocation.value;
        const auto& event = index.literal_events->events[i];
        if (event && event->allocation != array.allocation && index.array_allocations[event->allocation.value] &&
            !parents[i]) parents[i] = event->allocation;
      }
      for (const auto& step : arrays.steps) {
        budget.Step();
        parents[step.operation.value] = arrays.owners[step.operation.value];
      }
    }
    // `X ?? d`: X is tested and kept through the join, so it has no single
    // consumer, yet it is evaluated only for this selection's consumer. A
    // selection inside X joins that consumer's route; the interval checks it.
    {
      std::vector<std::optional<OpId>> kept;
      budget.Array(kept, graph.values.size());
      for (const auto& region : regions) {
        budget.Step(); const auto use = index.consumers[region.branch.value].InlineUse();
        if (!region.parent && region.complete_phi && use) kept[region.merged.value] = std::get<OpId>(graph.uses[use->value].owner);
      }
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        budget.Step(); if (parents[i] || !graph.ops[i].result) continue;
        const auto original = BeforeLogicalFusion(graph, plan, i);
        if (original.kind != EvaluationKind::kRoot || original.temporary != TemporaryReason::kMultipleUses) continue;
        for (auto at = graph.values[graph.ops[i].result->value].first_use; at; at = graph.uses[at->value].next) {
          budget.Step(); const auto* phi = std::get_if<ValueId>(&graph.uses[at->value].owner);
          if (phi && graph.uses[at->value].life == ValueLife::kLive && kept[phi->value]) { parents[i] = kept[phi->value]; break; }
        }
      }
    }
    // A literal aggregate is one argument of its consumer: its field
    // definitions belong to the allocation, the allocation to that consumer,
    // so selections stored into the fields join the consumer's reference.
    if (literals && plan.literals) for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); if (!LiteralAllocation(graph, plan, index, OpId{static_cast<std::uint32_t>(i)})) continue;
      const auto& group = index.groups[i];
      parents[i] = std::get<OpId>(graph.uses[index.object_consumers[i]->value].owner);
      for (const auto field : std::span(index.group_fields).subspan(group.first_field, group.field_count)) {
        budget.Step(); if (!parents[field.value]) parents[field.value] = OpId{static_cast<std::uint32_t>(i)};
      }
    }
    if (literals && !index.discarded_prefix_parents.empty()) {
      for (std::size_t i = 0; i < parents.size(); ++i) {
        budget.Step();
        if (!parents[i]) parents[i] = index.discarded_prefix_parents[i];
      }
    }
    const auto retained = budget.ActiveBytes();
    {
      ReferenceCompletionOrder completion(graph, plan, budget);
      // A previously sealed call may be an eager operand of a newly
      // discovered Reference. Keep its exact parent edge until compression
      // identifies the enclosing lookup, including through literal fields.
      for (const auto& route : plan.logical_reference_routes) {
        budget.Step(); Require(route.call.value < parents.size());
        if (completed == CompletedReferences::kEnclosingOperand && !route.branches.empty() &&
            parents[route.call.value] && roots[route.call.value]) {
          if (enclosed_references.empty()) budget.Array(enclosed_references, graph.ops.size());
          enclosed_references[route.call.value].selections = route.branches.size() + route.prefixes.size();
        } else {
          parents[route.call.value].reset();
        }
      }
      // Compress the actual one-consumer forest. Definition/consumer OpId
      // order is not an availability proof or an admission prerequisite.
      const auto retained_construction = [&](OpId allocation, OpId call) {
        if (!literals || plan.operations[allocation.value].kind != EvaluationKind::kRoot ||
            !LiteralAllocation(graph, plan, index, allocation)) return false;
        const auto property = MemberProperty(graph, plan, call);
        if (!property) return false;
        const auto& group = index.groups[allocation.value];
        // Each allocation is the checked receiver of at least one of these
        // definitions. Its SSA value is already available at that write.
        return std::ranges::all_of(std::span(index.group_fields).subspan(group.first_field, group.field_count),
            [&](OpId id) { return completion.NormalCompletionBefore(id, *property); });
      };
      const auto completed_prefix = [&](OpId operation, OpId call) {
        if (index.discarded_prefix_parents.empty() ||
            !index.discarded_prefix_parents[operation.value] ||
            parents[operation.value] != index.discarded_prefix_parents[operation.value] ||
            !NormalDiscardedExpression(graph.ops[operation.value],
                BeforeLogicalFusion(graph, plan, operation.value))) return false;
        const auto property = MemberProperty(graph, plan, call);
        return property && completion.NormalCompletionBefore(operation, *property);
      };
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        budget.Step(); if (state[i] == Visit::kDone) continue;
        OpId cursor{static_cast<std::uint32_t>(i)}; std::size_t count = 0;
        while (state[cursor.value] == Visit::kUnseen) {
          budget.Step(); state[cursor.value] = Visit::kActive; path[count++] = cursor;
          if (!parents[cursor.value]) break;
          cursor = *parents[cursor.value];
        }
        Require(!parents[cursor.value] || state[cursor.value] == Visit::kDone);
        auto root = roots[cursor.value];
        while (count) {
          budget.Step(); const auto id = path[--count];
          const auto seed = roots[id.value];
          // Cut the whole aggregate's ancestry when it already exists at
          // the read. The call still reads the original binding, and nested
          // References inside the retained construction keep their own roots.
          // Discarded-prefix links propose ownership, unlike real operand
          // edges. An action completed before the enclosing member lookup
          // stays in its earlier statement, together with its literal inputs.
          if (root && (retained_construction(id, *root) || completed_prefix(id, *root))) root.reset();
          if (!root || (seed && seed != root && completion.BeforeReference(*seed, *root))) root = seed;
          // A retained result stays independent. An enclosing route must
          // prove both lookup order here and full coverage during replay.
          if (root && seed && seed != root && !enclosed_references.empty() &&
              enclosed_references[id.value].selections) {
            const auto before = MemberProperty(graph, plan, *root);
            const auto inner = MemberProperty(graph, plan, id);
            if (before && inner && !MemberReferenceInline(graph, plan, *root, *before) &&
                completion.NormalCompletionBefore(*before, *inner))
              enclosed_references[id.value].call = *root;
            else root = seed;
          }
          roots[id.value] = root; state[id.value] = Visit::kDone;
        }
      }
    }
    budget.Release(budget.ActiveBytes() - retained -
        enclosed_references.capacity() * sizeof(EnclosedReference));
    for (const auto root : roots) { budget.Step(); if (root) ++owner_starts[root->value+1]; }
    const auto order = SelectionOrder(graph, regions, budget);
    // A selection finished before the callee read is an earlier value of the
    // argument tree, already saved; it is no part of this Reference's interval.
    const auto member = [&](const SelectionRegion& region, OpId owner) {
      if (!roots[owner.value]) return false;
      // Scope is relative to the reference, not merely to a surrounding
      // conditional. A call inside an optional arm still owns its own linear
      // argument route; only a prefix of this same enclosing reference is
      // discharged by a separate conditional domain.
      if(proposed && region.prefix_parent && roots[region.prefix_parent->value] &&
          roots[region.prefix_parent->value]==roots[owner.value]) return false;
      const auto read = MemberProperty(graph, plan, *roots[owner.value]);
      return read && *read < region.branch;
    };
    for (const auto r: order) {
      budget.Step(); const auto& region = regions[r];
      const auto use = selection_use(region);
      if (!use) continue;
      const auto owner = std::get<OpId>(graph.uses[use->value].owner);
      if (member(region, owner)) ++region_starts[roots[owner.value]->value+1];
    }
    for (std::size_t i=1;i<owner_starts.size();++i) {
      budget.Step(); owner_starts[i]+=owner_starts[i-1]; region_starts[i]+=region_starts[i-1];
    }
    budget.Array(owners,owner_starts.back()); budget.Array(members,region_starts.back());
    std::vector<std::size_t> next_owner,next_region;
    budget.Array(next_owner,owner_starts.size()); budget.Array(next_region,region_starts.size());
    budget.Step(owner_starts.size()+region_starts.size());
    std::copy(owner_starts.begin(),owner_starts.end(),next_owner.begin());
    std::copy(region_starts.begin(),region_starts.end(),next_region.begin());
    for(std::size_t i=0;i<roots.size();++i) { budget.Step(); if(roots[i]) owners[next_owner[roots[i]->value]++]={static_cast<std::uint32_t>(i)}; }
    for(const auto r:order) {
      budget.Step(); const auto& region=regions[r]; const auto use=selection_use(region);
      if(!use) continue;
      const auto owner=std::get<OpId>(graph.uses[use->value].owner);
      if(member(region,owner)) members[next_region[roots[owner.value]->value]++]=r;
    }
  }
  std::span<const OpId> Owners(OpId call) const { return std::span{owners}.subspan(owner_starts[call.value],owner_starts[call.value+1]-owner_starts[call.value]); }
  std::span<const std::size_t> Regions(OpId call) const { return std::span{members}.subspan(region_starts[call.value],region_starts[call.value+1]-region_starts[call.value]); }
};
bool ReferenceRoute(const ValueProgram& graph, std::span<const SelectionRegion> regions,
    const ReferenceRouteIndex& references, const DomainIndex& index, OpId call,
    std::vector<const SelectionRegion*>& route, TreeCheckBudget& budget) {
  route.clear(); const auto members = references.Regions(call);
  if (members.empty()) return false;
  const auto linear = [&](WorkBlockId from, WorkBlockId to) {
    return from == to || (index.corridor[from.value] &&
        index.corridor[from.value] == index.corridor[to.value] &&
        index.position[from.value] < index.position[to.value]);
  };
  for (const auto r : members) {
    budget.Step(); const auto& region = regions[r];
    if (!route.empty() && !linear(route.back()->join, region.header)) return false;
    route.push_back(&region);
  }
  return linear(route.back()->join, graph.ops[call.value].block);
}
struct LinearReference {
  OpId call, first;
};
auto ReferencePosition(const ValueProgram& graph, const DomainIndex& index, OpId id) {
  const auto& op = graph.ops[id.value];
  return std::tuple{index.corridor[op.block.value].value_or(op.block),
      index.position[op.block.value], op.order};
}
bool LinearReferenceBounds(const ValueProgram& graph, const DomainIndex& index, OpId first, OpId call) {
  return index.Follows(graph.ops[first.value].block, graph.ops[call.value].block) &&
      ReferencePosition(graph, index, first) < ReferencePosition(graph, index, call);
}
void PublishReferenceFieldPrefixes(const ValueProgram& graph, EvaluationPlan& plan,
    const SelectionIndex& index, std::span<const ReferenceFieldPrefix> prefixes, TreeCheckBudget& budget) {
  if (prefixes.empty()) return;
  auto& fields = plan.literal_fields;
  if (fields.commits.empty()) {
    budget.Array(fields.fields, graph.ops.size());
    budget.Array(fields.prefix_fields, graph.ops.size());
    budget.Array(fields.commits, graph.ops.size());
  }
  for (const auto [field, root] : prefixes) {
    budget.Step();
    const auto allocation = *index.fields[field.value];
    fields.commits[allocation.value] = plan.logical_objects[allocation.value];
    auto& range = fields.fields[field.value];
    if (!range.count) range.first = fields.prefixes.size();
    Require(range.first + range.count == fields.prefixes.size() && !fields.prefix_fields[root.value]);
    AppendScratch(fields.prefixes, root, budget);
    ++range.count;
    fields.prefix_fields[root.value] = field;
  }
}
void BuildLinearLiteralReferences(const ValueProgram& graph, EvaluationPlan& plan, TreeCheckBudget& budget) {
  // Only staged literals can contribute definitions to ReferenceObject.
  // Leave already placed literals on the ordinary argument route.
  if (std::none_of(plan.literals->objects.begin(), plan.literals->objects.end(), [&](const auto& literal) {
        budget.Step(); return literal.form == LiteralForm::kStatements;
      })) return;
  bool unmet = false;
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step(); const OpId call{i};
    if (const auto property = MemberProperty(graph, plan, call);
        property && !MemberReferenceInline(graph, plan, call, *property)) { unmet = true; break; }
  }
  if (!unmet) return;
  const auto active = budget.ActiveBytes();
  std::size_t retained = 0;
  {
    DomainIndex domain(graph, budget);
    const auto index = IndexSelections(graph, plan, {}, budget, domain);
    const ReferenceRouteIndex references(graph, plan, {}, index, budget, ReferenceSelections::kPublished, true, true);
    std::vector<LinearReference> candidates;
    budget.Array(candidates, graph.ops.size()); candidates.clear();
    for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); const OpId call{i};
      if (references.roots[i] != call) continue;
      const auto property = MemberProperty(graph, plan, call);
      if (property && !MemberReferenceInline(graph, plan, call, *property) &&
          LinearReferenceBounds(graph, domain, *property, call))
        candidates.push_back({call, *property});
    }
    std::sort(candidates.begin(), candidates.end(), [&](const auto& a, const auto& b) {
      budget.Step(); return ReferencePosition(graph, domain, a.call) < ReferencePosition(graph, domain, b.call);
    });
    std::vector<Interval> intervals; budget.Array(intervals, graph.ops.size());
    const std::vector<SelectionBlock> used;
    std::vector<std::pair<OpId, UseId>> selected;
    std::vector<ReferenceFieldPrefix> prefixes;
    budget.Admit(graph.ops.size(), sizeof(decltype(selected)::value_type)); selected.reserve(graph.ops.size());
    budget.Admit(selected.capacity() - graph.ops.size(), sizeof(decltype(selected)::value_type));
    std::optional<OpId> previous;
    for (const auto [call, first] : candidates) {
      budget.Step();
      // Each offered interval is scanned at most once. Interleaved roots
      // require a common enclosing owner in the reference dependency forest.
      if (previous && ReferencePosition(graph, domain, *previous) >= ReferencePosition(graph, domain, first)) continue;
      ConstructionMembers construction;
      const auto owners = references.Owners(call);
      const auto object = ReferenceObject(graph, plan, index, owners, construction, budget);
      if (!object || std::any_of(object->allocations.begin(), object->allocations.end(), [&](OpId id) {
            budget.Step(); return (!plan.logical_objects.empty() && plan.logical_objects[id.value]) ||
                !LinearReferenceBounds(graph, domain, id, call) ||
                ReferencePosition(graph, domain, id) < ReferencePosition(graph, domain, first);
          })) continue;
      previous = call;
      selected.clear();
      prefixes.clear();
      const bool proved = Domain(graph, plan, index, {}, intervals, domain, used, budget,
          object, owners, call, first).Build(selected, {}, &prefixes);
      if (!proved || std::none_of(selected.begin(), selected.end(), [&](const auto& operand) {
            budget.Step(); return operand.first == first && operand.second == graph.ops[call.value].first_use;
          })) continue;
      const auto before_publication = budget.ActiveBytes();
      if (plan.logical_values.empty()) budget.Array(plan.logical_values, graph.values.size());
      if (plan.logical_objects.empty()) budget.Array(plan.logical_objects, graph.ops.size());
      if (plan.linear_reference_operands.empty()) {
        budget.Array(plan.linear_reference_operands, graph.ops.size());
        const auto capacity = plan.logical_reference_routes.size() + candidates.size();
        budget.Admit(capacity, sizeof(LogicalReferenceRoute)); plan.logical_reference_routes.reserve(capacity);
        budget.Admit(plan.logical_reference_routes.capacity() - capacity, sizeof(LogicalReferenceRoute));
      }
      plan.logical_reference_routes.push_back({call, {}, true});
      for (const auto allocation : object->allocations) {
        budget.Step(); const auto& literal = plan.literals->objects[*index.objects[allocation.value]];
        plan.logical_objects[allocation.value] = plan.literals->definitions[literal.first + literal.count - 1];
        plan.operations[allocation.value] = {EvaluationKind::kInline, index.object_consumers[allocation.value], {}};
      }
      for (const auto field : object->definitions) {
        budget.Step(); plan.operations[field.value] = {EvaluationKind::kInitializer, {}, {}};
      }
      for (const auto& [producer, use] : selected) {
        budget.Step(); plan.operations[producer.value] = {EvaluationKind::kInline, use, {}};
        plan.linear_reference_operands[producer.value] = use;
      }
      PublishReferenceFieldPrefixes(graph, plan, index, prefixes, budget);
      retained += budget.ActiveBytes() - before_publication;
    }
    if (!plan.linear_reference_operands.empty()) {
      std::sort(plan.logical_reference_routes.begin(), plan.logical_reference_routes.end(),
          [&](const auto& a, const auto& b) { budget.Step(); return a.call < b.call; });
    }
  }
  budget.Release(budget.ActiveBytes() - active - retained);
}
// Scoped prefixes are separate evaluation domains inside a containing arm.
// Seed their ownership from selection membership in the reference interval.
// A selection can feed a later call without moving its completed prefix
// across the callee read. The ancestry forest alone also links such values.
struct ReferencePrefixIndex {
  std::vector<std::size_t> starts, members;
  std::vector<std::optional<std::size_t>> branches;
  // The nearest Reference interval, including its contained prefixes.
  std::vector<std::optional<OpId>> routed;
  ReferencePrefixIndex(const ValueProgram& graph, std::span<const SelectionRegion> regions,
      const ReferenceRouteIndex& references, TreeCheckBudget& budget) {
    bool needed=false;
    for(const auto& region:regions) {budget.Step(); if(region.prefix_parent) needed=true;}
    if(!needed)return;
    budget.Array(branches, graph.ops.size());
    budget.Array(routed, regions.size());
    budget.Array(starts, graph.ops.size()+1);
    for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); const OpId call{i};
      for (const auto region : references.Regions(call)) {
        budget.Step(); routed[region] = call;
      }
    }
    for(std::size_t i=0;i<regions.size();++i) {budget.Step(); branches[regions[i].branch.value]=i;}
    const auto order=SelectionOrder(graph,regions,budget);
    for(auto it=order.rbegin();it!=order.rend();++it) {
      budget.Step(); const auto i=*it; const auto& region=regions[i];
      const auto parent=region.prefix_parent?region.prefix_parent:region.parent;
      if (!parent) continue;
      Require(branches[parent->value].has_value());
      const auto enclosing = routed[*branches[parent->value]];
      // The enclosing call observes this prefix. If a nested call owns the
      // prefix's interval, its own operands use that nearer Reference.
      if (!routed[i]) routed[i] = enclosing;
      if (region.prefix_parent && enclosing) ++starts[enclosing->value+1];
    }
    for(std::size_t i=1;i<starts.size();++i) {budget.Step(); starts[i]+=starts[i-1];}
    budget.Array(members,starts.back());
    std::vector<std::size_t> next; budget.Array(next,starts.size());
    budget.Step(starts.size()); std::copy(starts.begin(),starts.end(),next.begin());
    for (const auto i : order) {
      budget.Step();
      const auto parent = regions[i].prefix_parent;
      if (!parent) continue;
      if (const auto enclosing = routed[*branches[parent->value]]) members[next[enclosing->value]++] = i;
    }
  }
  std::span<const std::size_t> For(OpId call) const {
    if(starts.empty())return {};
    return std::span(members).subspan(starts[call.value],starts[call.value+1]-starts[call.value]);
  }
  std::optional<ValueId> EnclosedKeep(const ValueProgram& graph, std::span<const SelectionRegion> regions,
      const SelectionIndex& index, const SelectionRegion& prefix) const {
    Require(prefix.prefix_parent && branches[prefix.prefix_parent->value]);
    const auto& use = index.consumers[prefix.branch.value];
    if (!use.keep || !use.edge) return {};
    const auto* phi = std::get_if<ValueId>(&graph.uses[use.keep->value].owner);
    if (!phi) return {};
    const auto& enclosing = regions[*branches[prefix.prefix_parent->value]];
    if (*phi == enclosing.merged) return *phi;
    // Consecutive prefixes of one reference arm seal together. The existing
    // scoped continuation owns the intervening test and this exact keep
    // edge. Being in the same arm alone cannot make a sibling phi available.
    const auto next = index.continuations[prefix.branch.value];
    if (next && index.IsScopedContinuation(prefix.branch) &&
        regions[*next].prefix_parent == prefix.prefix_parent && regions[*next].merged == *phi)
      return *phi;
    return {};
  }
  bool OwnsNested(std::size_t region, OpId call, OpId owner,
      const ReferencePrefixIndex* alternate) const {
    // Membership in For(call) already places this prefix in that call's
    // selected arm. Its published inner call may own the literal containing
    // the occurrence even when the enclosing interval owns no literal.
    return owner != call && (routed[region] == owner ||
        (alternate && alternate->routed[region] == owner));
  }
};
// The outer Reference owns the arm, but a scoped operand can cross another
// selection in that arm before reaching its eager consumer. Replay the
// existing selection continuation as one interval, with all operands still
// checked at their original uses.
class ReferencePrefixIntervals {
 public:
  void Add(std::size_t region, std::size_t count, bool independent, TreeCheckBudget& budget) {
    if (owners_.empty()) budget.Array(owners_, count);
    owners_[region].kind = independent ? Kind::kIndependent : Kind::kRequired;
    AppendScratch(members_, region, budget);
  }
  void Clear(TreeCheckBudget& budget) {
    for (const auto member : members_) { budget.Step(); owners_[member] = {}; }
    members_.clear();
  }
  bool Owns(std::size_t region) const {
    // Every prefix may already belong to an inner call. In that case Add
    // never allocated the table and this interval claimed no regions.
    return !owners_.empty() && owners_[region].kind == Kind::kClaimed;
  }

  template<typename Check>
  bool Each(const ValueProgram& graph, const EvaluationPlan& plan,
      std::span<const SelectionRegion> regions, const SelectionIndex& index,
      const DomainIndex& domain, TreeCheckBudget& budget, Check check) {
    const auto closes = [&](const SelectionRegion& region) {
      const auto use = index.consumers[region.branch.value].InlineUse();
      const auto consumer = LogicalOwner(graph, plan, use, region.branch);
      return domain.Follows(region.join, graph.ops[consumer.value].block);
    };
    for (const auto member : members_) {
      budget.Step();
      const auto& region = regions[member];
      if (!index.IsScopedContinuation(region.branch) || closes(region)) continue;
      const auto next = index.continuations[region.branch.value];
      if (!next || owners_[*next].kind == Kind::kAbsent) continue;
      if (owners_[*next].has_predecessor) return false;
      owners_[member].continues = true;
      owners_[*next].has_predecessor = true;
    }
    for (const auto member : members_) {
      budget.Step();
      if (owners_[member].has_predecessor) continue;
      route_.clear();
      std::optional<std::size_t> next = member;
      while (next) {
        budget.Step();
        const auto& region = regions[*next];
        auto& owner = owners_[*next];
        if (!route_.empty() || owner.kind == Kind::kRequired) {
          owner.kind = Kind::kClaimed;
          AppendScratch(route_, &region, budget);
        }
        next = owner.continues ? index.continuations[region.branch.value] : std::nullopt;
      }
      if (!route_.empty() && (!closes(*route_.back()) ||
          !check(std::span<const SelectionRegion* const>{route_}))) return false;
    }
    return std::ranges::none_of(members_, [&](auto member) {
      budget.Step(); return owners_[member].kind == Kind::kRequired;
    });
  }

 private:
  enum class Kind : std::uint8_t { kAbsent, kIndependent, kRequired, kClaimed };
  struct Owner {
    Kind kind = Kind::kAbsent;
    bool continues = false, has_predecessor = false;
  };
  std::vector<Owner> owners_;
  std::vector<std::size_t> members_;
  std::vector<const SelectionRegion*> route_;
};
std::vector<std::optional<OpId>> ReferenceBranchOwners(const EvaluationPlan& plan, TreeCheckBudget& budget) {
  std::vector<std::optional<OpId>> owners;
  if (plan.logical_reference_routes.empty()) return owners;
  budget.Array(owners, plan.operations.size());
  for (const auto& route : plan.logical_reference_routes) {
    budget.Step();
    for (const auto branches : {std::span(route.branches), std::span(route.prefixes)})
      for (const auto branch : branches) {
        budget.Step();
        Require(branch.value < owners.size() && !owners[branch.value]);
        owners[branch.value] = route.call;
      }
  }
  return owners;
}
std::vector<std::uint8_t> IndexEnclosingReferences(std::span<const SelectionRegion> regions,
    const ReferenceRouteIndex& plain, const ReferenceRouteIndex& literals, TreeCheckBudget& budget) {
  std::vector<std::uint8_t> enclosing;
  for (const auto member : literals.members) {
    budget.Step();
    const auto branch = regions[member].branch;
    const auto inner = plain.roots[branch.value];
    const auto outer = literals.roots[branch.value];
    if (!inner || !outer || inner == outer || plain.Regions(*inner).empty()) continue;
    if (enclosing.empty()) budget.Array(enclosing, plain.roots.size());
    enclosing[outer->value] = 1;
  }
  return enclosing;
}
std::vector<OpId> ReferenceSchedule(const ValueProgram& graph, std::span<const SelectionRegion> regions,
    const ReferenceRouteIndex& plain, const ReferenceRouteIndex& literals,
    const ReferencePrefixIndex& plain_prefixes, const ReferencePrefixIndex& literal_prefixes,
    TreeCheckBudget& budget) {
  std::vector<OpId> order;
  budget.Array(order, graph.ops.size()); order.clear();
  const auto active = budget.ActiveBytes();
  {
    const auto enclosing = IndexEnclosingReferences(regions, plain, literals, budget);
    const auto preferred = [&](std::size_t i) { return !enclosing.empty() && enclosing[i]; };
    if (std::ranges::none_of(regions, [&](const auto& region) {
          budget.Step(); return !region.pending_references.empty();
        })) {
      for (const bool containing : {true, false}) {
        if (containing && enclosing.empty()) continue;
        for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
          budget.Step(); if (preferred(i) == containing) order.push_back({i});
        }
      }
    } else {
      // Count and index the actual callee prerequisites once. A nested route
      // can finish before every dependent call without rescanning control or
      // relying on operation IDs to encode execution order.
      const auto each_dependency = [&](const auto& visit) {
        for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
          budget.Step(); const OpId call{i};
          for (const auto members : {plain.Regions(call), literals.Regions(call),
                                     plain_prefixes.For(call), literal_prefixes.For(call)})
            for (const auto member : members) {
              budget.Step();
              for (const auto dependency : regions[member].pending_references) {
                budget.Step(); visit(call, dependency);
              }
            }
        }
      };
      std::vector<std::size_t> incoming, offsets, next;
      budget.Array(incoming, graph.ops.size());
      budget.Array(offsets, graph.ops.size() + 1);
      budget.Array(next, graph.ops.size());
      each_dependency([&](OpId call, OpId dependency) {
        ++incoming[call.value]; ++offsets[dependency.value + 1];
      });
      for (std::size_t i = 0; i < incoming.size(); ++i) {
        budget.Step();
        next[i] = offsets[i]; offsets[i + 1] += offsets[i];
      }
      std::vector<OpId> dependents;
      budget.Array(dependents, offsets.back());
      each_dependency([&](OpId call, OpId dependency) { dependents[next[dependency.value]++] = call; });
      // Prefer the enclosing argument when both proposals are ready. A
      // prerequisite still runs first. Reuse the finished dependency cursors
      // for two FIFO ready lists, preserving the order within each priority.
      const auto end = graph.ops.size();
      std::array heads{end, end}, tails{end, end};
      const auto enqueue = [&](std::size_t i) {
        const auto lane = preferred(i) ? 0 : 1;
        next[i] = end;
        if (tails[lane] == end) heads[lane] = i;
        else next[tails[lane]] = i;
        tails[lane] = i;
      };
      for (std::size_t i = 0; i < incoming.size(); ++i) {
        budget.Step(); if (!incoming[i]) enqueue(i);
      }
      while (heads[0] != end || heads[1] != end) {
        budget.Step();
        const auto lane = heads[0] != end ? 0 : 1;
        const OpId call{static_cast<std::uint32_t>(heads[lane])};
        heads[lane] = next[call.value];
        if (heads[lane] == end) tails[lane] = end;
        order.push_back(call);
        for (std::size_t edge = offsets[call.value]; edge < offsets[call.value + 1]; ++edge) {
          budget.Step(); const auto dependent = dependents[edge];
          if (!--incoming[dependent.value]) enqueue(dependent.value);
        }
      }
    }
  }
  budget.Release(budget.ActiveBytes() - active);
  return order;
}
struct JointReferenceObligation {
  ValueId value;
  std::optional<OpId> call;
};

// A local joint domain needs availability on every incoming keep edge. A
// pending reference needs that joint proof only when its operand interval
// includes the selected value's evaluation. An already available Phi can be
// read there with its ordinary incoming assignments still in place.
std::vector<std::uint8_t> LocalJointDomains(const ValueProgram& graph,
    std::span<const JointSelectionUse> proofs, TreeCheckBudget& budget,
    std::span<JointReferenceObligation> references = {}, const EvaluationPlan* plan = nullptr) {
  Require(references.empty() || (references.size() == proofs.size() && plan));
  std::vector<std::uint8_t> eligible;
  budget.Array(eligible, proofs.size());
  const auto retained = budget.ActiveBytes();
  {
    std::optional<ValueFlowProof> availability;
    std::vector<OpId> keep_calls;
    if (!references.empty()) {
      // Only a joint keep can require the saved prefix and later predicates
      // to seal together. Leave standalone save proposals to their existing
      // local-domain check.
      for (const auto& proof : proofs) {
        budget.Step();
        if (proof.snapshot) continue;
        if (const auto* reference = std::get_if<JointReferenceOwner>(&proof.owner))
          AppendScratch(keep_calls, reference->call, budget);
      }
      budget.Step(keep_calls.size() * std::bit_width(keep_calls.size()));
      std::sort(keep_calls.begin(), keep_calls.end());
    }
    const auto dominators = [&]() -> const DominatorTree& {
      return NormalSelectionDominators(graph, budget, availability);
    };
    for (std::size_t i = 0; i < proofs.size(); ++i) {
      budget.Step();
      const auto& proof = proofs[i];
      const auto* phi = std::get_if<PhiDefinition>(&graph.values[proof.value.value].origin);
      eligible[i] = proof.snapshot;
      if (!proof.snapshot) {
        Require(phi != nullptr);
        const auto kept = std::get<ValueId>(graph.uses[proof.keep.value].owner);
        const auto target = std::get<PhiDefinition>(graph.values[kept.value].origin).block;
        eligible[i] = dominators().Dominates({phi->block.value}, {target.value});
      }
      if (references.empty()) continue;
      auto& obligation = references[i];
      obligation.value = proof.value;
      const auto* reference = std::get_if<JointReferenceOwner>(&proof.owner);
      if (!reference) continue;
      obligation.call = reference->call;
      if (proof.snapshot) {
        budget.Step(std::bit_width(keep_calls.size()));
        if (!std::binary_search(keep_calls.begin(), keep_calls.end(), reference->call)) continue;
      }
      const auto property = MemberProperty(graph, *plan, reference->call);
      if (!property) continue;
      const auto& read = graph.ops[property->value];
      // An available incoming Phi supplies the tested and kept value as a
      // binding read. Its earlier evaluation belongs outside this Reference.
      // Across blocks use the same dominance proof as the local domain.
      const auto available = [&] {
        return (phi && phi->block == read.block) ||
            ValueAvailableAt(graph, dominators(), proof.value, read.block, read.order);
      };
      if (!proof.snapshot) {
        if (available()) obligation.call.reset();
        continue;
      }
      const auto* save = std::get_if<OpId>(&graph.uses[proof.keep.value].owner);
      if (!save) continue;
      const auto& first_save = graph.ops[save->value];
      const bool save_after_read = read.block == first_save.block ? read.order < first_save.order :
          ValueAvailableAt(graph, dominators(), *read.result, first_save.block, first_save.order);
      if (save_after_read && available()) {
        // Keep this value's ordinary incoming assignments. The proposed
        // save would otherwise fuse it across the original member read.
        obligation.call.reset();
        eligible[i] = 0;
      }
    }
  }
  budget.Release(budget.ActiveBytes() - retained);
  return eligible;
}
ConstructionSelection SealConstruction(const SelectionRegion& region, TreeCheckBudget& budget) {
  ConstructionSelection result{region.branch, {}};
  Require(!region.constructions.empty() && region.constructions.size() <= result.arms.size());
  for (std::size_t i = 0; i < region.constructions.size(); ++i) {
    budget.Step();
    const auto& arm = region.constructions[i];
    result.arms[i] = ConstructionArmInput{arm.entry, arm.input};
  }
  return result;
}

class ConstructionArmTrial {
 public:
  ConstructionArmTrial(EvaluationPlan& plan, ConstructionDependencies* dependencies, TreeCheckBudget& budget,
      std::span<const SelectionRegion> regions, std::span<std::uint8_t> independent,
      std::span<const DiscardedSelection> effects)
      : plan_(plan), dependencies_(dependencies), budget_(budget), regions_(regions), independent_(independent), effects_(effects) {}

  bool Ready(const ValueProgram& graph, const SelectionIndex& index, DomainIndex& domain,
      const SelectionRegion& selection, std::vector<Interval>& intervals, const std::vector<SelectionBlock>& used,
      OpId call, const ReferencePrefixIndex& prefixes) {
    if (!dependencies_ || dependencies_->Ready(selection)) return true;
    std::vector<ArmFrame> stack;
    AppendScratch(stack, Required(selection), budget_);
    const bool ready = [&] {
      while (!stack.empty()) {
        budget_.Step();
        auto& frame = stack.back();
        if (frame.arms.empty()) return false;
        if (frame.next_arm == frame.arms.size()) { stack.pop_back(); continue; }
        const auto& arm = frame.arms[frame.next_arm];
        if (!frame.route) {
          if (dependencies_->Ready(arm) && (frame.covered || dependencies_->Covers(arm, {}))) {
            ++frame.next_arm;
            continue;
          }
          TreeCheckBudget scratch(budget_.Remaining());
          auto route = FindConstructionArmRoute(graph, plan_, index, domain, regions_,
              *arm.selection, *arm.construction, scratch, true, effects_);
          budget_.Step(scratch.Work());
          budget_.Admit(scratch.Bytes(), 1);
          if (!route) { budget_.Release(scratch.Bytes()); return false; }
          frame.route_bytes = scratch.ActiveBytes();
          budget_.Release(scratch.Bytes() - frame.route_bytes);
          frame.route = std::move(route);
          if ((!frame.covered || !frame.route->effects.empty()) &&
              !dependencies_->Covers(arm, frame.route->effects)) return false;
        }
        if (frame.next_member < frame.route->selections.size()) {
          const auto& member = *frame.route->selections[frame.next_member++];
          if (plan_.logical_values[member.merged.value]) continue;
          if (!MemberReferencesReady(graph, plan_, member, budget_)) return false;
          // The route only visits selections whose original prefix owner is
          // this arm. Prove contained arms first in the same transaction.
          if (!dependencies_->Ready(member)) AppendScratch(stack, Required(member), budget_);
          continue;
        }
        if (!BuildArm(graph, index, domain, arm, *frame.route, intervals, used, call, prefixes)) return false;
        frame.route.reset();
        budget_.Release(frame.route_bytes);
        frame.route_bytes = 0;
        frame.next_member = 0;
        ++frame.next_arm;
      }
      return true;
    }();
    auto bytes = stack.capacity() * sizeof(ArmFrame);
    for (const auto& frame : stack) { budget_.Step(); bytes += frame.route_bytes; }
    std::vector<ArmFrame>{}.swap(stack);
    budget_.Release(bytes);
    return ready;
  }

  std::span<const ConstructionDependencies::Arm> Arms() const { return arms_; }
  void PublishEffects() {
    std::optional<OpId> field;
    std::size_t ordinal = 0;
    for (const auto& row : bound_) {
      budget_.Step();
      if (field != row.field) { field = row.field; ordinal = 0; }
      for (const auto& arm : row.selection->arms) {
        budget_.Admit(arm.roots.size(), sizeof(OpId)); budget_.Step(arm.roots.size());
      }
      AppendScratch(plan_.literal_fields.selections, LiteralFieldSelection{row.field, ordinal++, *row.selection}, budget_);
    }
  }

  void RollBack() {
    for (auto row = original_.rbegin(); row != original_.rend(); ++row) {
      budget_.Step();
      plan_.operations[row->operation.value] = row->placement;
      if (row->literal) plan_.logical_objects[row->operation.value] = row->literal_end;
      dependencies_->Refresh(row->operation);
      if (row->selection) {
        const auto& member = regions_[*row->selection];
        independent_[*row->selection] = 0;
        plan_.logical_values[member.merged.value].reset();
        dependencies_->Refresh(member.merged);
      }
    }
    if (new_objects_) {
      const auto bytes = plan_.logical_objects.capacity() * sizeof(plan_.logical_objects.front());
      std::vector<std::optional<OpId>>{}.swap(plan_.logical_objects);
      budget_.Release(bytes);
      new_objects_ = false;
    }
    if (dependencies_) dependencies_->ClearArmCredits();
    original_.clear(); arms_.clear(); bound_.clear();
  }

  void Release() {
    if (dependencies_) dependencies_->ClearArmCredits();
    const auto bytes = original_.capacity() * sizeof(Change) + arms_.capacity() * sizeof(ConstructionDependencies::Arm) +
        bound_.capacity() * sizeof(BoundFieldSelection);
    std::vector<Change>{}.swap(original_);
    std::vector<ConstructionDependencies::Arm>{}.swap(arms_);
    std::vector<BoundFieldSelection>{}.swap(bound_);
    budget_.Release(bytes);
  }

 private:
  struct ArmFrame {
    std::span<const ConstructionDependencies::Arm> arms;
    bool covered;
    std::size_t next_arm = 0, next_member = 0, route_bytes = 0;
    std::optional<ConstructionArmRoute> route;
  };

  ArmFrame Required(const SelectionRegion& selection) {
    const auto covered = dependencies_->CoveredArms(selection);
    return {covered.empty() && !effects_.empty() ? dependencies_->CandidateArms(selection) : covered, !covered.empty()};
  }

  bool BuildArm(const ValueProgram& graph, const SelectionIndex& index, DomainIndex& domain,
      const ConstructionDependencies::Arm& arm, const ConstructionArmRoute& route,
      std::vector<Interval>& intervals, const std::vector<SelectionBlock>& used,
      OpId call, const ReferencePrefixIndex& prefixes) {
    TreeCheckBudget scratch(budget_.Remaining());
    const bool ready = [&] {
      ConstructionMembers members;
      std::vector<std::pair<OpId, UseId>> selected;
      const auto object = ReferenceObject(graph, plan_, index, route.owners, members, scratch, arm.construction);
      std::vector<BoundFieldSelection> bound;
      scratch.Array(selected, route.owners.size());
      selected.clear();
      const bool admitted = BindDiscardedFields(graph, plan_, route, object, bound, scratch) &&
          Domain(graph, plan_, index, route.selections, intervals, domain, used, scratch,
            object, route.owners, route.tail, {}, nullptr, route.entry, route.path, bound).Build(selected);
      budget_.Step(scratch.Work());
      budget_.Admit(scratch.Bytes(), 1);
      if (!admitted) return false;
      if (object) {
        if (plan_.logical_objects.empty()) {
          budget_.Array(plan_.logical_objects, graph.ops.size());
          new_objects_ = true;
        }
        for (const auto allocation : object->allocations) {
          budget_.Step();
          const auto& literal = plan_.literals->objects[*index.objects[allocation.value]];
          const auto use = *index.object_consumers[allocation.value];
          Place(allocation, {ObjectPlacement(graph, index, allocation), use, {}},
              plan_.literals->definitions[literal.first + literal.count - 1]);
        }
        for (const auto field : object->definitions) Place(field, {EvaluationKind::kInitializer, {}, {}});
      }
      for (const auto& [op, use] : selected) Place(op, {EvaluationKind::kInline, use, {}});
      for (const auto* member : route.selections) {
        budget_.Step();
        if (plan_.logical_values[member->merged.value]) continue;
        const auto ordinal = static_cast<std::size_t>(member - regions_.data());
        OpEvaluation placement{EvaluationKind::kLogicalValue, index.consumers[member->branch.value].InlineUse(), {}};
        placement.copies_selection_arms = member->copy_arms;
        Place(member->branch, placement);
        original_.back().selection = ordinal;
        independent_[ordinal] = 1;
        plan_.logical_values[member->merged.value] = member->branch;
        dependencies_->Refresh(member->merged);
      }
      if (!dependencies_->Ready(arm)) {
        std::size_t prefix_bytes;
        bool covered;
        {
          std::vector<ConstructionDependencies::PendingPrefix> pending_prefixes;
          if (!prefixes.branches.empty()) for (const auto* member : route.selections) {
            budget_.Step();
            const auto i = static_cast<std::size_t>(member - regions_.data());
            if (prefixes.routed[i] != call) continue;
            for (const auto branch : member->arm_prefixes) {
              budget_.Step();
              const auto child = prefixes.branches[branch.value];
              if (!child) continue;
              const auto& prefix = regions_[*child];
              const auto& consumer = index.consumers[branch.value];
              // The enclosing Reference's prefix pass must check this exact
              // occurrence before the trial can publish. It keeps the value
              // only on the verified incoming edge of this member.
              if (prefix.prefix_parent != member->branch || !prefix.complete_phi ||
                  !consumer.InlineUse() || plan_.logical_values[prefix.merged.value] || !consumer.keep) continue;
              AppendScratch(pending_prefixes,
                  ConstructionDependencies::PendingPrefix{prefix.merged, member->merged, *consumer.keep}, budget_);
            }
          }
          covered = dependencies_->CoverArmDependencies(arm, route.selections, pending_prefixes);
          prefix_bytes = pending_prefixes.capacity() * sizeof(ConstructionDependencies::PendingPrefix);
        }
        budget_.Release(prefix_bytes);
        if (!covered) return false;
      }
      AppendScratch(arms_, arm, budget_);
      for (const auto& effect : bound) { budget_.Step(); AppendScratch(bound_, effect, budget_); }
      return true;
    }();
    budget_.Release(scratch.Bytes());
    return ready;
  }

  struct Change {
    OpId operation;
    OpEvaluation placement;
    bool literal;
    std::optional<OpId> literal_end;
    std::optional<std::size_t> selection;
  };

  void Place(OpId op, OpEvaluation placement, std::optional<OpId> literal_end = {}) {
    auto& previous = plan_.operations[op.value];
    AppendScratch(original_, Change{op, previous, literal_end.has_value(),
        literal_end ? plan_.logical_objects[op.value] : std::nullopt}, budget_);
    previous = placement;
    if (literal_end) plan_.logical_objects[op.value] = literal_end;
    dependencies_->Refresh(op);
  }

  EvaluationPlan& plan_;
  ConstructionDependencies* dependencies_;
  TreeCheckBudget& budget_;
  std::span<const SelectionRegion> regions_;
  std::span<std::uint8_t> independent_;
  std::span<const DiscardedSelection> effects_;
  std::vector<Change> original_;
  std::vector<ConstructionDependencies::Arm> arms_;
  std::vector<BoundFieldSelection> bound_;
  bool new_objects_ = false;
};

void RetainJointSelection(EvaluationPlan& plan, const JointSelectionUse& proof,
    const SelectionConsumer& consumer, TreeCheckBudget& budget) {
  budget.Admit(proof.predicates.size(), sizeof(UseId));
  plan.joint_selection_uses.push_back(proof);
  budget.Admit(plan.joint_selection_uses.back().predicates.capacity() - proof.predicates.size(), sizeof(UseId));
  if (consumer.saves_value) plan.saved_selections.push_back(proof.value);
}

// The backward interval walk emits each argument's roots in reverse order.
void PublishReferenceArgumentPrefixes(EvaluationPlan& plan, const ValueProgram& graph,
    std::span<const ReferenceArgumentPrefix> pending, TreeCheckBudget& budget) {
  if (pending.empty()) return;
  auto& prefixes = plan.argument_prefixes;
  if (prefixes.operands.empty()) {
    budget.Array(prefixes.operands, graph.uses.size());
    budget.Array(prefixes.owners, graph.ops.size());
  }
  for (std::size_t i = pending.size(); i != 0;) {
    const auto argument = pending[i - 1].argument;
    const auto first = prefixes.roots.size();
    Require(prefixes.For(argument).empty());
    do {
      budget.Step();
      const auto root = pending[--i].root;
      Require(!prefixes.Owns(root));
      prefixes.owners[root.value] = argument;
      AppendScratch(prefixes.roots, root, budget);
    } while (i && pending[i - 1].argument == argument);
    prefixes.operands[argument.value] = {first, prefixes.roots.size() - first, true};
  }
}

std::vector<SelectionRegion> CompleteReferenceRoutes(const ValueProgram& graph, EvaluationPlan& plan, TreeCheckBudget& budget,
    const ControlPlan& control, std::span<const std::uint8_t> local_domains,
    std::span<const SelectionConsumer> local_consumers, std::vector<ValueId>& local_joints,
    std::span<const std::optional<OpId>> module_peers, std::span<const SelectionRegion> discovered,
    const ClosedPureOperands& closed_operands, std::vector<ReferenceArgumentPrefix>& argument_prefixes,
    std::vector<ReferenceFieldPrefix>& field_prefixes) {
  std::size_t unmet=0;
  for(std::size_t i=0;i<graph.ops.size();++i) {
    budget.Step();const OpId call{static_cast<std::uint32_t>(i)};
    if(const auto property=MemberProperty(graph,plan,call);property && !MemberReferenceInline(graph,plan,call,*property))++unmet;
  }
  if(!unmet)return {};
  const auto proposals = FindJointSelectionUses(graph, plan, control, budget, discovered);
  // A sealed local selection can close the predicate or arm of a containing
  // Reference argument even when no phi has a joint predicate/keep use.
  // Discover on the updated placements once, with either source of evidence.
  if (proposals.empty() && local_domains.empty()) return {};
  std::vector<DiscardedSelection> effects;
  auto regions = FindSelectionExpressions(graph, control, plan, budget, nullptr,
      proposals, true, ConstructionArmDiscovery::kPendingReferences, &effects);
  DomainIndex domain_index(graph,budget);
  const auto index=IndexSelections(graph,plan,regions,budget,domain_index,proposals);
  const ReferenceRouteIndex plain_references(graph, plan, regions, index, budget,
      ReferenceSelections::kCandidates, false, false, CompletedReferences::kEnclosingOperand);
  const ReferenceRouteIndex literal_references(graph, plan, regions, index, budget,
      ReferenceSelections::kCandidates, true, false, CompletedReferences::kEnclosingOperand);
  const ReferencePrefixIndex plain_prefixes(graph,regions,plain_references,budget);
  const ReferencePrefixIndex literal_prefixes(graph,regions,literal_references,budget);
  std::optional<ConstructionDependencies> dependencies;
  auto reference_owned = ReferenceBranchOwners(plan, budget);
  if (reference_owned.empty()) budget.Array(reference_owned, graph.ops.size());
  std::vector<std::uint8_t> constructions, independent;
  std::vector<std::size_t> construction_rows;
  budget.Array(constructions, graph.ops.size()); budget.Array(independent, regions.size());
  for (const auto& selection : plan.construction_selections) { budget.Step(); constructions[selection.branch.value] = 1; }
  std::size_t construction_count = 0;
  for (const auto& region : regions) { budget.Step(); construction_count += !region.constructions.empty(); }
  if (construction_count) {
    dependencies.emplace(graph, plan, regions, closed_operands, budget, proposals, module_peers);
    const auto capacity = plan.construction_selections.size() + construction_count;
    budget.Admit(capacity, sizeof(ConstructionSelection)); plan.construction_selections.reserve(capacity);
    budget.Admit(plan.construction_selections.capacity() - capacity, sizeof(ConstructionSelection));
  }
  for (std::size_t i = 0; i < regions.size(); ++i) {
    budget.Step(); const auto& region = regions[i];
    const auto& local = local_consumers[region.branch.value];
    const auto& current = index.consumers[region.branch.value];
    independent[i] = !local_domains.empty() && local_domains[region.merged.value] &&
        !reference_owned[region.branch.value] && !plan.logical_values.empty() &&
        plan.logical_values[region.merged.value] == region.branch &&
        plan.operations[region.branch.value].kind == EvaluationKind::kLogicalValue &&
        local.InlineUse() == current.InlineUse() && local.keep == current.keep &&
        local.saves_value == current.saves_value && local.ScopedKeep() == current.ScopedKeep();
  }
  const auto publish = [&](const SelectionRegion& region) {
    if (!region.constructions.empty() && !constructions[region.branch.value]) {
      constructions[region.branch.value] = 1;
      if (!construction_rows.empty()) construction_rows[region.branch.value] = plan.construction_selections.size();
      plan.construction_selections.push_back(SealConstruction(region, budget));
    }
    if (dependencies) { dependencies->Refresh(region.branch); dependencies->Refresh(region.merged); }
  };
  std::vector<Interval> intervals;std::vector<SelectionBlock> used;
  std::vector<const SelectionRegion*> route;std::vector<std::pair<OpId,UseId>> selected;
  budget.Array(intervals,graph.ops.size());budget.Array(used,graph.blocks.size());
  budget.Array(route,regions.size());route.clear();budget.Array(selected,graph.ops.size());selected.clear();
  const auto previous_routes = plan.logical_reference_routes.size();
  const auto route_capacity=previous_routes+unmet;
  budget.Admit(route_capacity,sizeof(LogicalReferenceRoute));plan.logical_reference_routes.reserve(route_capacity);
  budget.Admit(plan.logical_reference_routes.capacity()-route_capacity,sizeof(LogicalReferenceRoute));
  enum class JointCommit : std::uint8_t { kNone, kReference, kLocalPrefix };
  std::vector<JointCommit> committed; budget.Array(committed, graph.values.size());
  std::vector<std::uint8_t> owned_branches; budget.Array(owned_branches, graph.ops.size());
  std::vector<std::uint8_t> replaced;
  std::vector<std::size_t> replayed;
  std::vector<OpId> enclosed;
  if (!plain_references.enclosed_references.empty() || !literal_references.enclosed_references.empty()) {
    budget.Array(replaced, graph.ops.size());
    budget.Array(replayed, graph.ops.size());
  }
  const auto owns_enclosed = [&](OpId owner, OpId call, bool literal) {
    const auto& inner = (literal ? literal_references : plain_references).enclosed_references;
    return !inner.empty() && inner[owner.value].call == call;
  };
  const auto order = ReferenceSchedule(graph, regions, plain_references, literal_references,
      plain_prefixes, literal_prefixes, budget);
  ReferencePrefixIntervals scoped_prefixes;
  for (const auto call : order) {
    budget.Step(); const auto i = call.value;
    const auto property=MemberProperty(graph,plan,call);
    if(!property || MemberReferenceInline(graph,plan,call,*property))continue;
    ConstructionMembers construction;
    std::optional<SelectedObject> object; bool literal=false; bool found=false;
    ConstructionArmTrial arm_trial(plan, dependencies ? &*dependencies : nullptr, budget, regions, independent, effects);
    for(const bool through:{false,true}) {
      const auto& references=through?literal_references:plain_references;
      const auto& prefixes = through ? literal_prefixes : plain_prefixes;
      if(references.roots[i]!=call || !ReferenceRoute(graph,regions,references,domain_index,call,route,budget))continue;
      enclosed.clear();
      const auto try_route = [&] {
        const auto ready = [&](const SelectionRegion& region) {
          return MemberReferencesReady(graph, plan, region, budget) &&
              arm_trial.Ready(graph, index, domain_index, region, intervals, used, call, prefixes);
        };
        if (!std::all_of(route.begin(), route.end(), [&](const auto* region) {
              budget.Step(); const auto owner = reference_owned[region->branch.value];
              return (!owner || owns_enclosed(*owner, call, through)) && ready(*region);
            })) return false;
        selected.clear();
        argument_prefixes.clear();
        field_prefixes.clear();
        {
          Domain domain(graph, plan, index, route, intervals, domain_index, used, budget,
              through ? &construction : nullptr, references.Owners(call), call, *property);
          object = domain.Construction();
          if ((through && !object) || !domain.Build(selected, {}, object ? &field_prefixes : nullptr, &argument_prefixes)) return false;
        }
        if(std::none_of(selected.begin(),selected.end(),[&](const auto& item){return item.first==*property && item.second==graph.ops[i].first_use;})) return false;
        const auto& alternate = through ? plain_prefixes : literal_prefixes;
        scoped_prefixes.Clear(budget);
        for(const auto r:prefixes.For(call)) {
          budget.Step(); const auto& prefix=regions[r];
          const auto owner = reference_owned[prefix.branch.value];
          if (owner && !owns_enclosed(*owner, call, through)) {
            if (!prefixes.OwnsNested(r, call, *owner, &alternate)) return false;
            continue;
          }
          if(!prefix.complete_phi || !index.consumers[prefix.branch.value].InlineUse() || !ready(prefix)) return false;
          scoped_prefixes.Add(r, regions.size(), independent[r], budget);
        }
        if (!scoped_prefixes.Each(graph, plan, regions, index, domain_index, budget, [&](auto scoped) {
          const auto& prefix = *scoped.back();
          return Domain(graph, plan, index, scoped, intervals, domain_index, used, budget).Build(
              selected, prefixes.EnclosedKeep(graph, regions, index, prefix));
        })) return false;
        if (references.enclosed_references.empty()) return true;
        // Replace an earlier call certificate only after replaying every
        // selection it owned. A partial enclosure keeps the earlier proof.
        const auto record = [&](const SelectionRegion& region) {
          budget.Step();
          const auto owner = reference_owned[region.branch.value];
          if (owner && owns_enclosed(*owner, call, through) && replayed[owner->value]++ == 0)
            AppendScratch(enclosed, *owner, budget);
        };
        for (const auto* region : route) record(*region);
        for (const auto r : prefixes.For(call)) if (scoped_prefixes.Owns(r)) record(regions[r]);
        bool complete = true;
        for (const auto inner : enclosed) {
          budget.Step();
          complete &= replayed[inner.value] == references.enclosed_references[inner.value].selections;
          replayed[inner.value] = 0;
        }
        return complete;
      };
      if (!try_route()) { arm_trial.RollBack(); continue; }
      literal=through;found=true;break;
    }
    for (const auto& owned : arm_trial.Arms()) {
      budget.Step();
      if (construction_rows.empty()) {
        budget.Array(construction_rows, graph.ops.size());
        for (std::size_t n = 0; n < plan.construction_selections.size(); ++n) {
          budget.Step(); construction_rows[plan.construction_selections[n].branch.value] = n;
        }
      }
      publish(*owned.selection);
      auto& selection = plan.construction_selections[construction_rows[owned.selection->branch.value]];
      const auto mark = std::ranges::find_if(selection.arms, [&](const auto& arm) {
        const auto* input = ConstructionInput(arm);
        return input && input->entry == owned.construction->entry && input->input == owned.construction->input;
      });
      Require(mark != selection.arms.end());
      *mark = ConstructionArmInterval{{owned.construction->entry, owned.construction->input}};
    }
    if (found) arm_trial.PublishEffects();
    arm_trial.Release();
    if(!found)continue;
    for (const auto inner : enclosed) {
      budget.Step(); replaced[inner.value] = 1;
    }
    PublishReferenceArgumentPrefixes(plan, graph, argument_prefixes, budget);
    if (object) {
      if (plan.logical_objects.empty()) budget.Array(plan.logical_objects, graph.ops.size());
      for (const auto allocation : object->allocations) {
        budget.Step(); const auto& literal = plan.literals->objects[*index.objects[allocation.value]];
        plan.logical_objects[allocation.value] = plan.literals->definitions[literal.first + literal.count - 1];
        plan.operations[allocation.value] = {ObjectPlacement(graph, index, allocation), index.object_consumers[allocation.value], {}};
      }
      for (const auto field : object->definitions) { budget.Step(); plan.operations[field.value] = {EvaluationKind::kInitializer, {}, {}}; }
    }
    PublishReferenceFieldPrefixes(graph, plan, index, field_prefixes, budget);
    if(plan.logical_values.empty())budget.Array(plan.logical_values,graph.values.size());
    LogicalReferenceRoute proof{call,{},literal};budget.Array(proof.branches,route.size());
    for(std::size_t j=0;j<route.size();++j) {
      budget.Step(); const auto& region = *route[j]; proof.branches[j] = region.branch;
      committed[region.merged.value] = JointCommit::kReference;
      owned_branches[region.branch.value] = 1;
      plan.logical_values[region.merged.value]=region.branch;
      plan.operations[region.branch.value]={EvaluationKind::kLogicalValue,index.consumers[region.branch.value].InlineUse(),{}};
      plan.operations[region.branch.value].copies_selection_arms = region.copy_arms;
      publish(region);
    }
    const auto& prefix_index=literal?literal_prefixes:plain_prefixes;
    const auto prefixes=prefix_index.For(call);
    std::size_t separate = 0, owned = 0;
    for (const auto r : prefixes) {
      budget.Step();
      if (const auto owner = reference_owned[regions[r].branch.value]; owner && !owns_enclosed(*owner, call, literal)) continue;
      if (scoped_prefixes.Owns(r)) ++owned;
      else ++separate;
    }
    budget.Array(proof.prefixes,owned); budget.Array(proof.independent_prefixes, separate);
    owned = 0; separate = 0;
    for (const auto r : prefixes) {
      budget.Step(); const auto& prefix=regions[r];
      if (const auto owner = reference_owned[prefix.branch.value]; owner && !owns_enclosed(*owner, call, literal)) continue;
      if (!scoped_prefixes.Owns(r)) {
        proof.independent_prefixes[separate++] = prefix.branch;
        if (committed[prefix.merged.value] == JointCommit::kNone)
          committed[prefix.merged.value] = JointCommit::kLocalPrefix;
        continue;
      }
      proof.prefixes[owned++] = prefix.branch;
      committed[prefix.merged.value] = JointCommit::kReference;
      owned_branches[prefix.branch.value] = 1;
      plan.logical_values[prefix.merged.value]=prefix.branch;
      plan.operations[prefix.branch.value]={EvaluationKind::kLogicalValue,index.consumers[prefix.branch.value].InlineUse(),{}};
      plan.operations[prefix.branch.value].copies_selection_arms = prefix.copy_arms;
      publish(prefix);
    }
    for (const auto branches : {std::span(proof.branches), std::span(proof.prefixes)})
      for (const auto branch : branches) { budget.Step(); reference_owned[branch.value] = call; }
    plan.logical_reference_routes.push_back(std::move(proof));
    for(const auto& [producer,use]:selected){budget.Step();plan.operations[producer.value]={EvaluationKind::kInline,use,{}}; if (dependencies) dependencies->Refresh(producer);}
    if (dependencies && object) {
      for (const auto allocation : object->allocations) dependencies->Refresh(allocation);
      for (const auto field : object->definitions) dependencies->Refresh(field);
    }
  }
  // Replacing an inner route can leave the route count unchanged.
  const bool published = plan.logical_reference_routes.size() != previous_routes;
  if (!replaced.empty()) std::erase_if(plan.logical_reference_routes, [&](const auto& route) {
    budget.Step();
    return replaced[route.call.value];
  });
  // Discovery stores descendants before their owner. Commit each original
  // forwarding edge with the containing reference route, never as a new phi
  // alias or as a verifier-error retry.
  for(std::size_t i=regions.size();i-- > 0;) {
    budget.Step();const auto& region=regions[i];
    if(!region.parent || !owned_branches[region.parent->value])continue;
    owned_branches[region.branch.value]=1;
    publish(region);
    if(region.forwarded) {
      plan.logical_values[region.merged.value]=region.branch;
      plan.operations[region.branch.value]={EvaluationKind::kLogicalValue,region.forwarded,{}};
      plan.operations[region.branch.value].copies_selection_arms = region.copy_arms;
    }
  }
  std::vector<std::uint8_t> existing; budget.Array(existing, graph.values.size());
  for (const auto& proof : plan.joint_selection_uses) { budget.Step(); existing[proof.value.value] = 1; }
  const auto joint_capacity = plan.joint_selection_uses.size() + proposals.size();
  const auto saved_capacity = plan.saved_selections.size() + proposals.size();
  budget.Admit(saved_capacity, sizeof(ValueId)); plan.saved_selections.reserve(saved_capacity);
  budget.Admit(plan.saved_selections.capacity() - saved_capacity, sizeof(ValueId));
  budget.Admit(joint_capacity,sizeof(JointSelectionUse));plan.joint_selection_uses.reserve(joint_capacity);
  budget.Admit(plan.joint_selection_uses.capacity()-joint_capacity,sizeof(JointSelectionUse));
  const auto previous_local = local_joints.size();
  for (const auto& proof : proposals) {
    budget.Step(); const auto owner = committed[proof.value.value];
    if (owner == JointCommit::kNone || existing[proof.value.value]) continue;
    const auto branch = *plan.logical_values[proof.value.value];
    const auto& consumer = index.consumers[branch.value];
    if (owner == JointCommit::kLocalPrefix && consumer.keep != proof.keep) continue;
    RetainJointSelection(plan, proof, consumer, budget);
    if (owner == JointCommit::kLocalPrefix) {
      // The enclosing route relied on this keep edge to rediscover its arm.
      // Keep the already checked local interval and retain its original
      // observations for the independent replay of both owners.
      if (local_joints.size() == local_joints.capacity()) {
        const auto capacity = local_joints.capacity();
        const auto next = capacity ? capacity * 2 : 1;
        budget.Admit(next, sizeof(ValueId));
        local_joints.reserve(next);
        budget.Admit(local_joints.capacity() - next, sizeof(ValueId));
        budget.Release(capacity * sizeof(ValueId));
      }
      local_joints.push_back(proof.value);
    }
  }
  if (local_joints.size() != previous_local) {
    budget.Step(local_joints.size() * std::bit_width(local_joints.size()));
    std::sort(local_joints.begin(), local_joints.end());
  }
  budget.Step(plan.joint_selection_uses.size() * std::bit_width(plan.joint_selection_uses.size()));
  std::sort(plan.joint_selection_uses.begin(), plan.joint_selection_uses.end(), [](const auto& a, const auto& b) { return a.value < b.value; });
  budget.Step(plan.saved_selections.size() * std::bit_width(plan.saved_selections.size()));
  std::sort(plan.saved_selections.begin(), plan.saved_selections.end());
  const auto effect_bytes = DiscardedSelectionsBytes(effects, budget);
  std::vector<DiscardedSelection>{}.swap(effects);
  budget.Release(effect_bytes);
  if (!published) return {};
  IndexLiteralFieldSelections(plan.literal_fields, budget);
  return regions;
}

void PublishJointOwners(EvaluationPlan& plan, std::span<const ValueId> local_values, TreeCheckBudget& budget) {
  if (plan.joint_selection_uses.empty()) return;
  // Either reference builder can absorb an already sealed local selection.
  // The final routes own that selection; independent prefixes stay local.
  const auto active = budget.ActiveBytes();
  {
    const auto reference_branches = ReferenceBranchOwners(plan, budget);
    auto local = local_values.begin();
    for (auto& proof : plan.joint_selection_uses) {
      budget.Step();
      while (local != local_values.end() && *local < proof.value) { budget.Step(); ++local; }
      const auto branch = *plan.logical_values[proof.value.value];
      auto& placement = plan.operations[branch.value];
      Require(placement.kind == EvaluationKind::kLogicalValue &&
          placement.logical_observations == LogicalObservations::kOrdinary);
      placement.logical_observations = LogicalObservations::kJoint;
      const auto call = reference_branches.empty() ? std::nullopt : reference_branches[branch.value];
      if (call) proof.owner = JointReferenceOwner{*call};
      else {
        Require(local != local_values.end() && *local == proof.value);
        proof.owner = JointLocalOwner{};
      }
    }
  }
  budget.Release(budget.ActiveBytes() - active);
}
}  // namespace
const PhaseSelectionOperand* FindPhaseSelectionOperand(const ValueProgram& graph, const EvaluationPlan& plan, OpId branch) {
  if (plan.flow != EvaluationFlow::kPhased || branch.value >= graph.ops.size()) return nullptr;
  const auto found = std::lower_bound(plan.phase_selections.begin(), plan.phase_selections.end(), branch,
      [](const auto& entry, OpId key) { return entry.branch < key; });
  return found != plan.phase_selections.end() && found->branch == branch ? &*found : nullptr;
}

bool PhasedLiteralOperand(const ValueProgram& graph, const EvaluationPlan& plan, OpId producer) {
  if (plan.flow != EvaluationFlow::kPhased || plan.logical_objects.empty() ||
      !plan.logical_objects[producer.value]) return false;
  const auto& placement = plan.operations[producer.value];
  if (placement.kind != EvaluationKind::kInline || !placement.consumer ||
      placement.consumer->value >= graph.uses.size()) return false;
  const auto& occurrence = graph.uses[placement.consumer->value];
  const auto* owner = std::get_if<OpId>(&occurrence.owner);
  return owner && occurrence.role == OperandRole::kStoredValue &&
      IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, *owner);
}
namespace {
const OpEvaluation* PhaseTransportOrigin(const ValueProgram& graph, const EvaluationPlan& plan, OpId id) {
  if (id.value >= plan.phase_transports.size() || !plan.phase_transports[id.value]) return nullptr;
  const auto& copy = graph.ops[id.value];
  if (copy.use_count != 1 || copy.first_use.value >= graph.uses.size()) return nullptr;
  // The copy carries the selected Phi. Its logical owner leads to the
  // proof row through the existing indexes, without a second transport map.
  const auto operand = ResolveEvaluationOperand(plan, graph.uses[copy.first_use.value].operand);
  const auto* carried = std::get_if<ValueId>(&operand);
  if (!carried || carried->value >= plan.logical_values.size()) return nullptr;
  const auto branch = plan.logical_values[carried->value];
  if (!branch) return nullptr;
  const auto* selection = FindPhaseSelectionOperand(graph, plan, *branch);
  return selection && selection->transport == id && selection->transport_origin
      ? &*selection->transport_origin : nullptr;
}
}  // namespace
bool CrossLogicalInline(const ValueProgram& graph, const EvaluationPlan& plan, OpId producer) {
  const auto& placement = plan.operations[producer.value];
  if (placement.kind != EvaluationKind::kInline || !placement.consumer ||
      placement.consumer->value >= graph.uses.size()) return false;
  if (producer.value < plan.normal_expressions.size() && plan.normal_expressions[producer.value]) return false;
  if (producer.value < plan.closed_expressions.size() && plan.closed_expressions[producer.value]) return false;
  if (producer.value < plan.linear_reference_operands.size() && plan.linear_reference_operands[producer.value])
    return true;
  if (plan.flow == EvaluationFlow::kPhased) {
    return PhasedLiteralOperand(graph, plan, producer) ||
        (producer.value < plan.phase_transports.size() && plan.phase_transports[producer.value]) ||
        (producer.value < plan.phase_references.size() && plan.phase_references[producer.value]);
  }
  const auto* owner = std::get_if<OpId>(&graph.uses[placement.consumer->value].owner);
  return owner && owner->value < graph.ops.size() && (graph.ops[owner->value].block != graph.ops[producer.value].block ||
      ArrayReferenceOperand(graph, plan, *placement.consumer));
}
OpEvaluation BeforeLogicalFusion(const ValueProgram& graph, const EvaluationPlan& plan, std::size_t operation) {
  const auto placement = BeforeResultComposition(plan, operation);
  if (placement.kind == EvaluationKind::kPredicateSnapshot) return {EvaluationKind::kRoot, {}, TemporaryReason::kMultipleUses};
  if (operation < plan.snapshot_operands.size() && plan.snapshot_operands[operation])
    return {EvaluationKind::kRoot, {}, TemporaryReason::kEffectSnapshot};
  if (!plan.logical_objects.empty() && plan.logical_objects[operation]) {
    // Completing the private definitions may leave the allocation at its
    // original root. Only an absorbed operand needs a reconstructed root.
    if (placement.kind == EvaluationKind::kRoot) return placement;
    return {EvaluationKind::kRoot, {}, TemporaryReason::kMultipleUses};
  }
  if (placement.kind == EvaluationKind::kInitializer &&
      IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, OpId{static_cast<std::uint32_t>(operation)}) &&
      !ArrayOwnsStagedField(graph, plan, OpId{static_cast<std::uint32_t>(operation)}))
    return {EvaluationKind::kRoot, {}, {}};
  if (FieldValue(graph, plan, OpId{static_cast<std::uint32_t>(operation)}))
    return {EvaluationKind::kRoot, {}, TemporaryReason::kEffectSnapshot};
  if (placement.kind == EvaluationKind::kLogicalValue) return {EvaluationKind::kRoot, {}, {}};
  if (const auto* original = PhaseTransportOrigin(graph, plan, OpId{static_cast<std::uint32_t>(operation)}))
    return *original;
  if (CrossLogicalInline(graph, plan, OpId{static_cast<std::uint32_t>(operation)})) {
    auto temporary = TemporaryReason::kCrossRegionValue;
    const OpId id{static_cast<std::uint32_t>(operation)};
    if (plan.flow == EvaluationFlow::kPhased && plan.literals &&
        operation < plan.phase_references.size() && plan.phase_references[operation] &&
        PhaseCorridors::Aggregate(graph.ops[operation].operation)) {
      const auto& objects = plan.literals->objects;
      const auto literal = std::lower_bound(objects.begin(), objects.end(), id,
          [](const auto& object, OpId target) { return object.allocation < target; });
      // The original phased census still includes the private definition
      // bases as uses. Only the verified argument forest absorbs them.
      if (literal != objects.end() && literal->allocation == id && literal->form == LiteralForm::kExpression)
        temporary = TemporaryReason::kMultipleUses;
    }
    if ((operation < plan.linear_reference_operands.size() && plan.linear_reference_operands[operation]) ||
        ArrayReferenceOperand(graph, plan, *placement.consumer)) {
      const auto* consumer = std::get_if<OpId>(&graph.uses[placement.consumer->value].owner);
      if (consumer && consumer->value < graph.ops.size() && graph.ops[consumer->value].block == graph.ops[operation].block)
        temporary = TemporaryReason::kEffectSnapshot;
    }
    return {EvaluationKind::kRoot, {}, temporary};
  }
  return placement;
}
void BuildLogicalValues(const ValueProgram& graph, EvaluationPlan& plan, TreeCheckBudget& budget,
    std::span<const std::optional<OpId>> module_peers, const ClassKeyOperands& class_keys,
    const ClosedPureOperands& closed_operands) {
  // Control ownership does not depend on tentative expression placement.
  // Borrow one verified plan across discovery and reference completion.
  std::optional<ControlPlan> owned_control;
  const auto* control = NormalSelectionControl(graph, plan, budget, owned_control);
  if (!control) return;
  auto joint_proposals = FindJointSelectionUses(graph, plan, *control, budget);
  // Preserve the value-ordered census when filtering the local proposals.
  std::vector<JointReferenceObligation> joint_origins;
  budget.Array(joint_origins, joint_proposals.size());
  auto local = LocalJointDomains(graph, joint_proposals, budget, joint_origins, &plan);
  std::size_t count = 0;
  for (std::size_t i = 0; i < joint_proposals.size(); ++i) {
    budget.Step();
    // Native fields need to discover their enclosing arm before the exact
    // scoped save can be checked. This is a proposal, not local admission.
    if (!local[i] && !std::holds_alternative<JointLiteralOwner>(joint_proposals[i].owner)) continue;
    if (count != i) {
      local[count] = local[i];
      joint_proposals[count] = std::move(joint_proposals[i]);
    }
    ++count;
  }
  joint_proposals.resize(count);
  const auto regions = FindSelectionExpressions(graph, *control, plan, budget, nullptr,
      joint_proposals, true, ConstructionArmDiscovery::kCandidates);
  if (regions.empty()) return;
  std::optional<ConstructionDependencies> construction_dependencies;
  std::vector<std::uint8_t> construction_published;
  std::vector<std::uint8_t> local_domains;
  std::size_t construction_count = 0;
  for (const auto& region : regions) { budget.Step(); construction_count += !region.constructions.empty(); }
  if (construction_count) {
    construction_dependencies.emplace(graph, plan, regions, closed_operands, budget, joint_proposals, module_peers);
    budget.Array(construction_published, graph.ops.size());
    budget.Admit(construction_count, sizeof(ConstructionSelection)); plan.construction_selections.reserve(construction_count);
    budget.Admit(plan.construction_selections.capacity() - construction_count, sizeof(ConstructionSelection));
  }
  const auto construction_ready = [&](const SelectionRegion& region) {
    return !construction_dependencies || construction_dependencies->Ready(region);
  };
  const auto publish_construction = [&](const SelectionRegion& region) {
    if (!region.constructions.empty() && !construction_published[region.branch.value]) {
      construction_published[region.branch.value] = 1; plan.construction_selections.push_back(SealConstruction(region, budget));
    }
  };
  const auto publish_nested_constructions = [&] {
    if (!construction_count || plan.logical_values.empty()) return;
    const auto retained = budget.ActiveBytes();
    {
      const auto owned = IndexOwnedSelectionBranches(plan, regions, budget);
      for (std::size_t i = regions.size(); i-- > 0;) {
        budget.Step();
        const auto& region = regions[i];
        if (owned[region.branch.value]) publish_construction(region);
      }
    }
    budget.Release(budget.ActiveBytes() - retained);
  };
  const auto refresh = [&](const auto& object, const auto& route, const auto& selected) {
    if (!construction_dependencies) return;
    if (object) {
      for (const auto allocation : object->allocations) construction_dependencies->Refresh(allocation);
      for (const auto field : object->definitions) construction_dependencies->Refresh(field);
    }
    for (const auto* region : route) {
      construction_dependencies->Refresh(region->branch); construction_dependencies->Refresh(region->merged);
    }
    for (const auto& [producer, use] : selected) { (void)use; construction_dependencies->Refresh(producer); }
  };
  DomainIndex domain_index(graph, budget);
  const auto index = IndexSelections(graph, plan, regions, budget, domain_index, joint_proposals);
  SelectionDependencies prefixes(graph, regions, budget);
  std::vector<std::optional<std::size_t>> joint_values;
  std::vector<std::uint8_t> route_values;
  if (!joint_proposals.empty()) {
    budget.Array(joint_values, graph.values.size()); budget.Array(route_values, graph.values.size());
    for (std::size_t i = 0; i < joint_proposals.size(); ++i) { budget.Step(); joint_values[joint_proposals[i].value.value] = i; }
  }
  const auto joint_closure = [&](std::span<const SelectionRegion* const> route) {
    if (joint_proposals.empty()) return true;
    for (const auto* region : route) { budget.Step(); route_values[region->merged.value] = 1; }
    bool closed = true;
    for (const auto* region : route) {
      budget.Step(); const auto at = joint_values[region->merged.value]; if (!at) continue;
      const auto& proof = joint_proposals[*at];
      const auto& consumer = index.consumers[region->branch.value];
      if (!local[*at] && !consumer.ScopedKeep()) { closed = false; continue; }
      if (consumer.saves_value) continue;
      const auto target = std::get<ValueId>(graph.uses[proof.keep.value].owner);
      // Without a saved value, tests and keep must belong to a complete native
      // selection. Reaching its first predicate does not seal a partial phi.
      if (!route_values[target.value] && (plan.logical_values.empty() || !plan.logical_values[target.value])) closed = false;
    }
    for (const auto* region : route) { budget.Step(); route_values[region->merged.value] = 0; }
    return closed;
  };
  std::vector<Interval> intervals; std::vector<SelectionBlock> used;
  std::vector<std::uint8_t> attempted_chains;
  std::vector<std::pair<OpId, UseId>> selected; std::vector<const SelectionRegion*> route;
  budget.Array(intervals, graph.ops.size()); budget.Array(used, graph.blocks.size());
  budget.Array(attempted_chains, graph.ops.size());
  budget.Admit(graph.ops.size(), sizeof(std::pair<OpId, UseId>)); selected.reserve(graph.ops.size());
  budget.Admit(selected.capacity() - graph.ops.size(), sizeof(std::pair<OpId, UseId>));
  budget.Admit(regions.size(), sizeof(const SelectionRegion*)); route.reserve(regions.size());
  budget.Admit(route.capacity() - regions.size(), sizeof(const SelectionRegion*));
  for (const auto r : EvaluationOrder(graph, regions, index, budget)) {
    budget.Step(); const auto& region = regions[r];
    if (!index.consumers[region.branch.value].InlineUse() ||
        (index.consumers[region.branch.value].reference_only && !index.IsScopedContinuation(region.branch))) continue;
    if (!Available(graph, region, used) || !construction_ready(region)) continue;
    selected.clear(); route.clear();
    const auto* array = SelectedArrayRoute(graph, plan, index, domain_index, regions, region, route, budget);
    if (array) {
      if (!std::ranges::all_of(route, [&](const auto* member) {
            budget.Step(); return Available(graph, *member, used) && construction_ready(*member);
          }) ||
          !Domain(graph, plan, index, route, intervals, domain_index, used, budget, *array).Build(selected)) continue;
    } else {
      if (SelectedArrayInput(plan, *index.consumers[region.branch.value].InlineUse())) continue;
      route.assign(1, &region);
    }
    const auto prove_object = [&](ObjectRouteExtent extent) -> std::optional<SelectedObject> {
      route.resize(1);
      selected.clear();
      auto object = ObjectRoute(graph, plan, regions, index, used, route, budget, domain_index, extent);
      // The route may extend through later fields. Each construction arm
      // needs its own native dependency proof before publication.
      if (!object || !std::all_of(route.begin(), route.end(),
              [&](const auto* candidate) { return construction_ready(*candidate); })) return {};
      if (Domain(graph, plan, index, route, intervals, domain_index, used, budget, object).Build(selected))
        return object;
      // A sole consumer may still execute its own effects between the last
      // definition and the actual observation. Replay the same assembly
      // interval at its private boundary without moving it into that use.
      object = object->consumer ? OwnDefinitionRoute(graph, plan, index, *object) : std::nullopt;
      selected.clear();
      if (object && !Domain(graph, plan, index, route, intervals, domain_index, used, budget, object).Build(selected))
        object.reset();
      return object;
    };
    std::optional<SelectedObject> object;
    if (!array) {
      object = prove_object(ObjectRouteExtent::kGroup);
      if (!object && index.selection_fields[region.branch.value])
        object = prove_object(ObjectRouteExtent::kIndependentChild);
    }
    if (!object && !array) {
      // A construction-only use has no independent selection interval.
      if (index.RequiresConstruction(region.branch)) continue;
      selected.clear(); route.resize(1);
      if (!attempted_chains[region.branch.value]) {
        attempted_chains[region.branch.value] = 1;
        while (const auto next = index.continuations[route.back()->branch.value]) {
          budget.Step(); const auto& following = regions[*next];
          if (index.RequiresConstruction(following.branch) ||
              !index.consumers[following.branch.value].InlineUse() ||
              (index.consumers[following.branch.value].reference_only && !index.IsScopedContinuation(route.back()->branch)) ||
              attempted_chains[following.branch.value] || !Available(graph, following, used) || !construction_ready(following)) break;
          attempted_chains[following.branch.value] = 1; route.push_back(&following);
        }
      }
      if (index.consumers[route.back()->branch.value].reference_only) continue;
      if (!Domain(graph, plan, index, route, intervals, domain_index, used, budget).Build(selected)) {
        if (route.size() == 1 || index.consumers[region.branch.value].reference_only) continue;
        selected.clear(); route.resize(1);
        if (!Domain(graph, plan, index, route, intervals, domain_index, used, budget).Build(selected)) continue;
      }
    }
    if (!joint_closure(route) || !prefixes.Ready(route)) continue;
    if (object) {
      // The first retained base may have owned the allocation as a snapshot.
      // In a native literal that base is implicit, so restore its sole root.
      if (!object->consumer)
        plan.operations[object->allocation.value] = BeforeLogicalFusion(graph, plan, object->allocation.value);
      if (plan.logical_objects.empty()) budget.Array(plan.logical_objects, graph.ops.size());
      for (const auto allocation : object->allocations) {
        budget.Step(); const auto& literal = plan.literals->objects[*index.objects[allocation.value]];
        plan.logical_objects[allocation.value] = plan.literals->definitions[literal.first + literal.count - 1];
        if (allocation != object->allocation || object->consumer)
          plan.operations[allocation.value] = {ObjectPlacement(graph, index, allocation), index.object_consumers[allocation.value], {}};
      }
      for (const auto field : object->definitions) { budget.Step(); plan.operations[field.value] = {EvaluationKind::kInitializer, {}, {}}; }
    }
    if (plan.logical_values.empty()) budget.Array(plan.logical_values, graph.values.size());
    if (local_domains.empty()) budget.Array(local_domains, graph.values.size());
    for (const auto* selected_region : route) {
      budget.Step(); publish_construction(*selected_region); plan.logical_values[selected_region->merged.value] = selected_region->branch;
      local_domains[selected_region->merged.value] = 1;
      prefixes.Publish(*selected_region);
      plan.operations[selected_region->branch.value] = {EvaluationKind::kLogicalValue, index.consumers[selected_region->branch.value].InlineUse(), {}};
      used[selected_region->header.value].header = true;
      const auto consumer = *index.consumers[selected_region->branch.value].InlineUse();
      const auto owner = std::get<OpId>(graph.uses[consumer.value].owner);
      // The consumed join prefix ends at the domain's last included event.
      used[selected_region->join.value].prefix_end = array
          ? ScopedJoinPrefix(graph, selected_region->join, selected_region == route.back() ? ArrayTail(plan, *array) : owner)
          : selected_region == route.back() && !object
          ? InlineAncestors(graph, plan, owner, budget)
          : selected_region==route.back() && object ? ObjectTail(graph,*object)
          : index.IsScopedContinuation(selected_region->branch) ? ScopedJoinPrefix(graph, selected_region->join, owner)
          : std::optional{owner};
    }
    for (const auto& [producer, use] : selected) { budget.Step(); plan.operations[producer.value] = {EvaluationKind::kInline, use, {}}; }
    refresh(object, route, selected);
  }
  std::vector<ValueId> local_joint_values;
  const auto locally_sealed = [&](ValueId value) {
    if (joint_values.empty() || local_domains.empty() ||
        !local_domains[value.value] || !joint_values[value.value]) return false;
    const auto branch = *plan.logical_values[value.value];
    return index.consumers[branch.value].keep == joint_proposals[*joint_values[value.value]].keep;
  };
  bool pending_forwarding = false;
  for (const auto& region : regions) {
    budget.Step(); if (!region.forwarded) continue;
    Require(region.parent.has_value());
    const auto parent = std::get<ValueId>(graph.uses[region.forwarded->value].owner);
    // A speculative joint owner cannot transfer its child before its own
    // keep occurrence is sealed. Reference completion publishes any children
    // it later proves, using the same original incoming occurrence.
    if (!joint_values.empty() && joint_values[parent.value] &&
        (!locally_sealed(parent) || plan.logical_values[parent.value] != region.parent))
      continue;
    if (!pending_forwarding) pending_forwarding = !prefixes.PrefixesReady(*region.parent);
    if (plan.logical_values.empty()) budget.Array(plan.logical_values, graph.values.size());
    plan.logical_values[region.merged.value] = region.branch;
    plan.operations[region.branch.value] = {EvaluationKind::kLogicalValue, region.forwarded, {}};
  }
  // A member call may seal a prefix and its forwarded child together.
  // Keep proposals available to that proof, then restore ordinary edge
  // copies if a statement prefix prevents replay of the parent expression.
  const auto finish_forwarding = [&] {
    if (!pending_forwarding) return;
    for (const auto& region : regions) {
      budget.Step();
      if (region.prefix_parent && plan.operations[region.branch.value].kind == EvaluationKind::kLogicalValue)
        prefixes.Publish(region);
    }
    for (const auto& region : regions) {
      budget.Step();
      if (!region.forwarded || plan.logical_values[region.merged.value] != region.branch ||
          prefixes.PrefixesReady(*region.parent)) continue;
      auto& placement = plan.operations[region.branch.value];
      if (placement.consumer != region.forwarded) continue;
      placement = BeforeLogicalFusion(graph, plan, region.branch.value);
      plan.logical_values[region.merged.value].reset();
    }
  };
  const auto retain_initial_joints = [&](std::span<const std::uint8_t> reference_owned) {
    if (joint_proposals.empty() || (local_domains.empty() && plan.logical_reference_routes.empty())) return;
    // The same discoveries can be sealed by a local domain or by the first
    // Reference interval. Preserve the proved observations before later
    // discovery treats the already composed call as an independent value.
    budget.Admit(joint_proposals.size(), sizeof(JointSelectionUse));
    plan.joint_selection_uses.reserve(joint_proposals.size());
    budget.Admit(plan.joint_selection_uses.capacity() - joint_proposals.size(), sizeof(JointSelectionUse));
    budget.Admit(joint_proposals.size(), sizeof(ValueId)); local_joint_values.reserve(joint_proposals.size());
    budget.Admit(local_joint_values.capacity() - joint_proposals.size(), sizeof(ValueId));
    budget.Admit(joint_proposals.size(), sizeof(ValueId)); plan.saved_selections.reserve(joint_proposals.size());
    budget.Admit(plan.saved_selections.capacity() - joint_proposals.size(), sizeof(ValueId));
    for (const auto& proof : joint_proposals) {
      budget.Step();
      const auto branch = plan.logical_values[proof.value.value];
      if (!branch) continue;
      const auto& consumer = index.consumers[branch->value];
      if (consumer.keep != proof.keep) continue;
      const bool local_owner = !local_domains.empty() && local_domains[proof.value.value];
      const bool reference_owner = !reference_owned.empty() && reference_owned[branch->value];
      if (!local_owner && !reference_owner) continue;
      RetainJointSelection(plan, proof, consumer, budget);
      if (local_owner) local_joint_values.push_back(proof.value);
    }
  };
  std::size_t unmet = 0;
  for (std::size_t i=0;i<graph.ops.size();++i) {
    budget.Step(); const OpId call{static_cast<std::uint32_t>(i)};
    if (const auto property=MemberProperty(graph,plan,call); property && !MemberReferenceInline(graph,plan,call,*property)) ++unmet;
  }
  if (!unmet) {
    finish_forwarding();
    publish_nested_constructions();
    retain_initial_joints({});
    PublishJointOwners(plan, local_joint_values, budget);
    RetainProjectedSnapshotInputs(graph, plan, budget, class_keys, regions);
    return;
  }
  std::vector<std::uint32_t> pending_joint_calls;
  if (!joint_origins.empty()) {
    budget.Array(pending_joint_calls, graph.ops.size());
    for (const auto& [value, call] : joint_origins) {
      budget.Step();
      if (call && !locally_sealed(value)) ++pending_joint_calls[call->value];
    }
  }
  const auto closes_reference_joints = [&](OpId call) {
    if (pending_joint_calls.empty() || !pending_joint_calls[call.value]) return true;
    if (joint_values.empty()) return false;
    std::size_t covered = 0;
    for (const auto* region : route) {
      budget.Step();
      const auto joint = joint_values[region->merged.value];
      if (!joint || locally_sealed(region->merged) ||
          index.consumers[region->branch.value].keep != joint_proposals[*joint].keep) continue;
      // The original value-ordered census includes obligations that local
      // discovery could not admit. All of this call's pending uses must be
      // covered before the outer route can claim the inner call's interval.
      budget.Step(std::bit_width(joint_origins.size()) + 1);
      const auto origin = std::ranges::lower_bound(joint_origins, region->merged, {},
          &JointReferenceObligation::value);
      if (origin != joint_origins.end() && origin->value == region->merged && origin->call == call) ++covered;
    }
    return covered == pending_joint_calls[call.value] && joint_closure(route);
  };
  const ReferenceRouteIndex plain_references(graph, plan, regions, index, budget, ReferenceSelections::kKeepPrefixes);
  // An argument field can contain a selection whose consumer is another
  // member call. Its local interval may depend on the enclosing construction,
  // so propose it here before local publication. Domain proves the entire
  // reference interval and each literal definition before committing it.
  const ReferenceRouteIndex literal_references(graph, plan, regions, index, budget, ReferenceSelections::kCandidates, true);
  const ReferencePrefixIndex plain_prefixes(graph, regions, plain_references, budget);
  const ReferencePrefixIndex literal_prefixes(graph, regions, literal_references, budget);
  std::vector<SelectionBlock> empty_used; budget.Array(empty_used,graph.blocks.size());
  const auto enclosing = IndexEnclosingReferences(regions, plain_references, literal_references, budget);
  std::vector<std::uint8_t> reference_owned;
  budget.Array(reference_owned, graph.ops.size());
  std::vector<ReferenceArgumentPrefix> argument_prefixes;
  std::vector<ReferenceFieldPrefix> field_prefixes;
  // An argument literal can connect a nested Reference to an enclosing one.
  // Give the enclosing operand tree the first opportunity to prove the full
  // interval. An unsuccessful proposal leaves the ordinary inner route free.
  for (const bool containing : {true, false}) for (std::size_t i=0;i<graph.ops.size();++i) {
    budget.Step(); if ((!enclosing.empty() && enclosing[i]) != containing) continue;
    const OpId call{static_cast<std::uint32_t>(i)};
    const auto property=MemberProperty(graph,plan,call);
    if(!property || MemberReferenceInline(graph,plan,call,*property)) continue;
    // The plain consumer tree keeps every earlier decision; only when it fails
    // is the tree through a literal argument's fields tried.
    ConstructionMembers construction;
    std::optional<SelectedObject> object; bool literal=false; bool found=false;
    std::span<const std::size_t> independent;
    for (const bool through : {false, true}) {
      const auto& references = through ? literal_references : plain_references;
      if(references.roots[i]!=call || !ReferenceRoute(graph,regions,references,domain_index,call,route,budget)) continue;
      if (!std::all_of(route.begin(), route.end(), [&](const auto* region) {
            budget.Step(); return !reference_owned[region->branch.value] && construction_ready(*region);
          })) continue;
      independent = (through ? literal_prefixes : plain_prefixes).For(call);
      if (!std::all_of(independent.begin(), independent.end(), [&](const auto r) {
            budget.Step(); return !local_domains.empty() && local_domains[regions[r].merged.value] &&
                plan.logical_values[regions[r].merged.value] == regions[r].branch;
          }) || !closes_reference_joints(call)) continue;
      selected.clear();
      argument_prefixes.clear();
      field_prefixes.clear();
      Domain domain(graph, plan, index, route, intervals, domain_index, empty_used, budget,
          through ? &construction : nullptr, references.Owners(call), call, *property);
      object = domain.Construction();
      if ((through && !object) || !domain.Build(selected, {}, object ? &field_prefixes : nullptr, &argument_prefixes) ||
          std::ranges::none_of(selected, [&](const auto& item) {
            budget.Step();
            return item.first == *property && item.second == graph.ops[i].first_use;
          })) continue;
      literal = through; found = true; break;
    }
    if (!found) continue;
    PublishReferenceArgumentPrefixes(plan, graph, argument_prefixes, budget);
    if (object) {
      if (plan.logical_objects.empty()) budget.Array(plan.logical_objects, graph.ops.size());
      for (const auto allocation : object->allocations) {
        budget.Step(); const auto& literal = plan.literals->objects[*index.objects[allocation.value]];
        plan.logical_objects[allocation.value] = plan.literals->definitions[literal.first + literal.count - 1];
        plan.operations[allocation.value] = {ObjectPlacement(graph, index, allocation), index.object_consumers[allocation.value], {}};
      }
      for (const auto field : object->definitions) { budget.Step(); plan.operations[field.value] = {EvaluationKind::kInitializer, {}, {}}; }
    }
    PublishReferenceFieldPrefixes(graph, plan, index, field_prefixes, budget);
    LogicalReferenceRoute proof{call,{},literal};
    budget.Array(proof.independent_prefixes, independent.size());
    for (std::size_t j = 0; j < independent.size(); ++j) {
      budget.Step(); proof.independent_prefixes[j] = regions[independent[j]].branch;
    }
    budget.Admit(route.size(),sizeof(OpId)); proof.branches.reserve(route.size());
    budget.Admit(proof.branches.capacity()-route.size(),sizeof(OpId));
    for(const auto* region:route) {
      budget.Step();publish_construction(*region);proof.branches.push_back(region->branch);
      reference_owned[region->branch.value] = 1;
      // A reference-only member is committed by this route alone.
      if(plan.logical_values.empty())budget.Array(plan.logical_values,graph.values.size());
      plan.logical_values[region->merged.value]=region->branch;
      plan.operations[region->branch.value]={EvaluationKind::kLogicalValue,index.consumers[region->branch.value].InlineUse(),{}};
    }
    if (plan.logical_reference_routes.empty()) {
      budget.Admit(unmet,sizeof(LogicalReferenceRoute)); plan.logical_reference_routes.reserve(unmet);
      budget.Admit(plan.logical_reference_routes.capacity()-unmet,sizeof(LogicalReferenceRoute));
    }
    plan.logical_reference_routes.push_back(std::move(proof));
    for(const auto& [producer,use]:selected) {budget.Step();plan.operations[producer.value]={EvaluationKind::kInline,use,{}};}
    refresh(object, route, selected);
  }
  publish_nested_constructions();
  retain_initial_joints(reference_owned);
  construction_dependencies.reset();
  const auto completed = CompleteReferenceRoutes(graph, plan, budget, *control, local_domains,
      index.consumers, local_joint_values, module_peers, regions, closed_operands, argument_prefixes, field_prefixes);
  finish_forwarding();
  const auto prefix_bytes = argument_prefixes.capacity() * sizeof(ReferenceArgumentPrefix) +
      field_prefixes.capacity() * sizeof(ReferenceFieldPrefix);
  std::vector<ReferenceArgumentPrefix>{}.swap(argument_prefixes);
  std::vector<ReferenceFieldPrefix>{}.swap(field_prefixes);
  budget.Release(prefix_bytes);
  std::sort(plan.logical_reference_routes.begin(), plan.logical_reference_routes.end(), [&](const auto& a, const auto& b) {
    budget.Step(); return a.call < b.call;
  });
  PublishJointOwners(plan, local_joint_values, budget);
  // The last discovery can publish decisions absent from the earlier view.
  // Reuse its rows so the projected first-read check visits those decisions
  // with their actual owning reference and conditional children.
  RetainProjectedSnapshotInputs(graph, plan, budget, class_keys, regions, completed);
}
namespace {
std::optional<OpId> RetainedOperandProducer(const ValueProgram& graph, const EvaluationPlan& plan,
    UseId use) {
  const auto operand = ResolveEvaluationOperand(plan, graph.uses[use.value].operand);
  const auto* value = std::get_if<ValueId>(&operand);
  const auto* result = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
  return result ? std::optional{result->op} : std::nullopt;
}
std::optional<TemporaryReason> RetainLiteralInput(const ValueProgram& graph, const EvaluationPlan& plan,
    OpId definition, UseId use, OpId producer) {
  const auto& placement = plan.operations[producer.value];
  if (!placement.consumer || AssignmentProducer(plan, use) ||
      CrossLogicalInline(graph, plan, producer)) return {};
  if (plan.flow == EvaluationFlow::kNormal && placement.kind == EvaluationKind::kPredicateSnapshot &&
      placement.consumer->value < graph.uses.size()) {
    const auto* observer = std::get_if<OpId>(&graph.uses[placement.consumer->value].owner);
    // A write moved into the retained literal cannot provide its
    // own earlier save. A staged field of a nested value also has no
    // independent save here. Restore the original definition in either case.
    if (placement.consumer == use || (observer && IsStagedLiteral(&*plan.literals, *observer)))
      return TemporaryReason::kMultipleUses;
  }
  if (placement.consumer != use) return {};
  if (placement.kind != EvaluationKind::kInline) return {};
  // The verified private definition gives this RHS its original operand
  // occurrence. A native delayed literal may read the value from its original
  // evaluation point. The ordinary operand/effect verifier still checks the
  // restored root and all of its nested inputs.
  return graph.ops[producer.value].block == graph.ops[definition.value].block ?
      TemporaryReason::kEffectSnapshot : TemporaryReason::kCrossRegionValue;
}
bool KeepsFinalLiteralInput(const ValueProgram& graph, const EvaluationPlan& plan,
    OpId definition, UseId use, OpId last, OpId producer) {
  const auto& placement = plan.operations[producer.value];
  // A phased expression or a logical domain owns the original final operand.
  // Keep that interval intact. Independent ordinary operands can be saved.
  return definition == last && placement.kind == EvaluationKind::kInline && placement.consumer == use &&
      (plan.flow == EvaluationFlow::kPhased || CrossLogicalInline(graph, plan, producer));
}

// LiteralPlan checked private storage and activation lifetime, including uses
// via copies, phis and exceptions. A retained literal materializes at its last
// definition. Independent operand roots keep their original order. Earlier
// writes must have no observable effects once their operands are saved.
std::vector<std::optional<OpId>> IndexRetainedLiteralCommits(
    const ValueProgram& graph, const EvaluationPlan& plan, TreeCheckBudget& budget,
    const DominatorTree* phased_dominators, bool may_retain = false) {
  std::vector<std::optional<OpId>> definitions;
  if (!plan.literals) return definitions;
  const bool phased = plan.flow == EvaluationFlow::kPhased;
  const auto native_object = [&](const ObjectInit& object) {
    if (phased || object.form != LiteralForm::kStatements || !object.requires_native) return false;
    const auto* allocation =
        std::get_if<ValueObjectAllocation>(&graph.ops[object.allocation.value].operation);
    return allocation && !allocation->literal;
  };
  const auto candidate = [&](const ObjectInit& object) {
    const auto& placement = plan.operations[object.allocation.value];
    const bool ordinary = native_object(object);
    if ((!object.indexed_first && !ordinary) ||
        (!plan.logical_objects.empty() && plan.logical_objects[object.allocation.value] &&
         !RetainedLiteralAllocation(plan, object.allocation))) return false;
    if (placement.kind == EvaluationKind::kRoot) return placement.temporary && !placement.consumer;
    if (!ordinary || !may_retain || placement.kind != EvaluationKind::kPredicateSnapshot ||
        !placement.consumer) return false;
    // The first private write may host the allocation's initial save. Once
    // the construction moves to its last definition, that save is replaced
    // by the already verified retained construction binding.
    const auto& occurrence = graph.uses[placement.consumer->value];
    const auto* owner = std::get_if<OpId>(&occurrence.owner);
    if (!owner || occurrence.role != OperandRole::kBase) return false;
    for (const auto definition : std::span(plan.literals->definitions).subspan(object.first, object.count)) {
      budget.Step();
      if (definition == *owner) return true;
    }
    return false;
  };
  bool any = false;
  for (const auto& object : plan.literals->objects) {
    budget.Step(); any |= candidate(object);
  }
  if (!any) return definitions;

  const auto retained = budget.ActiveBytes();
  std::vector<std::optional<OpId>> completed;
  std::vector<std::optional<WorkBlockId>> commits;
  std::vector<std::uint8_t> caught;
  budget.Array(completed, graph.ops.size());
  if (phased) budget.Array(commits, graph.ops.size());
  else budget.Array(caught, graph.ops.size());
  for (const auto& object : plan.literals->objects) {
    budget.Step();
    if (object.indexed_first || native_object(object))
      completed[object.allocation.value] = plan.literals->definitions[object.first + object.count - 1];
  }
  DominatorTree normal_dominators;
  if (phased) {
    Require(phased_dominators && phased_dominators->nodes.size() == graph.blocks.size());
    for (std::size_t i = 0; i < graph.phases.size(); ++i) {
      budget.Step();
      const auto& phase = graph.phases[i];
      if (phase.phase == ExceptionPhase::kCommit && phase.operation)
        commits[phase.operation->value] = WorkBlockId{static_cast<std::uint32_t>(i)};
    }
  } else {
    for (const auto& exit : graph.exceptional_exits) {
      budget.Step();
      if (exit.handler) caught[exit.op.value] = 1;
    }
    auto checked = VerifyValueFlow(graph, budget.Remaining());
    if (const auto* error = std::get_if<ValueAvailabilityError>(&checked)) {
      if (*error == ValueAvailabilityError::kResourceLimit) throw EvaluationError::kResourceLimit;
      if (*error == ValueAvailabilityError::kWorkLimit) throw EvaluationError::kWorkLimit;
      throw EvaluationError::kInvalidGraph;
    }
    auto& proof = std::get<ValueFlowProof>(checked);
    budget.Admit(proof.allocated_bytes, 1); budget.Step(proof.work);
    normal_dominators = std::move(proof.dominators);
  }
  const auto& dominators = phased ? *phased_dominators : normal_dominators;
  constexpr auto kMaximumArrayLength = std::numeric_limits<std::uint32_t>::max();
  const auto earlier = [&](OpId before, const ValueOp& after) {
    const auto& first = graph.ops[before.value];
    const auto success = phased ? commits[before.value] : std::optional{first.block};
    return success && dominators.Dominates({success->value}, {after.block.value}) &&
        (first.block != after.block || first.order < after.order);
  };
  const auto movable_allocation = [&](OpId id) {
    const auto& op = graph.ops[id.value];
    if (!phased && caught[id.value]) return false;
    if (op.exceptional == ExceptionalCompletion::kImpossible) return true;
    // A checked buffered array only clones an internal literal. Its phased
    // exception edge remains in the original graph, but represents resource
    // failure alone. Moving the private allocation must still prove the
    // original order and availability of every language operand below.
    const auto& buffers = plan.literals->buffers;
    return IsSourceContract(plan.call_spread_contract) &&
        kSourceResourceFailures == ResourceFailureScope::kExcluded &&
        id.value < buffers.size() && buffers[id.value] && BufferedArrayAllocationOnly(op);
  };
  const auto movable_object_allocation = [&](OpId id) {
    const auto& op = graph.ops[id.value];
    // The pinned CREATEEMPTYOBJECT constructs a fresh ordinary object. Its
    // only possible failure is allocation, outside the source contract.
    return !caught[id.value] && IsSourceContract(plan.call_spread_contract) &&
        kSourceResourceFailures == ResourceFailureScope::kExcluded &&
        op.normal == LanguageEffect::kAllocation &&
        (op.before_throw == LanguageEffect::kNone || op.before_throw == LanguageEffect::kAllocation) &&
        op.exceptional != ExceptionalCompletion::kAlwaysThrow;
  };
  std::vector<OpId> execution_roots;
  for (const auto& object : plan.literals->objects) {
    budget.Step();
    if (!candidate(object) || !(object.indexed_first ? movable_allocation(object.allocation)
                                                    : movable_object_allocation(object.allocation))) continue;
    const auto last = *completed[object.allocation.value];
    const auto& commit = graph.ops[last.value];
    bool valid = true;
    auto prior = object.allocation;
    const auto input_available = [&](OpId id, UseId use) {
      if ((!object.indexed_first || (phased && id != last)) &&
          AssignmentProducer(plan, use)) return false;
      const auto operand = ResolveEvaluationOperand(plan, graph.uses[use.value].operand);
      const auto* value = std::get_if<ValueId>(&operand);
      if (!value) return true;
      if (!ValueAvailableAt(graph, dominators, *value, commit.block, commit.order)) return false;
      // The retained literal executes at the final write. Its final input
      // still reads the native iteration binding at the original occurrence.
      // Earlier fields need separate evidence across the interval they move.
      if (id == last &&
          RetainedEvaluationLifetime(graph, plan, *value) == EvaluationStorageLifetime::kIteration)
        return true;
      if ((!object.indexed_first || id != last) &&
          value->value < plan.logical_values.size() && plan.logical_values[value->value]) {
        const auto branch = *plan.logical_values[value->value];
        if (!SavedSelection(plan, *value) || plan.operations[branch.value].consumer == use) return false;
      }
      if (const auto* result = std::get_if<OpResult>(&graph.values[value->value].origin)) {
        const auto& placement = plan.operations[result->op.value];
        if (completed[result->op.value] && !earlier(*completed[result->op.value], commit)) return false;
        // The final definition keeps its existing expression owner and
        // exception corridor. Only operands of earlier definitions must
        // already have a retained binding when this statement executes.
        if (object.indexed_first && KeepsFinalLiteralInput(graph, plan, id, use, last, result->op)) return true;
        bool saved = placement.kind == EvaluationKind::kRoot;
        if (placement.kind == EvaluationKind::kPredicateSnapshot && placement.consumer &&
            placement.consumer->value < graph.uses.size()) {
          // The snapshot assignment is executed by its first operand's full
          // expression. Its consumer may be nested inside a preceding root.
          const auto* owner = std::get_if<OpId>(&graph.uses[placement.consumer->value].owner);
          if (placement.consumer != use && owner && owner->value < graph.ops.size()) {
            auto root = *owner;
            if (!phased && plan.operations[root.value].kind == EvaluationKind::kInline) {
              if (execution_roots.empty())
                execution_roots = IndexPhaseInlineRootsWithLiteralFields(graph, plan, budget);
              root = execution_roots[root.value];
              if (completed[root.value] || LiteralFieldPrefix(plan, root) ||
                  LiteralSelectionRoot(plan, root) || MemberUpdateIntrinsic(plan, root)) return false;
            }
            saved = plan.operations[root.value].kind == EvaluationKind::kRoot &&
                !IsStagedLiteral(&*plan.literals, root) &&
                earlier(root, commit);
          }
        }
        const bool retain = may_retain && RetainLiteralInput(graph, plan, id, use, result->op).has_value();
        if (!retain && (!saved || !placement.temporary)) return false;
      }
      return true;
    };
    for (std::uint32_t i = 0; i < object.count; ++i) {
      budget.Step();
      const auto id = plan.literals->definitions[object.first + i];
      const auto& op = graph.ops[id.value];
      if ((!phased && caught[id.value]) || !earlier(prior, op)) { valid = false; break; }
      prior = id;
      if (object.indexed_first) {
        const auto& step = plan.literals->indexed_commits[*object.indexed_first + i];
        if (step.after.offset > kMaximumArrayLength || !input_available(id, *step.value)) {
          valid = false;
          break;
        }
        continue;
      }
      if (const auto* computed = std::get_if<ValueComputedOwnWrite>(&op.operation)) {
        const UseId key{op.first_use.value + 1};
        // Unknown keys can call user code during coercion. The final
        // definition keeps that coercion at its original site.
        if (computed->kind != OwnWriteKind::kDefineField ||
            computed->name_setting != PropertyNameSetting::kNone ||
            (id != last && !CoercionPrimitive(graph, ResolveEvaluationOperand(plan, graph.uses[key.value].operand))) ||
            !input_available(id, key)) { valid = false; break; }
      } else {
        // RuntimeStOwnByName and RuntimeDefineField both install an enumerable,
        // writable, configurable own data property on this ordinary object.
        const auto* named = std::get_if<ValueOwnWrite>(&op.operation);
        if (!named || (named->kind != OwnWriteKind::kDefineField && named->kind != OwnWriteKind::kStore) ||
            named->name_setting != PropertyNameSetting::kNone) { valid = false; break; }
      }
      if (!input_available(id, UseId{op.first_use.value + op.use_count - 1})) { valid = false; break; }
    }
    if (!valid) continue;
    if (definitions.empty()) budget.Array(definitions, graph.ops.size());
    for (std::uint32_t i = 0; i < object.count; ++i) {
      budget.Step();
      definitions[plan.literals->definitions[object.first + i].value] = object.allocation;
    }
  }
  budget.Release(budget.ActiveBytes() - retained - definitions.capacity() * sizeof(definitions.front()));
  return definitions;
}
}  // namespace

void BuildRetainedLiteralCommits(const ValueProgram& graph, EvaluationPlan& plan, TreeCheckBudget& budget,
    std::span<const EvaluationUses> visible, const DominatorTree* phased_dominators,
    const ClassKeyOperands* class_keys) {
  if (plan.flow == EvaluationFlow::kNormal) BuildLinearLiteralReferences(graph, plan, budget);
  plan.retained_literal_definitions = IndexRetainedLiteralCommits(graph, plan, budget, phased_dominators, true);
  if (plan.retained_literal_definitions.empty()) return;
  if (plan.logical_objects.empty()) budget.Array(plan.logical_objects, graph.ops.size());
  const bool phased = plan.flow == EvaluationFlow::kPhased;
  std::vector<std::optional<OpId>> operand_roots;
  std::vector<OpId> snapshots;
  for (const auto& object : plan.literals->objects) {
    budget.Step();
    const auto last = plan.literals->definitions[object.first + object.count - 1];
    if (RetainedLiteralOwner(plan, last) != object.allocation) continue;
    Require(!plan.logical_objects[object.allocation.value]);
    plan.logical_objects[object.allocation.value] = last;
    if (plan.operations[object.allocation.value].kind == EvaluationKind::kPredicateSnapshot)
      AppendScratch(snapshots, object.allocation, budget);
    for (std::uint32_t i = 0; i < object.count; ++i) {
      budget.Step();
      const auto definition = plan.literals->definitions[object.first + i];
      const auto& op = graph.ops[definition.value];
      const auto retain = [&](UseId use) {
        const auto producer = RetainedOperandProducer(graph, plan, use);
        if (!producer || (object.indexed_first &&
            KeepsFinalLiteralInput(graph, plan, definition, use, last, *producer))) return;
        if (const auto temporary = RetainLiteralInput(graph, plan, definition, use, *producer)) {
          const auto id = producer->value;
          if (plan.operations[id].kind == EvaluationKind::kPredicateSnapshot) {
            AppendScratch(snapshots, *producer, budget);
          } else {
            const auto reason = phased ? RootTemporaryReason(graph, plan, *producer, visible[id]) : temporary;
            Require(reason.has_value());
            plan.operations[id] = {EvaluationKind::kRoot, {}, reason};
            if (!plan.closed_expressions.empty()) plan.closed_expressions[id].reset();
            if (!plan.normal_expressions.empty()) plan.normal_expressions[id].reset();
            if (!plan.snapshot_operands.empty()) plan.snapshot_operands[id] = 0;
            if (phased) {
              if (operand_roots.empty()) budget.Array(operand_roots, graph.ops.size());
              operand_roots[definition.value] = *producer;
            }
          }
        }
      };
      if (object.indexed_first) {
        retain(*plan.literals->indexed_commits[*object.indexed_first + i].value);
      } else {
        for (std::uint32_t ordinal = 1; ordinal < op.use_count; ++ordinal) {
          budget.Step();
          retain(UseId{op.first_use.value + ordinal});
        }
      }
      plan.operations[definition.value] = {EvaluationKind::kInitializer, {}, {}};
    }
  }
  if (!snapshots.empty()) {
    const auto retained = budget.ActiveBytes() - snapshots.capacity() * sizeof(OpId);
    RestoreSnapshotEvaluations(graph, plan, snapshots, budget, class_keys);
    std::vector<OpId>().swap(snapshots);
    budget.Release(budget.ActiveBytes() - retained);
  }
  if (operand_roots.empty()) return;
  // Earlier definitions end with a private write after their single stored
  // operand. Once that operand is retained, its checked expression tree ends
  // at its own producer. The phase and catch verifiers replay the new roots.
  for (auto* roots : {&plan.phase_compositions, &plan.phase_reference_replays, &plan.checked_compositions}) {
    bool changed = false;
    for (auto& root : *roots) {
      budget.Step();
      if (const auto producer = operand_roots[root.value]) { root = *producer; changed = true; }
    }
    if (changed) std::sort(roots->begin(), roots->end(), [&](OpId a, OpId b) { budget.Step(); return a < b; });
  }
  for (auto& selection : plan.phase_selections) {
    budget.Step();
    if (const auto producer = operand_roots[selection.execution.value]) selection.execution = *producer;
  }
  budget.Release(operand_roots.capacity() * sizeof(operand_roots.front()));
}

void VerifyLogicalValues(const ValueProgram& graph, const EvaluationPlan& plan, TreeCheckBudget& budget,
    const ClassKeyOperands* class_keys, const DominatorTree* phased_dominators,
    std::span<const EvaluationUses> visible) {
  EvaluationEvidence witness; witness.obligation = EvaluationObligation::kLogicalInput;
  const auto Require = [&](bool ok) { if (!ok) throw EvaluationFailure{EvaluationError::kOwnership, witness}; };
  Require(plan.linear_reference_operands.empty() || (plan.flow == EvaluationFlow::kNormal &&
      plan.linear_reference_operands.size() == graph.ops.size() && !plan.logical_reference_routes.empty()));
  Require(plan.logical_objects.empty() || plan.logical_objects.size() == graph.ops.size());
  VerifyLiteralFieldSelectionIndex(plan.literal_fields, budget);
  if (plan.flow == EvaluationFlow::kNormal || !plan.retained_literal_definitions.empty()) {
    const auto active = budget.ActiveBytes();
    const auto definitions = IndexRetainedLiteralCommits(graph, plan, budget, phased_dominators);
    Require(definitions == plan.retained_literal_definitions);
    for (std::size_t i = 0; i < definitions.size(); ++i) {
      budget.Step();
      const auto owner = definitions[i];
      if (owner) Require(!plan.logical_objects.empty() && plan.logical_objects[owner->value] &&
          plan.operations[i] == OpEvaluation{EvaluationKind::kInitializer, {}, {}});
    }
    if (!definitions.empty())
      for (const auto& object : plan.literals->objects) {
        budget.Step();
        const auto last = plan.literals->definitions[object.first + object.count - 1];
        if (definitions[last.value] == object.allocation)
          Require(plan.logical_objects[object.allocation.value] == last);
      }
    budget.Release(budget.ActiveBytes() - active);
  }
  if (plan.flow == EvaluationFlow::kPhased) {
    VerifyPredicateSnapshots(graph, plan, budget, visible, class_keys);
    Require(plan.logical_reference_routes.empty() && plan.joint_selection_uses.empty() &&
        plan.construction_selections.empty() && plan.literal_fields.selections.empty());
    VerifyPhaseSelectionOperands(graph, plan, budget);
    VerifyPhasedObjectOperands(graph, plan, budget); return;
  }
  Require(plan.phase_selections.empty() && plan.phase_transports.empty() && plan.phase_prefixes.empty() && plan.phase_references.empty() && plan.phase_children.empty() && plan.phase_compositions.empty());
  Require(plan.logical_values.empty() || (plan.flow == EvaluationFlow::kNormal && plan.logical_values.size() == graph.values.size()));
  // Neither an unplaced phi nor a different use can fill a pending array
  // operand. The logical domain below also replays the complete array span.
  if (HasArraySelections(plan)) {
    const auto& inputs = ArrayInitializations(plan)->selection_inputs;
    for (std::size_t u = 0; u < inputs.size(); ++u) {
      budget.Step();
      if (!inputs[u]) continue;
      const UseId use{static_cast<std::uint32_t>(u)};
      const auto branch = plan.logical_values.empty() ? std::nullopt : plan.logical_values[inputs[u]->value];
      if (branch && plan.operations[branch->value].consumer == use) continue;
      const auto owner = std::get<OpId>(graph.uses[u].owner);
      witness = EvaluationAt(graph, plan, owner, EvaluationObligation::kLogicalInput);
      witness.plan_cause = ArrayInitializationError::kOperand;
      witness.use = witness.expected_consumer = use;
      witness.value = inputs[u];
      Require(false);
    }
  }
  if (plan.logical_values.empty()) {
    VerifyPredicateSnapshots(graph, plan, budget, visible, class_keys);
    Require(plan.construction_selections.empty() && plan.logical_reference_routes.empty() &&
        plan.joint_selection_uses.empty() && plan.saved_selections.empty() && plan.literal_fields.selections.empty());
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step(); const OpId id{static_cast<std::uint32_t>(i)};
      if ((!plan.logical_objects.empty() && plan.logical_objects[i] && !RetainedLiteralAllocation(plan, id)) ||
          (plan.argument_prefixes.Owns(id) &&
              plan.argument_prefixes.InLogicalReference(*plan.argument_prefixes.owners[i])) ||
          plan.operations[i].kind == EvaluationKind::kLogicalValue ||
          (plan.operations[i].kind == EvaluationKind::kInitializer &&
            IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, id) &&
            !RetainedLiteralOwner(plan, id) && !ArrayOwnsStagedField(graph, plan, id)) ||
          FieldValue(graph, plan, id) || CrossLogicalInline(graph, plan, id))
        throw EvaluationFailure{EvaluationError::kOwnership,
            EvaluationAt(graph, plan, id, EvaluationObligation::kLogicalCoverage)};
    }
    return;
  }
  // Validate original observations before indexing their value/keep IDs.
  // The local or member interval checks below establish their placement.
  VerifyJointSelectionUses(graph, plan, plan.joint_selection_uses, budget);
  const bool has_local = std::ranges::any_of(plan.joint_selection_uses, [&](const auto& proof) {
    budget.Step(); return std::holds_alternative<JointLocalOwner>(proof.owner);
  });
  const auto local_eligible = has_local ? LocalJointDomains(graph, plan.joint_selection_uses, budget) :
      std::vector<std::uint8_t>{};
  std::vector<DiscardedSelection> effects;
  const auto regions = Regions(graph, plan, budget, plan.literal_fields.selections.empty() ? nullptr : &effects);
  for (const auto& region : regions) {
    budget.Step();
    if (plan.logical_values[region.merged.value] != region.branch) continue;
    Require(plan.operations[region.branch.value].copies_selection_arms == region.copy_arms);
  }
  DomainIndex domain_index(graph, budget);
  const auto index = IndexSelections(graph, plan, regions, budget, domain_index, plan.joint_selection_uses,
      ConstructionArmDiscovery::kPublished);
  SelectionDependencies prefix_domains(graph, regions, budget);
  std::vector<Interval> intervals; std::vector<SelectionBlock> used;
  std::vector<std::uint8_t> consumed, values, objects, local_domains, independent_required;
  std::vector<const SelectionRegion*> route;
  budget.Array(intervals, graph.ops.size()); budget.Array(used, graph.blocks.size());
  budget.Array(consumed, graph.ops.size()); budget.Array(values, graph.values.size()); budget.Array(objects, graph.ops.size());
  budget.Array(local_domains, graph.values.size()); budget.Array(independent_required, graph.values.size());
  budget.Admit(regions.size(), sizeof(const SelectionRegion*)); route.reserve(regions.size());
  budget.Admit(route.capacity() - regions.size(), sizeof(const SelectionRegion*));
  std::size_t eager_arms = 0;
  for (const auto& construction : plan.construction_selections) {
    budget.Step();
    for (const auto& arm : construction.arms)
      eager_arms += std::holds_alternative<ConstructionArmInterval>(arm);
  }
  std::vector<std::optional<OpId>> reference_operands;
  if (eager_arms && !plan.logical_reference_routes.empty())
    budget.Array(reference_operands, graph.ops.size());
  std::vector<const LogicalReferenceRoute*> reference_branches; budget.Array(reference_branches,graph.ops.size());
  {
    const auto published_owners = ReferenceBranchOwners(plan, budget);
    const auto replay = plan.joint_selection_uses.empty() ?
        ReferenceSelections::kPublished : ReferenceSelections::kCandidates;
    std::optional<ReferenceRouteIndex> plain_references, literal_references, linear_references;
    std::optional<ReferencePrefixIndex> plain_prefixes, literal_prefixes;
    if (std::any_of(plan.logical_reference_routes.begin(), plan.logical_reference_routes.end(),
          [&](const auto& proof) { budget.Step(); return !proof.branches.empty() && !proof.literal; })) {
      plain_references.emplace(graph, plan, regions, index, budget, replay);
      plain_prefixes.emplace(graph, regions, *plain_references, budget);
    }
    if (std::any_of(plan.logical_reference_routes.begin(), plan.logical_reference_routes.end(),
          [&](const auto& proof) { budget.Step(); return !proof.branches.empty() && proof.literal; })) {
      literal_references.emplace(graph, plan, regions, index, budget, replay, true);
      literal_prefixes.emplace(graph, regions, *literal_references, budget);
    }
    if (!plan.linear_reference_operands.empty())
      linear_references.emplace(graph, plan, std::span<const SelectionRegion>{}, index, budget,
          ReferenceSelections::kPublished, true, true);
    std::vector<LinearReference> linear_intervals;
    budget.Array(linear_intervals, plan.logical_reference_routes.size()); linear_intervals.clear();
    for (const auto& proof : plan.logical_reference_routes) if (proof.branches.empty()) {
      budget.Step(); Require(linear_references && proof.call.value < graph.ops.size());
      const auto property = MemberProperty(graph, plan, proof.call);
      Require(property && LinearReferenceBounds(graph, domain_index, *property, proof.call));
      linear_intervals.push_back({proof.call, *property});
    }
    std::sort(linear_intervals.begin(), linear_intervals.end(), [&](const auto& a, const auto& b) {
      budget.Step(); return ReferencePosition(graph, domain_index, a.call) < ReferencePosition(graph, domain_index, b.call);
    });
    for (std::size_t i = 1; i < linear_intervals.size(); ++i) {
      budget.Step(); Require(ReferencePosition(graph, domain_index, linear_intervals[i-1].call) <
          ReferencePosition(graph, domain_index, linear_intervals[i].first));
    }
    std::optional<OpId> previous;
    ReferencePrefixIntervals scoped_prefixes;
    for(const auto& proof:plan.logical_reference_routes) {
      const bool linear = proof.branches.empty();
      const auto& references=linear ? *linear_references : proof.literal ? *literal_references : *plain_references;
      budget.Step(); Require(proof.call.value<graph.ops.size());
      witness=EvaluationAt(graph,plan,proof.call,EvaluationObligation::kLogicalJoin);
      Require(!previous || *previous<proof.call); previous=proof.call;
      const auto property=MemberProperty(graph,plan,proof.call);
      Require(property && references.roots[proof.call.value]==proof.call && MemberReferenceInline(graph,plan,proof.call,*property));
      if (linear) {
        Require(proof.literal && proof.prefixes.empty() && proof.independent_prefixes.empty());
        route.clear();
      } else Require(ReferenceRoute(graph,regions,references,domain_index,proof.call,route,budget) && route.size()==proof.branches.size());
      for(std::size_t j=0;j<route.size();++j) {
        budget.Step();const auto& region=*route[j];
        Require(proof.branches[j]==region.branch && !reference_branches[region.branch.value] && !values[region.merged.value]);
        reference_branches[region.branch.value]=&proof;values[region.merged.value]=1;
        const auto& placement=plan.operations[region.branch.value];
        Require(placement.kind==EvaluationKind::kLogicalValue && placement.consumer==index.consumers[region.branch.value].InlineUse() && !placement.temporary);
      }
      {
        ConstructionMembers construction;
        const auto owners = references.Owners(proof.call);
        const auto linear_object = linear ? ReferenceObject(graph, plan, index, owners, construction, budget) : std::nullopt;
        Domain domain(graph, plan, index, route, intervals, domain_index, used, budget, linear_object, owners, proof.call,
            linear ? property : std::nullopt, nullptr, {}, {}, {}, proof.literal && !linear ? &construction : nullptr);
        const auto object = domain.Construction();
        Require(!proof.literal || object.has_value());
        if (linear) {
          for (const auto allocation : object->allocations) {
            budget.Step();
            Require(LinearReferenceBounds(graph, domain_index, allocation, proof.call) &&
                ReferencePosition(graph, domain_index, *property) <= ReferencePosition(graph, domain_index, allocation));
          }
        }
        if (object) for (const auto allocation : object->allocations) {
          budget.Step(); objects[allocation.value] = 1;
          const auto& literal = plan.literals->objects[*index.objects[allocation.value]];
          Require(!plan.logical_objects.empty() && plan.operations[allocation.value].kind == ObjectPlacement(graph, index, allocation) &&
              plan.operations[allocation.value].consumer == index.object_consumers[allocation.value] &&
              !plan.operations[allocation.value].temporary &&
              plan.logical_objects[allocation.value] == plan.literals->definitions[literal.first + literal.count - 1]);
        }
        if (object) for (const auto field : object->definitions) {
          budget.Step(); Require(plan.operations[field.value].kind == EvaluationKind::kInitializer &&
              !plan.operations[field.value].consumer && !plan.operations[field.value].temporary);
        }
        domain.Verify(consumed, {}, {reference_operands, proof.call, {}});
      }
      if (linear) continue;
      for (const auto* member : route) { budget.Step(); prefix_domains.Publish(*member); }
      const auto& prefix_index = proof.literal ? *literal_prefixes : *plain_prefixes;
      const auto& alternate = proof.literal ? plain_prefixes : literal_prefixes;
      const auto prefixes = prefix_index.For(proof.call);
      std::size_t owned = 0, separate = 0;
      scoped_prefixes.Clear(budget);
      for (const auto r : prefixes) {
        budget.Step(); const auto& prefix=regions[r];
        if (const auto child = published_owners[prefix.branch.value]; child && child != proof.call) {
          Require(prefix_index.OwnsNested(r, proof.call, *child, alternate ? &*alternate : nullptr) &&
              plan.logical_values[prefix.merged.value] == prefix.branch);
          continue;
        }
        if (separate < proof.independent_prefixes.size() && proof.independent_prefixes[separate] == prefix.branch) {
          ++separate;
          Require(prefix.complete_phi && prefix.prefix_parent && !independent_required[prefix.merged.value] &&
              plan.logical_values[prefix.merged.value] == prefix.branch);
          independent_required[prefix.merged.value] = 1;
          continue;
        }
        Require(owned < proof.prefixes.size() && prefix.complete_phi && prefix.prefix_parent && proof.prefixes[owned++]==prefix.branch &&
            !reference_branches[prefix.branch.value] && !values[prefix.merged.value]);
        reference_branches[prefix.branch.value]=&proof; values[prefix.merged.value]=1;
        const auto& placement=plan.operations[prefix.branch.value];
        Require(placement.kind==EvaluationKind::kLogicalValue &&
            placement.consumer==index.consumers[prefix.branch.value].InlineUse() && !placement.temporary);
        scoped_prefixes.Add(r, regions.size(), false, budget);
      }
      Require(scoped_prefixes.Each(graph, plan, regions, index, domain_index, budget, [&](auto scoped) {
        const auto& prefix = *scoped.back();
        Domain(graph,plan,index,scoped,intervals,domain_index,used,budget).Verify(
            consumed, prefix_index.EnclosedKeep(graph, regions, index, prefix), {reference_operands, proof.call, {}});
        for (const auto* member : scoped) { budget.Step(); prefix_domains.Publish(*member); }
        return true;
      }));
      Require(owned == proof.prefixes.size() && separate == proof.independent_prefixes.size());
    }
    for (const auto& proof : plan.joint_selection_uses) {
      budget.Step();
      Require(proof.value.value < plan.logical_values.size() && plan.logical_values[proof.value.value].has_value());
      const auto branch = *plan.logical_values[proof.value.value];
      Require(index.consumers[branch.value].keep == proof.keep);
      if (std::holds_alternative<JointLocalOwner>(proof.owner)) continue;
      const auto* owner = std::get_if<JointReferenceOwner>(&proof.owner);
      const auto* reference = reference_branches[branch.value];
      Require(owner && reference && owner->call == reference->call);
    }
  }
  std::size_t saved=0;
  for(const auto& proof:plan.joint_selection_uses) {
    budget.Step();
    const auto branch = *plan.logical_values[proof.value.value];
    if (index.consumers[branch.value].saves_value)
      Require(saved<plan.saved_selections.size() && plan.saved_selections[saved++]==proof.value);
  }
  Require(saved==plan.saved_selections.size());

  struct ArmReplay {
    const SelectionConstructionArm* arm{};
    ConstructionArmRoute route{};
    bool checked = false;
  };
  std::vector<ArmReplay> replay_arms;
  std::vector<std::uint8_t> field_effects;
  if (!plan.literal_fields.selections.empty()) budget.Array(field_effects, plan.literal_fields.selections.size());
  std::vector<std::optional<std::size_t>> arm_owners;
  if (eager_arms) {
    budget.Array(replay_arms, eager_arms);
    budget.Array(arm_owners, graph.ops.size());
    std::vector<const ConstructionSelection*> constructions;
    budget.Array(constructions, graph.ops.size());
    for (const auto& construction : plan.construction_selections) {
      budget.Step(); constructions[construction.branch.value] = &construction;
    }
    std::size_t next = 0;
    for (const auto& region : regions) {
      budget.Step(); const auto* construction = constructions[region.branch.value];
      if (!construction) continue;
      for (const auto& placement : construction->arms) {
        const auto* proof = std::get_if<ConstructionArmInterval>(&placement);
        if (!proof) continue;
        const auto arm = std::ranges::find_if(region.constructions, [&](const auto& candidate) {
          return candidate.entry == proof->input.entry && candidate.input == proof->input.input;
        });
        Require(arm != region.constructions.end() && next < replay_arms.size());
        auto actual = FindConstructionArmRoute(graph, plan, index, domain_index, regions, region, *arm, budget, false, effects);
        Require(actual.has_value());
        for (const auto* member : actual->selections) {
          budget.Step(); auto& owner = arm_owners[member->branch.value];
          Require(!owner);
          if (const auto* reference = reference_branches[member->branch.value])
            Require(std::binary_search(actual->owners.begin(), actual->owners.end(), reference->call,
                [&](OpId a, OpId b) { budget.Step(); return a < b; }));
          owner = next;
        }
        replay_arms[next++] = {&*arm, std::move(*actual), false};
      }
    }
    Require(next == eager_arms);
    const auto bytes = constructions.capacity() * sizeof(constructions.front());
    std::vector<const ConstructionSelection*>{}.swap(constructions);
    budget.Release(bytes);
  }
  const auto verify_arm = [&](ArmReplay& arm) {
    if (arm.checked) return;
    const auto& actual = arm.route;
    witness = EvaluationAt(graph, plan, arm.arm->producer, EvaluationObligation::kLogicalJoin);
    Require(prefix_domains.Ready(actual.selections));
    const ReferenceOperandReplay references{reference_operands, {}, actual.owners};
    const auto scratch = budget.ActiveBytes();
    {
      ConstructionMembers members;
      const auto object = ReferenceObject(graph, plan, index, actual.owners, members, budget, arm.arm);
      std::vector<BoundFieldSelection> bound;
      Require(BindDiscardedFields(graph, plan, actual, object, bound, budget));
      std::optional<OpId> preceding_field;
      std::size_t ordinal = 0;
      for (const auto& effect : bound) {
        budget.Step();
        if (effect.field != preceding_field) { preceding_field = effect.field; ordinal = 0; }
        const auto rows = LiteralSelectionsForField(plan, effect.field);
        Require(ordinal < rows.size());
        const auto& row = rows[ordinal];
        const auto offset = static_cast<std::size_t>(&row - plan.literal_fields.selections.data());
        Require(row.ordinal == ordinal++ && row.selection == *effect.selection && !field_effects[offset]);
        field_effects[offset] = 1;
      }
      if (object) {
        for (const auto allocation : object->allocations) {
          budget.Step();
          const auto& literal = plan.literals->objects[*index.objects[allocation.value]];
          const auto use = *index.object_consumers[allocation.value];
          Require((!objects[allocation.value] || references.Reuses(allocation, budget)) &&
              !plan.logical_objects.empty() &&
              plan.logical_objects[allocation.value] == plan.literals->definitions[literal.first + literal.count - 1] &&
              plan.operations[allocation.value] == OpEvaluation{ObjectPlacement(graph, index, allocation), use, {}});
          objects[allocation.value] = 1;
        }
        for (const auto field : object->definitions) {
          budget.Step(); Require(plan.operations[field.value] == OpEvaluation{EvaluationKind::kInitializer, {}, {}});
        }
      }
      Domain(graph, plan, index, actual.selections, intervals, domain_index, used, budget, object, actual.owners,
          actual.tail, {}, nullptr, actual.entry, actual.path, bound).Verify(consumed, {}, references);
    }
    budget.Release(budget.ActiveBytes() - scratch);
    for (const auto* member : actual.selections) {
      budget.Step();
      const auto& placement = plan.operations[member->branch.value];
      Require(placement.kind == EvaluationKind::kLogicalValue &&
          placement.consumer == index.consumers[member->branch.value].InlineUse() && !placement.temporary);
      if (reference_branches[member->branch.value]) {
        Require(values[member->merged.value]);
        continue;
      }
      Require(!values[member->merged.value]);
      values[member->merged.value] = 1;
      local_domains[member->merged.value] = 1;
      prefix_domains.Publish(*member);
    }
    arm.checked = true;
  };
  for (const auto r : EvaluationOrder(graph, regions, index, budget, plan.logical_values)) {
    budget.Step(); const auto& region = regions[r];
    if (!arm_owners.empty() && arm_owners[region.branch.value]) {
      // Replay the complete original arm at its dependency-ordered entry.
      // Descendant prefix proofs are required before sealing either form.
      verify_arm(replay_arms[*arm_owners[region.branch.value]]);
      continue;
    }
    if(reference_branches[region.branch.value]) continue;
    witness = EvaluationAt(graph, plan, region.branch, EvaluationObligation::kLogicalInput);
    if (!index.consumers[region.branch.value].InlineUse()) {
      // Child/partial selections have their own phi or parent proof below;
      // they are not entries in this top-level continuation index.
      if (region.parent || !region.complete_phi || region.forwarded) continue;
      const auto& exit = index.consumers[region.branch.value];
      witness.selection_exit = exit.reason; witness.selection_edge = exit.edge;
      witness.use = exit.witness; witness.expected_consumer = exit.use;
      if (exit.witness) if (const auto* owner = std::get_if<OpId>(&graph.uses[exit.witness->value].owner))
        witness.actual_owner = EvaluationAt(graph, plan, *owner, EvaluationObligation::kLogicalInput).location;
      Require(!plan.logical_values[region.merged.value]);
      continue;
    }
    if (!plan.logical_values[region.merged.value] || values[region.merged.value]) continue;
    Require(Available(graph, region, used) && index.consumers[region.branch.value].InlineUse());
    route.clear();
    const auto* array = SelectedArrayRoute(graph, plan, index, domain_index, regions, region, route, budget);
    if (!array) {
      Require(!SelectedArrayInput(plan, *index.consumers[region.branch.value].InlineUse()));
      route.assign(1, &region);
    }
    auto object = array ? std::nullopt : ObjectRoute(graph, plan, regions, index, used, route, budget, domain_index);
    if (object && (plan.logical_objects.empty() || !plan.logical_objects[object->allocation.value])) object.reset();
    if (object && object->consumer && plan.operations[object->allocation.value].kind == EvaluationKind::kRoot)
      object = OwnDefinitionRoute(graph, plan, index, *object);
    if (!object && !array) {
      route.resize(1);
      while (const auto next = index.continuations[route.back()->branch.value]) {
        budget.Step(); const auto& following = regions[*next];
        if (!index.consumers[following.branch.value].InlineUse() ||
            plan.logical_values[following.merged.value] != following.branch || values[following.merged.value]) break;
        Require(Available(graph, following, used)); route.push_back(&following);
      }
    }
    if (object) {
      for (const auto allocation : object->allocations) {
        budget.Step(); objects[allocation.value] = 1;
        const auto& literal = plan.literals->objects[*index.objects[allocation.value]];
        Require(plan.logical_objects[allocation.value] == plan.literals->definitions[literal.first + literal.count - 1]);
        if (allocation != object->allocation || object->consumer)
          Require(plan.operations[allocation.value].kind == ObjectPlacement(graph, index, allocation) &&
              plan.operations[allocation.value].consumer == index.object_consumers[allocation.value] &&
              !plan.operations[allocation.value].temporary);
      }
      for (const auto field : object->definitions) {
        budget.Step(); Require(plan.operations[field.value].kind == EvaluationKind::kInitializer &&
            !plan.operations[field.value].consumer && !plan.operations[field.value].temporary);
      }
    }
    for (const auto* selected_region : route) {
      budget.Step(); const auto& placement = plan.operations[selected_region->branch.value];
      witness = EvaluationAt(graph, plan, selected_region->branch, EvaluationObligation::kLogicalCoverage);
      witness.value = selected_region->merged;
      witness.expected_consumer = index.consumers[selected_region->branch.value].InlineUse();
      witness.logical_coverage = LogicalCoverageEvidence{LogicalCoverageCheck::kRouteMember,
          selected_region->branch, route.front()->branch, route.back()->branch,
          plan.logical_values[selected_region->merged.value].has_value(), values[selected_region->merged.value] != 0};
      Require(plan.logical_values[selected_region->merged.value] == selected_region->branch &&
          placement.kind == EvaluationKind::kLogicalValue && placement.consumer == index.consumers[selected_region->branch.value].InlineUse() && !placement.temporary);
      values[selected_region->merged.value] = 1;
      if (!local_domains.empty()) local_domains[selected_region->merged.value] = 1;
    }
    Require(prefix_domains.Ready(route));
    if (array) Domain(graph, plan, index, route, intervals, domain_index, used, budget, *array).Verify(consumed);
    else Domain(graph, plan, index, route, intervals, domain_index, used, budget, object).Verify(consumed);
    for (const auto* member : route) { budget.Step(); prefix_domains.Publish(*member); }
    for (const auto* selected_region : route) {
      budget.Step(); used[selected_region->header.value].header = true;
      const auto consumer = *index.consumers[selected_region->branch.value].InlineUse();
      const auto owner = std::get<OpId>(graph.uses[consumer.value].owner);
      used[selected_region->join.value].prefix_end = array
          ? ScopedJoinPrefix(graph, selected_region->join, selected_region == route.back() ? ArrayTail(plan, *array) : owner)
          : selected_region==route.back() && object
          ? ObjectTail(graph,*object)
          : selected_region != route.back() && index.IsScopedContinuation(selected_region->branch)
          ? ScopedJoinPrefix(graph, selected_region->join, owner) : std::optional{owner};
    }
  }
  for (const auto& arm : replay_arms) { budget.Step(); Require(arm.checked); }
  for (const auto& region : regions) {
    budget.Step(); if (!region.forwarded) continue;
    const auto& placement = plan.operations[region.branch.value];
    witness = EvaluationAt(graph, plan, region.branch, EvaluationObligation::kLogicalCoverage);
    witness.value = region.merged; witness.expected_consumer = region.forwarded;
    witness.logical_coverage = LogicalCoverageEvidence{LogicalCoverageCheck::kForwardedRegistration,
        region.branch, {}, {}, plan.logical_values[region.merged.value].has_value(), values[region.merged.value] != 0};
    Require(region.parent && region.complete_phi && !values[region.merged.value] && !consumed[region.branch.value] &&
        plan.logical_values[region.merged.value] == region.branch && placement.kind == EvaluationKind::kLogicalValue &&
        placement.consumer == region.forwarded && !placement.temporary);
    values[region.merged.value] = 1; consumed[region.branch.value] = 1;
  }
  for (std::size_t i = 0; i < plan.joint_selection_uses.size(); ++i) {
    budget.Step(); const auto& proof = plan.joint_selection_uses[i];
    if (!std::holds_alternative<JointLocalOwner>(proof.owner)) continue;
    const auto branch = *plan.logical_values[proof.value.value];
    witness = EvaluationAt(graph, plan, branch, EvaluationObligation::kLogicalCoverage);
    witness.value = proof.value; witness.expected_consumer = proof.keep;
    Require(local_eligible[i] || index.consumers[branch.value].ScopedKeep());
    Require(!local_domains.empty() && local_domains[proof.value.value] && !reference_branches[branch.value]);
    if (!index.consumers[branch.value].saves_value) {
      const auto target = std::get<ValueId>(graph.uses[proof.keep.value].owner);
      Require(values[target.value] && plan.logical_values[target.value].has_value());
    }
  }
  for (std::size_t i = 0; i < values.size(); ++i) {
    budget.Step();
    if (plan.logical_values[i].has_value() == (values[i] != 0) &&
        (!independent_required[i] || local_domains[i])) continue;
    witness = {}; witness.obligation = EvaluationObligation::kLogicalCoverage;
    if (plan.logical_values[i]) witness = EvaluationAt(graph, plan, *plan.logical_values[i], EvaluationObligation::kLogicalCoverage);
    witness.value = ValueId{static_cast<std::uint32_t>(i)};
    witness.logical_coverage = LogicalCoverageEvidence{LogicalCoverageCheck::kValueMap,
        plan.logical_values[i], {}, {}, plan.logical_values[i].has_value(), values[i] != 0};
    throw EvaluationFailure{EvaluationError::kOwnership, witness};
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step();
    const OpId id{static_cast<std::uint32_t>(i)};
    const auto require_consumer = [&](bool valid) {
      if (valid) return;
      auto evidence = EvaluationAt(graph, plan, id, EvaluationObligation::kLogicalCoverage);
      evidence.logical_coverage = LogicalCoverageEvidence{LogicalCoverageCheck::kConsumedEvent,
          {}, {}, {}, true, consumed[i] != 0};
      throw EvaluationFailure{EvaluationError::kOwnership, evidence};
    };
    if (!plan.logical_objects.empty() && plan.logical_objects[i]) {
      require_consumer(RetainedLiteralAllocation(plan, id) ||
          (objects[i] && consumed[i] && plan.logical_objects[i]->value < graph.ops.size() && consumed[plan.logical_objects[i]->value]));
    }
    if (IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, id) &&
        plan.operations[i].kind == EvaluationKind::kInitializer &&
        !RetainedLiteralOwner(plan, id) && !ArrayOwnsStagedField(graph, plan, id))
      require_consumer(consumed[i]);
    if (plan.operations[i].kind == EvaluationKind::kLogicalValue || plan.operations[i].projected_snapshot ||
        FieldValue(graph, plan, id) || CrossLogicalInline(graph, plan, id)) require_consumer(consumed[i]);
    if (plan.argument_prefixes.Owns(id) &&
        plan.argument_prefixes.InLogicalReference(*plan.argument_prefixes.owners[i]))
      require_consumer(consumed[i]);
    if (i < plan.literal_fields.prefix_fields.size()) {
      const auto field = plan.literal_fields.prefix_fields[i];
      if (field && IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, *field))
        require_consumer(consumed[i]);
    }
    if (i < plan.linear_reference_operands.size() && plan.linear_reference_operands[i])
      require_consumer(plan.operations[i] == OpEvaluation{EvaluationKind::kInline, plan.linear_reference_operands[i], {}} && consumed[i]);
  }
  for (const auto covered : field_effects) { budget.Step(); Require(covered); }
  VerifyPredicateSnapshots(graph, plan, budget, visible, class_keys, regions);
}
}
