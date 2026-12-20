// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_REFERENCE_ARGUMENTS_H_
#define ABCD_SOURCE_REFERENCE_ARGUMENTS_H_
#include "../phase_arena.h"
#include "call_plan.h"
#include "evaluation_aliases.h"
#include "logical_evaluation.h"
#include "logical_regions.h"
#include "phase_evaluation.h"
#include "selection_consumer.h"
#include "tree_checks.h"
#include "../analysis/phased_availability_scope.h"
#include "../analysis/value_flow.h"
#include <limits>
namespace abcd::source {
// A call result can feed another argument after its own Reference has already
// completed. Availability at the outer callee read separates the intervals;
// an actual nested call continues to share the enclosing operand forest.
class ReferenceCompletionOrder {
 public:
  ReferenceCompletionOrder(const analysis::ValueProgram& graph, const EvaluationPlan& plan) : graph_(graph), plan_(plan) {}

  bool BeforeReference(analysis::OpId call, analysis::OpId enclosing) {
    using namespace analysis;
    const auto property = MemberProperty(graph_, plan_, enclosing);
    const auto& invoke = graph_.ops[call.value];
    if (!property || !invoke.result) return false;
    const auto& read = graph_.ops[property->value];
    const auto* result = std::get_if<OpResult>(&graph_.values[invoke.result->value].origin);
    if (!result || result->op != call) return false;
    if ((result->commit || invoke.block != read.block) && !borrowed_ && dominance_.nodes.empty())
      IndexDominators();
    return ValueAvailableAt(graph_, borrowed_ ? *borrowed_ : dominance_, *invoke.result, read.block, read.order);
  }

  // Normal evaluation reaches a dominated operation only after the preceding
  // operation has completed. Phased reads must use explicit Commit sites.
  bool NormalCompletionBefore(analysis::OpId operation, analysis::OpId property) {
    using namespace analysis;
    RequireTree(graph_.phases.empty(), TreeStructureError::kOwnership);
    const auto& before = graph_.ops[operation.value];
    const auto& read = graph_.ops[property.value];
    if (before.block == read.block) return before.order < read.order;
    if (!borrowed_ && dominance_.nodes.empty()) IndexDominators();
    return (borrowed_ ? *borrowed_ : dominance_).Dominates({before.block.value}, {read.block.value});
  }

 private:
  void IndexDominators() {
    using namespace analysis;
    if (const auto* borrowed = PhasedAvailabilityScope::Dominators(graph_)) {
      borrowed_ = borrowed;
      return;
    }

    auto built = BuildValueDominators(graph_, {});
    if (const auto* error = std::get_if<DominatorError>(&built))
      throw *error == DominatorError::kWorkLimit ? TreeStructureError::kWorkLimit :
          *error == DominatorError::kResourceLimit ? TreeStructureError::kResourceLimit : TreeStructureError::kOwnership;
    dominance_ = std::get<DominatorTree>(std::move(built));
    const auto nodes = dominance_.nodes.capacity() * sizeof(DominatorNode);
  }

