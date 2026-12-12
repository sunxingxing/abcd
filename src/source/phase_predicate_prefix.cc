// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "selection_scope_meet.h"
#include "checked_read_event.h"
#include "phase_predicate_prefix.h"
#include "phase_corridor.h"
#include "phase_composition.h"
#include "evaluation_aliases.h"
#include "evaluation_liveness.h"
#include "logical_evaluation.h"
#include "logical_regions.h"
#include "reference_arguments.h"
#include "recovery_scratch.h"
#include "../analysis/phased_availability_scope.h"
#include <algorithm>
namespace abcd::source {
namespace {
using namespace analysis;
void Require(bool value) { if (!value) throw EvaluationError::kOwnership; }
}
static std::vector<OpId> IndexPhaseRoots(const ValueProgram& graph,
    const EvaluationPlan& plan, TreeCheckBudget& budget,
    std::span<std::optional<UseId>> root_inputs,
    std::span<std::optional<UseId>> argument_inputs, bool include_literals) {
  Require(root_inputs.empty() || root_inputs.size() == graph.ops.size());
  Require(argument_inputs.empty() || argument_inputs.size() == graph.ops.size());
  auto& scratch = *std::pmr::new_delete_resource();
  std::pmr::vector<std::optional<OpId>> parents(graph.ops.size(), &scratch);
  std::vector<OpId> roots;
  enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
  std::pmr::vector<Visit> color(graph.ops.size(), &scratch);
  budget.Step(parents.size()); budget.Step(color.size()); budget.Array(roots, graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step();
    // Arm discovery can borrow a published literal's exact inline use.
    // The original-placement view keeps the allocation as a separate root.
    const bool projected = include_literals && !plan.logical_objects.empty() && plan.logical_objects[i];
    const auto placement = projected ? BeforeResultComposition(plan, i) : BeforeLogicalFusion(graph, plan, i);
    const OpId id{static_cast<std::uint32_t>(i)};
    if (plan.argument_prefixes.Owns(id)) {
      // This effect is already part of the exact argument's expression.
      // Inherit that execution owner without inventing an SSA result use.
      const auto use = *plan.argument_prefixes.owners[i];
      Require(use.value < graph.uses.size());
      const auto* owner = std::get_if<OpId>(&graph.uses[use.value].owner);
      Require(owner && owner->value < graph.ops.size());
      parents[i] = *owner;
      continue;
    }
    if (placement.kind != EvaluationKind::kInline &&
        !(include_literals && placement.kind == EvaluationKind::kNestedLiteral)) continue;
    if (!placement.consumer) continue;
    Require(placement.consumer->value < graph.uses.size());
    const auto& use = graph.uses[placement.consumer->value];
    if (const auto* owner = std::get_if<OpId>(&use.owner)) {
      Require(owner->value < graph.ops.size());
      parents[i] = *owner;
      if (!root_inputs.empty()) root_inputs[i] = placement.consumer;
      if (!argument_inputs.empty() && use.role == OperandRole::kArgument &&
          std::holds_alternative<ValueInvoke>(graph.ops[owner->value].operation))
        argument_inputs[i] = placement.consumer;
    }
  }
  for (const auto& key : plan.class_projection.key_evaluations) {
    budget.Step();
    const auto placement = BeforeLogicalFusion(graph, plan, key.conversion.value);
    if (placement.kind != EvaluationKind::kInline || placement.consumer != key.key) continue;
    Require(parents[key.conversion.value] == key.definition);
    // Preserve the original use for value verification. The source class
    // expression owns the throw and its preceding value computations.
    parents[key.conversion.value] = key.creation;
  }
  if (include_literals && plan.literals) for (const auto& object : plan.literals->objects) {
    budget.Step();
    if (object.form != LiteralForm::kExpression &&
        (plan.logical_objects.empty() || !plan.logical_objects[object.allocation.value] ||
         (!parents[object.allocation.value] &&
          BeforeResultComposition(plan, object.allocation.value).kind != EvaluationKind::kPhiInput))) continue;
    for (const auto field : std::span(plan.literals->definitions).subspan(object.first, object.count)) {
      budget.Step(); Require(!parents[field.value] || parents[field.value] == object.allocation);
      parents[field.value] = object.allocation;
    }
  }
  const auto checked_read = [&](OpId guard, OpId read) {
    parents[guard.value] = read;
    if (!root_inputs.empty()) root_inputs[guard.value].reset();
    if (!argument_inputs.empty()) argument_inputs[guard.value].reset();
  };
  for (const auto& module : plan.modules) {
    budget.Step(); if (module.pair.guard) checked_read(*module.pair.guard, module.pair.read);
  }
  for (const auto& pair : plan.guarded_reads) {
    budget.Step();
    // The standalone checked read can be a retained predicate input. Its
    // guard is part of that one source read even before it is composed.
    if (plan.operations[pair.read.value].kind == EvaluationKind::kInline ||
        plan.operations[pair.read.value].kind == EvaluationKind::kPhiInput ||
        (plan.phase_prefix_domain == PhasePrefixDomain::kSelection &&
         CheckedReadPlacement(plan, pair.read) == CheckedReadOwner::kRoot))
      checked_read(pair.guard, pair.read);
  }
  if (plan.result_saved && plan.result_saved->selection_prefixes)
    for (const auto& operand : plan.result_saved->composition.operands) {
      budget.Step();
      const auto input = operand.placement.consumer;
      Require(operand.producer.value < parents.size() && input && input->value < graph.uses.size());
      const auto* owner = std::get_if<OpId>(&graph.uses[input->value].owner);
      Require(owner && owner->value < parents.size() && !parents[operand.producer.value]);
      // The first read owns even a retained value's assignment. Later
      // observations still read its binding and do not acquire another owner.
      parents[operand.producer.value] = *owner;
    }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    budget.Step(); if (color[i] != Visit::kUnseen) continue;
    std::optional<OpId> pending{OpId{static_cast<std::uint32_t>(i)}}, path;
    // A visited node no longer needs its outgoing owner link. Reverse it to
    // unwind in root-to-leaf order within the same temporary column.
    while (pending && color[pending->value] == Visit::kUnseen) {
      budget.Step();
      const auto at = *pending;
      pending = parents[at.value];
      Require(!pending || pending->value < graph.ops.size());
      parents[at.value] = path;
      path = at;
      color[at.value] = Visit::kActive;
    }
    Require(!pending || color[pending->value] == Visit::kDone);
    const auto root = pending ? roots[pending->value] : *path;
    auto parent = pending;
    while (path) {
      budget.Step(); const auto id = *path;
      path = parents[id.value];
      roots[id.value] = root; color[id.value] = Visit::kDone;
      if (!root_inputs.empty() && parent && *parent != root)
        root_inputs[id.value] = root_inputs[parent->value];
      if (!argument_inputs.empty() && parent && !argument_inputs[id.value])
        argument_inputs[id.value] = argument_inputs[parent->value];
      parent = id;
    }
  }
  return roots;
}
std::vector<OpId> IndexPhaseInlineRoots(const ValueProgram& graph,
    const EvaluationPlan& plan, TreeCheckBudget& budget,
    std::span<std::optional<UseId>> root_inputs,
    std::span<std::optional<UseId>> argument_inputs) {
  return IndexPhaseRoots(graph, plan, budget, root_inputs, argument_inputs, false);
}
std::vector<OpId> IndexPhaseInlineRootsWithLiteralFields(const ValueProgram& graph,
    const EvaluationPlan& plan, TreeCheckBudget& budget) {
  return IndexPhaseRoots(graph, plan, budget, {}, {}, true);
}
OpId PhasePredicateExecutionRoot(const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const OpId> roots, OpId operation) {
  const auto placement = BeforeResultComposition(plan, operation.value);
  if (placement.kind == EvaluationKind::kPredicateSnapshot && placement.consumer) {
    const auto* observer = std::get_if<OpId>(&graph.uses[placement.consumer->value].owner);
    if (observer) return roots[observer->value];
  }
  return operation;
}
static PhasePredicatePrefixes IndexPhasePredicate(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, std::span<const OpId> roots, TreeCheckBudget& budget,
    std::span<const SelectionRegion> regions, const ReferenceArguments* arguments,
    std::optional<std::span<std::optional<OpId>>> owners, PhasePredicateOwnerIndex retain,
    const DominatorTree* admitted_dominators) {
  Require(roots.size() == graph.ops.size());
  RequireTree(graph.uses.size() <= UINT32_MAX && graph.ops.size() <= UINT32_MAX,
      TreeStructureError::kResourceLimit);
  // A scalar suffix and its enclosing decision use the same initialization
  // proof. Passing an empty region list must not revive a discharged guard.
  const bool discharge_cell_guards = !regions.empty() ||
      plan.phase_prefix_domain == PhasePrefixDomain::kSelection;
  PhasePredicatePrefixes result;
  constexpr auto no_owner = PhasePredicatePrefixes::kNoOwner;
  const auto index_bytes = [&] {
    return result.ranges.capacity() * sizeof(result.ranges.front()) +
        result.operations.capacity() * sizeof(result.operations.front()) +
        result.argument_arms.capacity() * sizeof(result.argument_arms.front()) +
        result.owners.capacity() * sizeof(result.owners.front());
  };
  const auto before = budget.ActiveBytes();
  std::size_t retained_order_bytes = 0;
  {
    std::vector<OpId> destinations;
    std::vector<ExecutionAnchor> anchors;
    std::size_t count = 0;
    {
      // A reverse link is an original UseId plus one. Zero is the end of
      // its chain, and each pending count is bounded by the use census.
      std::vector<std::uint32_t> heads, next, pending;
      std::vector<std::uint8_t> candidates, foreign;
      std::vector<OpId> queue;
      struct PhiOwner { OpId branch; ValueId merged; bool copies; };
      // Scalar discovery has neither kind of enclosure. Allocate each index
      // only when the supplied regions publish its first actual owner.
      std::vector<std::optional<OpId>> enclosures;
      std::vector<std::optional<PhiOwner>> phi_owners;
      const auto remember_enclosure = [&](OpId root, OpId branch) {
        if (enclosures.empty()) budget.Array(enclosures, graph.ops.size());
        enclosures[root.value] = branch;
      };
      const auto remember_phi = [&](EdgeId edge, PhiOwner owner) {
        if (phi_owners.empty()) budget.Array(phi_owners, graph.edges.size());
        phi_owners[edge.value] = owner;
      };
      const auto phi_at = [&](EdgeId edge) -> const PhiOwner* {
        if (phi_owners.empty() || !phi_owners[edge.value]) return nullptr;
        return &*phi_owners[edge.value];
      };
      // An exclusively used RHS prefix belongs to its own scalar test. Shared
      // retained inputs still use the enclosing selection's existing ownership.
      // Compute this partition before enclosure substitution, with the same
      // reverse-use equations; neither index grants permission to move effects.
      std::vector<std::uint8_t> conditional;
      bool condition_effects = false;
      for (const auto& region : regions) {
        for (const auto phase : region.condition_phases) {
          const auto& block = graph.blocks[phase.value];
          for (std::uint32_t i = 0; i < block.op_count; ++i) {
            budget.Step(); const auto& op = graph.ops[block.first_op.value + i];
            condition_effects |= op.life == ValueLife::kLive && HasOrderedEffect(op);
          }
        }
      }
      if (condition_effects) {
        budget.Array(conditional, graph.ops.size());
        const auto retained = budget.ActiveBytes();
        {
          const auto scalar = IndexPhasePredicatePrefixes(graph, plan, roots, budget);
          for (const auto& region : regions) {
            for (std::size_t c = 1; c < region.conditions.size(); ++c) {
              budget.Step(); const auto range = scalar.ranges[region.conditions[c].branch.value];
              for (std::size_t p = 0; p < range.count; ++p) {
                budget.Step(); conditional[scalar.operations[range.first + p].value] = 1;
              }
            }
          }
        }
        budget.Release(budget.ActiveBytes() - retained);
      }
      // A selection reads its retained inputs in both its predicates and its
      // selected arms. These are one source enclosure, not competing consumers.
      // This index proposes ownership only: PredicatePrefix must still prove the
      // producer executes before the header, and Scope checks every original use.
      for (const auto& region : regions) {
        budget.Step();
        for (const auto& condition : region.conditions) {
          budget.Step(); remember_enclosure(roots[condition.branch.value], region.branch);
          if (condition.shared_input) remember_phi(*condition.shared_input, {region.branch, region.merged, false});
        }
        for (const auto* arm : {&region.right, region.consequent ? &*region.consequent : nullptr}) {
          budget.Step(); if (!arm) continue;
          if (const auto producer = SelectionArmProducer(graph, plan, *arm))
            remember_enclosure(roots[producer->value], region.branch);
        }
        for (const auto input : {region.keep_input, region.evaluate_input}) {
          budget.Step(); if (input) remember_phi(*input, {region.branch, region.merged, region.copy_arms});
        }
      }
      budget.Array(heads, graph.ops.size()); budget.Array(destinations, graph.ops.size());
      budget.Step(destinations.size());
      std::fill(destinations.begin(), destinations.end(), no_owner);
      budget.Array(pending, graph.ops.size()); budget.Array(candidates, graph.ops.size());
      budget.Array(foreign, graph.ops.size()); budget.Array(queue, graph.ops.size());
      budget.Array(next, graph.uses.size());
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        budget.Step(); if (roots[i] != OpId{static_cast<std::uint32_t>(i)}) continue;
        const auto& op = graph.ops[i]; const auto shape = DescribeEvaluation(op.operation);
        // An invocation whose result drives a test can own a selected
        // argument. Its callee and argument interval still need the separate
        // Reference proof before either selection can publish.
        const bool predicate_invocation = plan.phase_prefix_domain == PhasePrefixDomain::kSelection &&
            std::holds_alternative<ValueInvoke>(op.operation);
        candidates[i] = op.life == ValueLife::kLive && op.result && shape && shape->expression &&
            (predicate_invocation || PhaseCorridors::ConsumesOperands(op.operation)) &&
            graph.values[op.result->value].domain.IsLanguage() &&
            BeforeLogicalFusion(graph, plan, i).kind == EvaluationKind::kRoot;
      }
      enum class Demand : std::uint8_t { kNone, kArgument, kOrdered };
      std::vector<Demand> demands; budget.Array(demands, graph.ops.size());
      if (arguments) for (const auto& region : regions) {
        budget.Step();
        if (!region.complete_phi) continue;
        const auto* use = ReferenceArguments::SoleUse(graph, region.merged, budget);
        if (!use) continue;
        if (arguments->NeedsMemberArgument(graph, plan, *use))
          demands[region.branch.value] = Demand::kArgument;
        if (region.prefix_parent && !enclosures.empty()) {
          const auto* owner = std::get_if<OpId>(&use->owner);
          if (!owner) continue;
          const auto root = roots[owner->value];
          // A child may feed an enclosing arm's Phi-input expression before
          // either selection has a route to the final call. Its only
          // observation must already belong to that exact enclosing arm.
          if (enclosures[root.value] == region.prefix_parent &&
              BeforeLogicalFusion(graph, plan, root.value).kind == EvaluationKind::kPhiInput)
            demands[region.prefix_parent->value] = Demand::kArgument;
        }
      }
      const auto definition = [&](const OperandUse& use) -> const OpResult* {
        const auto operand = ResolveEvaluationOperand(plan, use.operand);
        const auto* value = std::get_if<ValueId>(&operand);
        return value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
      };
      // The admission pointer records an existing budget charge. Only the
      // active availability proof establishes dominance for this graph.
      const auto* dominators = PhasedAvailabilityScope::Dominators(graph);
      for (std::size_t i = 0; i < graph.uses.size(); ++i) {
        budget.Step(); const auto& use = graph.uses[i];
        if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use) ||
            IsArrayCursorInput(graph, plan, use)) continue;
        const auto* result = definition(use);
        if (!result) continue;
        // Result composition assigns the value at its first use. A later
        // observation reads that binding, not the invocation or other
        // expression that contained the assignment. The saved-result proof
        // already checks availability at each such observation.
        if (plan.result_saved && plan.result_saved->selection_prefixes &&
            plan.operations[result->op.value].kind == EvaluationKind::kPredicateSnapshot &&
            plan.result_saved->original[result->op.value] != plan.operations[result->op.value] &&
            plan.operations[result->op.value].consumer != UseId{static_cast<std::uint32_t>(i)})
          continue;
        const auto source = roots[result->op.value]; if (!candidates[source.value]) continue;
        std::optional<OpId> target;
        if (const auto* owner = std::get_if<OpId>(&use.owner)) {
          const auto placement = BeforeLogicalFusion(graph, plan, owner->value).kind;
          if (placement == EvaluationKind::kAlias || placement == EvaluationKind::kElidedPure) continue;
          // Receiver projection already discharged this VM guard. Its retained
          // origin is not a second source observation of the operand's root.
          if (placement == EvaluationKind::kReceiverGuard) continue;
          if (discharge_cell_guards && placement == EvaluationKind::kCellGuard &&
              plan.cells && IsInitializedCellGuard(graph, *plan.cells, *owner)) continue;
          const auto root = roots[owner->value];
          if (root == source && GuardedInput(plan, root) && GuardedPeer(plan, root) == *owner) continue;
          const auto execution = regions.empty() ? root : PhasePredicateExecutionRoot(graph, plan, roots, root);
          target = enclosures.empty() || (!conditional.empty() && conditional[source.value]) ? execution :
              enclosures[execution.value].value_or(execution);
        } else if (use.role == OperandRole::kPhiInput && use.incoming) {
          if (const auto* edge = std::get_if<EdgeId>(&*use.incoming)) {
            const auto* owner = phi_at(*edge);
            // A verified copy arm executes every read in this original bundle.
            if (owner && (owner->copies || std::get<ValueId>(use.owner) == owner->merged)) target = owner->branch;
          }
        }
        if (!target) { foreign[source.value] = 1; continue; }
        if (*target == source) continue;
        if (use.role == OperandRole::kCallee && !foreign[source.value]) {
          // A saved member read can belong to this predicate only when the
          // original optional call has its one guarded callee occurrence here.
          // A refused read stays foreign, including any later callee uses.
          const auto* owner = std::get_if<OpId>(&use.owner);
          const auto* call = owner ? std::get_if<ValueInvoke>(&graph.ops[owner->value].operation) : nullptr;
          // When the call is already an arm of its own selection, a containing
          // selection can supply the eager argument. The original lookup still
          // belongs to the inner guard's prefix, not the enclosing predicate.
          const bool selected_arm = call && !enclosures.empty() &&
              enclosures[roots[owner->value].value] == target;
          const auto guard = PhasePredicateExecutionRoot(graph, plan, roots, result->op);
          // A guarded invocation can itself feed a predicate in the guarded
          // arm. Its use may still resolve to that arm through another root.
          // The reverse-use solve must meet the call and tests at one scope.
          const bool pending_guarded_arm = arguments && candidates[target->value] &&
              !enclosures.empty() && enclosures[guard.value] == guard;
          const bool guarded = call && call->receiver == InvokeReceiver::kExplicit &&
              ((*target == guard && (demands[target->value] == Demand::kArgument || (arguments && selected_arm))) ||
               pending_guarded_arm) && PhasedGuardedCallee(graph, plan, result->op, *owner);
          if (!call) foreign[source.value] = 1;
          else if (call->receiver == InvokeReceiver::kExplicit && !guarded) {
            const auto& branch = graph.ops[target->value];
            const auto& read = graph.ops[result->op.value];
            // Carry the arm's ownership through its exact member lookup to
            // earlier dependencies. The lookup itself stays after the test;
            // the availability check below keeps it out of the prefix.
            const bool inside_arm = selected_arm && dominators &&
                std::holds_alternative<ValueBranch>(branch.operation) &&
                MemberProperty(graph, plan, *owner) == result->op &&
                dominators->Dominates(BlockId{branch.block.value}, BlockId{read.block.value}) &&
                !ValueAvailableAt(graph, *dominators, *read.result, branch.block, branch.order);
            if (!inside_arm) foreign[source.value] = 1;
          }
        }
        // A projected consumer may differ from the encoded use owner. Link
        // the original occurrence here and read its defining root from the
        // unchanged aliases and graph when the consumer is resolved.
        next[i] = heads[target->value];
        heads[target->value] = static_cast<std::uint32_t>(i + 1);
        ++pending[source.value];
      }
      std::optional<SelectionScopeMeet> scopes;
      if (!regions.empty()) scopes.emplace(graph.ops.size(), regions, budget);
      for (const auto& region : regions) {
        for (const auto& effect : region.condition_effect_candidates) {
          budget.Step(); const auto site = effect.operation.value;
          // A discarded root has no outward value-use edge. Its unique linear
          // test path supplies the proposed destination instead. The same order
          // and scope checks below still govern every published prefix.
          Require(!foreign[site] && !pending[site] && roots[site] == effect.operation &&
              (destinations[site] == no_owner || destinations[site] == effect.branch));
          candidates[site] = 1;
          destinations[site] = effect.branch;
        }
      }
      // Reverse-use Kahn equations: every external consumer must resolve to the
      // same terminal enclosure, joining nested consumers at their common owner.
      // Multiple observations inside that owner are allowed;
      // unresolved cycles and competing owners do not acquire source ownership.
      std::size_t begin = 0, end = 0;
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        budget.Step(); const OpId id{static_cast<std::uint32_t>(i)};
        if (roots[i] != id) continue;
        if (!candidates[i] || foreign[i] || !pending[i]) {
          if (destinations[i] == no_owner) destinations[i] = id;
          queue[end++] = id;
        }
      }
      while (begin < end) {
        budget.Step(); const auto target = queue[begin++];
        for (auto link = heads[target.value]; link; link = next[link - 1]) {
          budget.Step(); const auto* result = definition(graph.uses[link - 1]);
          Require(result);
          const auto source = roots[result->op.value];
          if (!candidates[source.value] || foreign[source.value]) continue;
          Require(pending[source.value]);
          auto& destination = destinations[source.value];
          if (destination == no_owner) destination = destinations[target.value];
          else if (destination != destinations[target.value])
            destination = scopes ? scopes->Meet(destination, destinations[target.value]).value_or(source) : source;
          if (!--pending[source.value]) queue[end++] = source;
        }
      }
      if (!owners) {
        budget.Array(result.ranges, graph.ops.size());
        budget.Array(anchors, graph.ops.size());
      }
      if (arguments) for (const auto& region : regions) {
        budget.Step();
        if (!region.complete_phi) continue;
        // The selected Phi already owns its effectful reads. Its pure consumer
        // must go with them when the Reference needs the whole predicate as one
        // input. The existing enclosure and ordering checks still apply.
        for (auto at = graph.values[region.merged.value].first_use; at; at = graph.uses[at->value].next) {
          budget.Step(); const auto& use = graph.uses[at->value];
          if (use.life != ValueLife::kLive) continue;
          const auto* owner = std::get_if<OpId>(&use.owner);
          if (!owner) continue;
          const auto root = roots[owner->value];
          const auto destination = destinations[root.value];
          if (!candidates[root.value] || foreign[root.value] || pending[root.value] ||
              destination == no_owner || destination == root) continue;
          auto& demand = demands[destination.value];
          if (demand == Demand::kArgument) demand = Demand::kOrdered;
        }
      }
      // This placement represents an ordered condition evaluation, including its
      // pure dependencies. Pure-only materializations keep their existing binding
      // placement; moving them into a sequence adds syntax without owning an effect.
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        budget.Step(); const auto root = roots[i];
        const auto destination = destinations[root.value];
        if (!HasOrderedEffect(graph.ops[i]) || pending[root.value] || destination == no_owner ||
            destination == root) continue;
        demands[destination.value] = Demand::kOrdered;
      }
      for (const auto& region : regions) {
        budget.Step();
        // An inner decision can observe a pure private snapshot on each of its
        // copied edges. Its assignment belongs to the taking path.
        if (region.copy_arms && !region.complete_phi) demands[region.branch.value] = Demand::kOrdered;
      }
      bool has_argument_arms = false;
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        if (arguments && !enclosures.empty() && enclosures[i]) {
          const auto candidate = *enclosures[i];
          enclosures[i].reset();
          const auto placement = BeforeLogicalFusion(graph, plan, i);
          // A pure tail has no dispatch of its own. An effectful tail still
          // owns its own execution boundary, including a composed invocation.
          if (placement.kind == EvaluationKind::kPhiInput && placement.consumer &&
              !HasOrderedEffect(graph.ops[i]) && demands[candidate.value] != Demand::kNone) {
            const auto& use = graph.uses[placement.consumer->value];
            const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
            const auto* merged = std::get_if<ValueId>(&use.owner);
            const auto* phi = edge ? phi_at(*edge) : nullptr;
            if (phi && phi->branch == candidate && merged && phi->merged == *merged &&
                use.life == ValueLife::kLive && use.role == OperandRole::kPhiInput) {
              enclosures[i] = candidate;
              has_argument_arms = true;
            }
          }
        }
        budget.Step(); const auto branch = destinations[i];
        if (branch == no_owner || pending[i] || !candidates[i] || foreign[i] ||
            branch == OpId{static_cast<std::uint32_t>(i)} || demands[branch.value] != Demand::kOrdered ||
            !std::holds_alternative<ValueBranch>(graph.ops[branch.value].operation)) {
          destinations[i] = no_owner;
          continue;
        }
        // A use can belong to the selection's enclosure through one of its
        // arms. Only values available at the actual test can be its prefix.
        // Arm expressions retain their own interval and exception proof.
        const auto& predicate = graph.ops[branch.value];
        if (dominators && !ValueAvailableAt(graph, *dominators, *graph.ops[i].result,
                                          predicate.block, predicate.order)) {
          destinations[i] = no_owner;
          continue;
        }
        if (owners) {
          (*owners)[i] = branch;
          continue;
        }
        ++result.ranges[branch.value].count; ++count;
        anchors[i] = anchors[branch.value] = ExecutionAnchor::kRequired;
      }
      if (has_argument_arms) result.argument_arms = std::move(enclosures);
    }
    // The reverse-use equations are finished. The event-order solver consumes
    // only their destinations and anchors, after their scratch is destroyed.
    const auto retained = destinations.capacity() * sizeof(destinations.front()) +
        anchors.capacity() * sizeof(anchors.front()) + index_bytes();
    budget.Release(budget.ActiveBytes() - before - retained);
    if (count) {
      std::vector<OpId> effect_roots;
      const bool composed = !plan.phase_compositions.empty() || !plan.checked_compositions.empty();
      if (composed || (discharge_cell_guards && plan.cells)) {
        budget.Array(effect_roots, roots.size()); budget.Step(roots.size());
        std::copy(roots.begin(), roots.end(), effect_roots.begin());
      }
      if (composed) {
        std::vector<std::uint8_t> intervals;
        budget.Array(intervals, roots.size());
        for (const auto* composition : {&plan.phase_compositions, &plan.checked_compositions})
          for (const auto root : *composition) {
            budget.Step(); Require(root.value < roots.size()); intervals[root.value] = 1;
          }
        // A composed expression owns the effects of its operands at their
        // original occurrences. A foreign interval must still separate an
        // earlier retained value from a later test, even when its final root
        // is after that test. Contract only trees owned by the predicate here.
        for (std::size_t i = 0; i < roots.size(); ++i) {
          budget.Step(); const auto root = roots[i];
          if (intervals[root.value] && anchors[root.value] != ExecutionAnchor::kRequired)
            effect_roots[i] = OpId{static_cast<std::uint32_t>(i)};
        }
      }
      // A discharged lexical guard is not a separate source effect. Contract it
      // with the proven load for the expanded selection interval; the original
      // graph and its exception/cell verifier still retain the guard occurrence.
      if (discharge_cell_guards && plan.cells) {
        for (std::size_t i = 0; i < graph.ops.size(); ++i) {
          budget.Step(); const OpId guard{static_cast<std::uint32_t>(i)};
          if (plan.operations[i].kind != EvaluationKind::kCellGuard) continue;
          const auto input = InitializedCellGuardInput(graph, *plan.cells, guard);
          if (input) {
            const auto& load = std::get<OpResult>(graph.values[input->value].origin);
            effect_roots[i] = effect_roots[load.op.value];
          }
        }
      }
      auto built = BuildEffectOrder(graph, budget.Remaining(),
          effect_roots.empty() ? roots : std::span<const OpId>{effect_roots}, anchors, plan.receiver_guards);
      if (const auto* error = std::get_if<ValueAvailabilityError>(&built)) {
        if (*error == ValueAvailabilityError::kWorkLimit) throw EvaluationError::kWorkLimit;
        if (*error == ValueAvailabilityError::kResourceLimit) throw EvaluationError::kResourceLimit;
        throw EvaluationError::kInvalidGraph;
      }
      result.order = std::get<EffectOrder>(std::move(built));
      retained_order_bytes = result.order.RetainedBytes();
      if (admitted_dominators && result.order->shared_dominators.get() == admitted_dominators)
        retained_order_bytes -= result.order->shared_dominator_bytes;
      budget.Admit(result.order.allocated_bytes, 1); budget.Step(result.order.work);
      budget.Release(result.order.allocated_bytes - retained_order_bytes);
      budget.Array(result.operations, count);
      std::vector<std::uint32_t> cursors; budget.Array(cursors, graph.ops.size());
      std::uint32_t offset = 0;
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        budget.Step(); result.ranges[i].first = cursors[i] = offset; offset += result.ranges[i].count;
      }
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        budget.Step(); if (destinations[i] == no_owner) continue;
        result.operations[cursors[destinations[i].value]++] = OpId{static_cast<std::uint32_t>(i)};
      }
      for (const auto range : result.ranges) {
        budget.Step(); auto first = result.operations.begin() + range.first;
        std::sort(first, first + range.count, [&](OpId a, OpId b) {
          budget.Step(); return result.order->position[a.value] < result.order->position[b.value];
        });
      }
      // Only proved prefix owners remain in the destination column. The
      // caller can keep it instead of reconstructing the inverse of ranges.
      if (retain == PhasePredicateOwnerIndex::kRetain) result.owners = std::move(destinations);
    }
  }
  // The prefix indexes and order certificate survive their scratch and anchors.
  budget.Release(budget.ActiveBytes() - before - index_bytes() - retained_order_bytes);
  return result;
}
PhasePredicatePrefixes IndexPhasePredicatePrefixes(const ValueProgram& graph,
    const EvaluationPlan& plan, std::span<const OpId> roots, TreeCheckBudget& budget,
    std::span<const SelectionRegion> regions, const ReferenceArguments* arguments, PhasePredicateOwnerIndex retain,
    const DominatorTree* admitted_dominators) {
  return IndexPhasePredicate(graph, plan, roots, budget, regions, arguments, std::nullopt, retain, admitted_dominators);
}
void IndexPhasePredicateOwners(const ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const OpId> roots, std::span<std::optional<OpId>> owners,
    TreeCheckBudget& budget, std::span<const SelectionRegion> regions) {
  Require(owners.size() == graph.ops.size());
  // Discovery only proposes which operation belongs to each branch. The
  // operand proof independently establishes its effect order and catch.
  static_cast<void>(IndexPhasePredicate(graph, plan, roots, budget, regions, nullptr, owners,
      PhasePredicateOwnerIndex::kDiscard, nullptr));
}
}  // namespace abcd::source