  const analysis::ValueProgram& graph_;
  const EvaluationPlan& plan_;
  analysis::DominatorTree dominance_;
  const analysis::DominatorTree* borrowed_ = nullptr;
};

enum class ReferenceArgumentCalls : std::uint8_t { kUnplaced, kAllMembers };
// Member References seed eager argument ancestry. A sealed literal keeps its
// seed after call composition. Selection discovery can ask for every original
// member so an already proven argument can be rederived after composition.
// This is a proposal for selection discovery, not relocation permission.
struct ReferenceArguments {
  std::pmr::vector<std::uint8_t> calls;
  // Per operation: 0, or the owning member call's index + 1, or kUnowned for
  // the element tree of a staged indexed array that has no consuming call.
  static constexpr std::uint32_t kUnowned = std::numeric_limits<std::uint32_t>::max();
  std::pmr::vector<std::uint32_t> arguments;
  // Phi edges are argument occurrences too. Retain the same solved forest
  // roots rather than discarding value ownership at a register/phi boundary.
  std::pmr::vector<std::uint32_t> value_roots;
  ReferenceArguments(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
      std::span<const std::uint8_t> member_calls = {},
      ReferenceArgumentCalls domain = ReferenceArgumentCalls::kUnplaced,
      std::span<const SelectionRegion> selections = {},
      std::span<const PhaseSelectionOperand> published = {},
      std::span<const SelectionConsumer> continuations = {})
      : ReferenceArguments(*std::pmr::new_delete_resource(), graph, evaluation, member_calls,
                           domain, selections, published, continuations) {}
  // Only synchronous consumers supply a lexical arena. Discovery may
  // transfer its index to a caller and uses the owning overload above.
  ReferenceArguments(std::pmr::memory_resource& rows,
      const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
      std::span<const std::uint8_t> member_calls = {},
      ReferenceArgumentCalls domain = ReferenceArgumentCalls::kUnplaced,
      std::span<const SelectionRegion> selections = {},
      std::span<const PhaseSelectionOperand> published = {},
      std::span<const SelectionConsumer> continuations = {})
      : calls(&rows), arguments(&rows), value_roots(&rows) {
    using namespace analysis;
    RequireTree((member_calls.empty() || member_calls.size() == graph.ops.size()) &&
                    (continuations.empty() || continuations.size() == graph.ops.size()),
                TreeStructureError::kOwnership);
    calls.resize(graph.ops.size()); arguments.resize(graph.ops.size());
    value_roots.resize(graph.values.size());
    bool has_member = false;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      if (!member_calls.empty()) {
        calls[i] = member_calls[i];
        has_member |= calls[i] != 0;
        continue;
      }
      const auto property = MemberProperty(graph, evaluation, OpId{static_cast<std::uint32_t>(i)});
      if (!property) continue;
      const auto placement = BeforeLogicalFusion(graph, evaluation, property->value);
      calls[i] = domain == ReferenceArgumentCalls::kAllMembers ||
          (placement.kind == EvaluationKind::kRoot && placement.temporary == TemporaryReason::kCrossRegionValue);
      has_member |= calls[i] != 0;
    }
    // Without a member argument, sealed literal or staged indexed array,
    // no parent link can propagate a nonzero root. Keep the dense zero
    // columns for callers that index operations and phi results directly.
    if (!has_member && evaluation.literal_fields.objects.empty() && !evaluation.literals) {
      // This index is also built before independent placement validation.
      // Keep the checks for consumer IDs that would otherwise be followed.
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        const auto& current = evaluation.operations[i];
        const auto placement = BeforeLogicalFusion(graph, evaluation, i);
        if (i < evaluation.assignment_consumers.size() && evaluation.assignment_consumers[i]) {
          RequireTree(evaluation.assignment_consumers[i]->value < graph.uses.size(), TreeStructureError::kOwnership);
        } else if (evaluation.flow == EvaluationFlow::kNormal &&
                   current.kind == EvaluationKind::kPredicateSnapshot && current.consumer) {
          RequireTree(current.consumer->value < graph.uses.size(), TreeStructureError::kOwnership);
        } else if ((placement.kind == EvaluationKind::kInline || placement.kind == EvaluationKind::kPhiInput ||
                    placement.kind == EvaluationKind::kNestedLiteral) && placement.consumer) {
          RequireTree(placement.consumer->value < graph.uses.size(), TreeStructureError::kOwnership);
        }
      }
      return;
    }
    {
      using Node = std::variant<OpId, ValueId>;
      PhaseArena memory;
      std::pmr::vector<std::optional<Node>> op_parents{&memory}, value_parents{&memory};
      std::pmr::vector<std::uint8_t> indexed{&memory};
      op_parents.resize(graph.ops.size());
      value_parents.resize(graph.values.size());
      indexed.resize(graph.ops.size());
      const auto parent=[&](const Node& node)->std::optional<Node>& {
        if(const auto* op=std::get_if<OpId>(&node))return op_parents[op->value];
        return value_parents[std::get<ValueId>(node).value];
      };
      const auto root=[&](const Node& node)->std::uint32_t& {
        if(const auto* op=std::get_if<OpId>(&node))return arguments[op->value];
        return value_roots[std::get<ValueId>(node).value];
      };
      const auto slot = [&](const Node& node) {
        if (const auto* op = std::get_if<OpId>(&node)) return std::size_t{op->value};
        return arguments.size() + std::get<ValueId>(node).value;
      };
      // The raw observations are only needed to establish the parents and
      // local candidates. Destroy their census before visiting that forest.
      {
        std::pmr::vector<std::optional<OpId>> definitions{&memory};
        std::pmr::vector<std::optional<UseId>> sole{&memory};
        std::pmr::vector<std::optional<ValueId>> keep{&memory};
        std::pmr::vector<std::uint8_t> multiple{&memory}, multiple_keeps{&memory}, literals{&memory};
        definitions.resize(graph.ops.size());
        sole.resize(graph.values.size());
        keep.resize(graph.values.size());
        multiple.resize(graph.values.size());
        multiple_keeps.resize(graph.values.size());
        literals.resize(graph.ops.size());
        if(evaluation.literals) for(const auto& object:evaluation.literals->objects) {
          literals[object.allocation.value]=1; indexed[object.allocation.value]=object.indexed_first.has_value();
          for(std::uint32_t d=0;d<object.count;++d) {
            const auto field=evaluation.literals->definitions[object.first+d];
            definitions[field.value]=object.allocation;op_parents[field.value]=object.allocation;
          }
        }
        // The verified array plan owns both element/spread steps and internal
        // cursor operations. Treat its destination uses like object definition
        // bases, so only external observations decide whether the allocation
        // has a unique route to the call. No event moves under this index.
        if (const auto* arrays = ArrayInitializations(evaluation)) {
          for (const auto& array : arrays->arrays) {
            literals[array.allocation.value] = 1;
            for (const auto& step : std::span(arrays->steps).subspan(array.first, array.count)) {
              definitions[step.operation.value] = array.allocation;
              op_parents[step.operation.value] = array.allocation;
            }
          }
        }
        // Verification can reach this forest before checking placements.
        // Check plan-supplied consumer IDs before following their owners.
        const auto use_owner = [&](UseId id) -> const Node& {
          RequireTree(id.value < graph.uses.size(), TreeStructureError::kOwnership);
          return graph.uses[id.value].owner;
        };
        const auto construction_base = [&](UseId input, OpId allocation) {
          const auto* definition = std::get_if<OpId>(&use_owner(input));
          return definition && definitions[definition->value] == allocation &&
              graph.ops[definition->value].first_use == input;
        };
        // Canonical observations exclude only certified identity transports and
        // a literal's own construction base. Original phi edges remain real uses.
        for(std::size_t i=0;i<graph.uses.size();++i) {
          const auto& use=graph.uses[i];
          if(use.life!=ValueLife::kLive || IsIdentityPhiInput(evaluation,use) ||
              (i < evaluation.assignment_values.size() && evaluation.assignment_values[i])) continue;
          const auto* owner=std::get_if<OpId>(&use.owner);
          if(owner && (evaluation.operations[owner->value].kind==EvaluationKind::kAlias ||
              evaluation.operations[owner->value].kind==EvaluationKind::kElidedPure))continue;
          const auto operand=ResolveEvaluationOperand(evaluation,use.operand);
          const auto* value=std::get_if<ValueId>(&operand);if(!value)continue;
          const auto* origin=std::get_if<OpResult>(&graph.values[value->value].origin);
          const UseId input{static_cast<std::uint32_t>(i)};
          if (origin && construction_base(input, origin->op)) continue;
          if(sole[value->value])multiple[value->value]=1;else sole[value->value]=input;
          if(const auto* phi=std::get_if<ValueId>(&use.owner)) {
            if(keep[value->value] && keep[value->value]!=*phi)multiple_keeps[value->value]=1;
            else keep[value->value]=*phi;
          }
        }
        const auto attach=[&](const Node& node,UseId id) {
          const auto& target = use_owner(id);
          const auto* owner = std::get_if<OpId>(&target);
          parent(node) = target;
          if(owner && calls[owner->value] && graph.uses[id.value].role==OperandRole::kArgument)root(node)=owner->value+1;
        };
        // Member updates establish their argument forest before predicate
        // snapshots are committed. Replay must use the same original phi
        // observations, even after a snapshot has acquired a predicate use.
        // Selection discovery instead follows the published assignment.
        const bool follow_snapshot_assignments =
            member_calls.empty() && evaluation.flow == EvaluationFlow::kNormal;
        for(std::size_t i=0;i<graph.ops.size();++i) {
          if(definitions[i])continue;
          const OpId node{static_cast<std::uint32_t>(i)};const auto& op=graph.ops[i];
          const auto placement=BeforeLogicalFusion(graph,evaluation,i);
          const auto value=op.result?std::optional{ResolveEvaluationValue(evaluation,*op.result)}:std::nullopt;
          const auto& current = evaluation.operations[i];
          // A resultless store supplies the assignment's exact consumer.
          // The original RHS and reference operands reach it via this store.
          if (i < evaluation.assignment_consumers.size() && evaluation.assignment_consumers[i]) {
            attach(node, *evaluation.assignment_consumers[i]);
            continue;
          }
          // Follow the snapshot's exact assignment occurrence while
          // discovering selections as well as while indexing known ones.
          // Later reads of the binding add no execution ancestry. A literal
          // can also be saved at its own definition's base. That use already
          // belongs to the allocation, whose parent is its external observer.
          if (follow_snapshot_assignments &&
              current.kind == EvaluationKind::kPredicateSnapshot && current.consumer &&
              !construction_base(*current.consumer, node)) {
            attach(node, *current.consumer);
            continue;
          }
          // A field RHS is restored as an effect snapshot after literal fusion.
          // Its sole original observation still proposes the same argument owner;
          // the consuming domain independently proves movement and effect order.
          if(literals[i] || (placement.kind==EvaluationKind::kRoot &&
              (placement.temporary==TemporaryReason::kCrossRegionValue ||
               placement.temporary==TemporaryReason::kEffectSnapshot))) {
            if(value && sole[value->value] && !multiple[value->value])attach(node,*sole[value->value]);
          } else if(placement.kind==EvaluationKind::kPredicateSnapshot ||
              (placement.kind==EvaluationKind::kRoot && placement.temporary==TemporaryReason::kMultipleUses)) {
            if(value && keep[value->value] && !multiple_keeps[value->value])parent(node)=*keep[value->value];
          } else if((placement.kind==EvaluationKind::kInline || placement.kind==EvaluationKind::kPhiInput ||
              placement.kind==EvaluationKind::kNestedLiteral) && placement.consumer)
            attach(node,*placement.consumer);
        }
        if (member_calls.empty()) for (const auto& object : evaluation.literal_fields.objects) {
          const auto allocation = object.allocation;
          RequireTree(allocation.value < graph.ops.size() && object.call.value < graph.ops.size() &&
              object.argument.value < graph.uses.size(), TreeStructureError::kOwnership);
          const auto& use = graph.uses[object.argument.value];
          const auto value = graph.ops[allocation.value].result;
          // The argument's original sole observation remains the boundary of
          // the forest. A new use or different argument may not inherit it.
          if (!literals[allocation.value] || !value ||
              use.life != ValueLife::kLive || use.role != OperandRole::kArgument ||
              use.owner != decltype(use.owner){object.call} ||
              MemberProperty(graph, evaluation, object.call) != object.callee) continue;
          const auto canonical = ResolveEvaluationValue(evaluation, *value);
          if (!multiple[canonical.value] && sole[canonical.value] == object.argument)
            root(allocation) = object.call.value + 1;
        }
        for(std::size_t i=0;i<graph.values.size();++i) {
          if(std::holds_alternative<PhiDefinition>(graph.values[i].origin) && sole[i] && !multiple[i])
            attach(ValueId{static_cast<std::uint32_t>(i)},*sole[i]);
        }
        // A discovered normal selection links its predicate to its result
        // just as an eager operation links its inputs to its output. Earlier
        // selections may supply the predicate after another selection. Join
        // the existing ancestry here; the reference's interval still proves
        // their exact order, ownership and restoration of the callee.
        for (const auto& selection : selections) {
          if (selection.parent || !selection.complete_phi) continue;
          op_parents[selection.branch.value] = selection.merged;
          if (continuations.empty()) continue;
          const auto& consumer = continuations[selection.branch.value];
          if (consumer.kind != SelectionExitKind::kPredicateKeep || !consumer.keep) continue;
          // The verified test and its retained edge observe one selection
          // operand. Use its actual phi edge in the same ancestry forest.
          const auto& keep = graph.uses[consumer.keep->value];
          if (const auto* phi = std::get_if<ValueId>(&keep.owner))
            value_parents[selection.merged.value] = *phi;
        }
        // The immediate retry already has the published phased plan. Its
        // selected predicate controls the same argument value as the phi
        // inputs. Reconnect that dependency in this forest without running
        // selection discovery again. A control-only child owns no value.
        for (const auto& selection : published) {
          if (evaluation.logical_values[selection.value.value] == selection.branch)
            op_parents[selection.branch.value] = selection.value;
        }
      }
      ReferenceCompletionOrder order(graph, evaluation);
      enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
      std::pmr::vector<Visit> op_state{&memory}, value_state{&memory};
      op_state.resize(graph.ops.size());
      value_state.resize(graph.values.size());
      const auto state=[&](const Node& node)->Visit& {
        if(const auto* op=std::get_if<OpId>(&node))return op_state[op->value];
        return value_state[std::get<ValueId>(node).value];
      };
      // A functional use forest reaches arbitrary literal/phi nesting without
      // a fixed propagation count. Cycles acquire no call owner. This is only
      // a discovery seed: scope, escape, effects and exceptions are proved by
      // the consuming selection/literal/reference analyses before publication.
      // Before resolution each root slot holds its own candidate. Only a done
      // node publishes an inherited root. Each active node has consumed its
      // outgoing parent link, so the same slot can link back along the walk.
      const auto resolve = [&](Node first) {
        if (state(first) == Visit::kDone) return;
        std::optional<Node> pending = first;
        std::optional<Node> path;
        while (pending && state(*pending) == Visit::kUnseen) {
          const auto at = *pending;
          pending = parent(at);
          parent(at) = path;
          path = at;
          state(at) = Visit::kActive;
        }
        const bool cycle = pending && state(*pending) == Visit::kActive;
        auto found = pending && !cycle ? root(*pending) : 0;
        auto unplaced = pending && !cycle && !unplaced_arguments_.empty() ? unplaced_arguments_[slot(*pending)] : 0;
        while (path) {
          const auto at = *path;
          path = parent(at);
          const auto* op = std::get_if<OpId>(&at);
          const auto call = root(at);
          if ((!found || found == kUnowned) && !cycle) {
            // An enclosing private array certifies element ancestry. It does
            // not own a nested member call's arguments as a Reference.
            if (call) found = call;
            else if (!found && op && indexed[op->value]) found = kUnowned;
          } else if (!cycle && call && call != found &&
              !PendingProperty(graph, evaluation, CallForRoot(found)) && PendingProperty(graph, evaluation, CallForRoot(call))) {
            // Keep a direct argument demand when the enclosing root names
            // a different call. Its original wire can include register copies.
            unplaced = call;
          }
          if (op && calls[op->value]) {
            if (found && found != kUnowned && order.BeforeReference(*op, OpId{found - 1})) found = 0;
            if (unplaced && order.BeforeReference(*op, OpId{unplaced - 1})) unplaced = 0;
          }
          if (unplaced) {
            if (unplaced_arguments_.empty()) unplaced_arguments_.resize(arguments.size() + value_roots.size());
            unplaced_arguments_[slot(at)] = unplaced;
          }
          root(at)=found;state(at)=Visit::kDone;
        }
      };
      for(std::size_t i=0;i<graph.ops.size();++i){resolve(OpId{static_cast<std::uint32_t>(i)});}
      for(std::size_t i=0;i<graph.values.size();++i){resolve(ValueId{static_cast<std::uint32_t>(i)});}
    }
  }
  std::size_t RetainedBytes() const {
    return calls.capacity() * sizeof(std::uint8_t) +
        (arguments.capacity() + value_roots.capacity() + unplaced_arguments_.capacity()) * sizeof(std::uint32_t);
  }
  // The value's one live use; at most two uses are inspected.
  static const analysis::OperandUse* SoleUse(const analysis::ValueProgram& graph, analysis::ValueId value) {
    const analysis::OperandUse* only = nullptr;
    for (auto use = graph.values[value.value].first_use; use; use = graph.uses[use->value].next) {
      if (graph.uses[use->value].life != analysis::ValueLife::kLive) continue;
      if (only) return nullptr;
      only = &graph.uses[use->value];
    }
    return only;
  }
  bool Contains(const analysis::OperandUse& use) const { return Owning(use) != 0; }
  // The member call whose argument tree holds this occurrence or operation.
  std::optional<analysis::OpId> ArgumentCall(const analysis::OperandUse& use) const {
    return CallForRoot(Owning(use));
  }
  std::optional<analysis::OpId> ArgumentCall(analysis::OpId operation) const {
    return CallForRoot(arguments[operation.value]);
  }
  std::optional<analysis::OpId> PendingMemberProperty(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
      const analysis::OperandUse& use) const {
    return PendingProperty(graph, plan, ArgumentCall(use));
  }
  std::optional<analysis::OpId> PendingArgumentCall(const analysis::ValueProgram& graph,
      const EvaluationPlan& plan, const analysis::OperandUse& use) const {
    const auto enclosing = ArgumentCall(use);
    if (PendingProperty(graph, plan, enclosing)) return enclosing;
    // The enclosing Reference can already be placed while a nested call
    // still needs its own argument interval and original callee read.
    const auto* immediate = std::get_if<analysis::OpId>(&use.owner);
    if (use.role == analysis::OperandRole::kArgument && immediate && *immediate != enclosing &&
        calls[immediate->value] && PendingProperty(graph, plan, *immediate)) return *immediate;
    if (unplaced_arguments_.empty()) return {};
    const auto slot = immediate ? immediate->value : arguments.size() + std::get<analysis::ValueId>(use.owner).value;
    const auto local = CallForRoot(unplaced_arguments_[slot]);
    return PendingProperty(graph, plan, local) ? local : std::nullopt;
  }
  bool NeedsMemberArgument(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
      const analysis::OperandUse& use) const {
    return PendingArgumentCall(graph, plan, use).has_value();
  }
  // A reference argument or a selected array operand replays the member
  // read and invocation together. Count the base once in both region
  // discovery and consumer verification. Keep unrelated receiver uses live.
  bool ReceiverTransport(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
      const analysis::OperandUse& use, bool follow_copies = false) const {
    if (!IsMemberReceiver(graph, plan, use, follow_copies)) return false;
    if (ArgumentCall(use)) return true;
    if (!HasArraySelections(plan)) return false;
    const auto* value = std::get_if<analysis::ValueId>(&use.operand);
    const auto property = MemberProperty(graph, plan, std::get<analysis::OpId>(use.owner));
    return value && property && SelectedArrayInput(plan, graph.ops[property->value].first_use) == *value;
  }
  // Query the original callee occurrence even after the plan places it.
  static std::optional<analysis::OpId> PendingProperty(const analysis::ValueProgram& graph,
      const EvaluationPlan& plan, std::optional<analysis::OpId> call) {
    const auto property = call ? MemberProperty(graph, plan, *call) : std::nullopt;
    if (!property) return {};
    const auto placement = BeforeLogicalFusion(graph, plan, property->value);
    if (placement.kind == EvaluationKind::kRoot && placement.temporary == TemporaryReason::kCrossRegionValue)
      return property;
    return {};
  }
 private:
  std::vector<std::uint32_t> unplaced_arguments_;
  static std::optional<analysis::OpId> CallForRoot(std::uint32_t owner) {
    if (!owner || owner == kUnowned) return {};
    return analysis::OpId{owner - 1};
  }
  std::uint32_t Owning(const analysis::OperandUse& use) const {
    const auto* owner = std::get_if<analysis::OpId>(&use.owner);
    if (!owner) return value_roots[std::get<analysis::ValueId>(use.owner).value];
    const auto enclosing = arguments[owner->value];
    if (enclosing && enclosing != kUnowned) return enclosing;
    if (calls[owner->value] && use.role == analysis::OperandRole::kArgument) return owner->value + 1;
    return enclosing;
  }
};
}  // namespace abcd::source
#endif
