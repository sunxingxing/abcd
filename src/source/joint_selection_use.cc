// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "joint_selection_use.h"
#include "evaluation_plan.h"
#include "evaluation_aliases.h"
#include "logical_evaluation.h"
#include "call_plan.h"
#include "phase_evaluation.h"
#include "tree_checks.h"
#include "control_plan.h"
#include "forward_control.h"
#include "logical_regions.h"
#include "reference_arguments.h"
#include <algorithm>
namespace abcd::source {
namespace {
using namespace analysis;
bool Pure(const ValueOp& op) {
  return op.normal==LanguageEffect::kNone && op.before_throw==LanguageEffect::kNone &&
      op.exceptional==ExceptionalCompletion::kImpossible;
}
bool Kept(const OpEvaluation& placement) {
  return placement.kind==EvaluationKind::kRoot && placement.temporary==TemporaryReason::kMultipleUses;
}
// A fused field restores its RHS to an effect snapshot. The original sole
// occurrence still supplies candidate ancestry, not permission to replay it.
// Domain and joint-use verification retain the observation and order proofs.
bool Saved(const OpEvaluation& placement) {
  return placement.kind==EvaluationKind::kRoot &&
      (placement.temporary==TemporaryReason::kCrossRegionValue ||
       placement.temporary==TemporaryReason::kEffectSnapshot);
}
bool PredicateInput(const ValueProgram& graph,const EvaluationPlan& plan,const OperandUse& use) {
  const auto* owner=std::get_if<OpId>(&use.owner); if(!owner) return false;
  const auto& op=graph.ops[owner->value];
  if(!Pure(op)) return false;
  const auto placement=BeforeLogicalFusion(graph,plan,owner->value);
  if(placement.kind!=EvaluationKind::kInline || !placement.consumer) return false;
  if(const auto* unary=std::get_if<ValueUnary>(&op.operation))
    return unary->op==UnaryOperator::kToBoolean || unary->op==UnaryOperator::kLogicalNot;
  const auto* binary=std::get_if<ValueBinary>(&op.operation);
  if(!binary || op.use_count!=2 || (binary->op!=BinaryOperator::kStrictEqual && binary->op!=BinaryOperator::kStrictNotEqual)) return false;
  const auto other=op.first_use.value+(static_cast<std::size_t>(&use-graph.uses.data())==op.first_use.value?1:0);
  const auto operand=ResolveEvaluationOperand(plan,graph.uses[other].operand);
  const auto* constant=std::get_if<SpecialValue>(&operand);
  return constant && (*constant==SpecialValue::kNull || *constant==SpecialValue::kUndefined);
}
// The base of the member read guarded by this value's tests. The read's result
// reaches the guard's join as one arm.
bool MemberBase(const ValueProgram& graph,const EvaluationPlan& plan,const OperandUse& use) {
  const auto* owner=std::get_if<OpId>(&use.owner);
  if(!owner || use.role!=OperandRole::kBase) return false;
  const auto& operation=graph.ops[owner->value].operation;
  if(!std::holds_alternative<ValueNamedRead>(operation) && !std::holds_alternative<ValuePropertyRead>(operation)) return false;
  const auto placement=BeforeLogicalFusion(graph,plan,owner->value);
  return placement.kind==EvaluationKind::kPhiInput || placement.kind==EvaluationKind::kInline;
}
// `(a || b)?.c()`: the guarded call's receiver is another read of the value.
bool GuardedReceiver(const ValueProgram& graph,const OperandUse& use) {
  const auto* owner=std::get_if<OpId>(&use.owner);
  return owner && use.role==OperandRole::kReceiver && std::holds_alternative<ValueInvoke>(graph.ops[owner->value].operation);
}
}
namespace {
enum class JointLiteralKind : std::uint8_t { kOrdinary, kIndexed, kNativeObject };

// An absent local follow can mean that the enclosing arm owns the join.
// Borrow the checked control layout. These boundaries propose value ancestry;
// publishing a selection still requires its exact incoming edges and effects.
void IndexEnclosingJoins(const ControlPlan& control,
    std::span<std::optional<analysis::WorkBlockId>> joins, TreeCheckBudget& budget) {
  const auto retained = budget.ActiveBytes();
  {
    struct Path { ControlId entry; std::optional<ControlId> stop; };
    std::vector<Path> pending;
    budget.Array(pending, control.nodes.size());
    std::size_t count = 0;
    const auto push = [&](std::optional<ControlId> entry, std::optional<ControlId> stop) {
      if (!entry || entry == stop) return;
      RequireTree(count < pending.size(), TreeStructureError::kOwnership);
      pending[count++] = {*entry, stop};
    };
    push(control.entry, {});
    while (count) {
      const auto path = pending[--count];
      for (auto at = std::optional{path.entry}; at && at != path.stop; at = control.nodes[at->value].next) {
        budget.Step();
        const auto& node = control.nodes[at->value];
        const auto join = node.next ? node.next : path.stop;
        if (node.arms && std::holds_alternative<std::monostate>(node.synthetic)) {
          if (!joins[at->value] && !node.next && join &&
              std::holds_alternative<std::monostate>(control.nodes[join->value].synthetic))
            joins[at->value] = control.nodes[join->value].block;
          if (node.decision) {
            // Follow the test chain once. Its last predicate schedules the
            // shared arm and the final fallback.
            const auto& decision = *node.decision;
            const auto test = decision.predicate.value_or(decision.evaluate);
            push(decision.evaluate, test);
            push(test, join);
          } else {
            push(node.arms->taken, join);
            push(node.arms->fallthrough, join);
          }
        } else if (const auto* loop = std::get_if<LoopControl>(&node.synthetic)) {
          push(control.loops[loop->loop.value].body, {});
        } else if (const auto* region = std::get_if<RegionControl>(&node.synthetic)) {
          push(control.forward_regions->regions[region->scope.value].body, {});
        }
      }
    }
  }
  budget.Release(budget.ActiveBytes() - retained);
}

// The allocation of a literal aggregate whose own field definitions store into
// it; those base uses are the aggregate's construction, not observations.
// A staged indexed array (`[x, y]`) stores its elements the same way.
std::optional<analysis::ValueId> LiteralBase(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    analysis::OpId owner, std::span<const JointLiteralKind> literal_kinds) {
  using namespace analysis;
  const auto& op = graph.ops[owner.value];
  const bool element = std::holds_alternative<ValueIndexedWrite>(op.operation);
  const auto* literals = plan.literals ? &*plan.literals : nullptr;
  const bool computed = IsComputedDataDefinition(op.operation) && IsStagedLiteral(literals, owner);
  if ((!std::holds_alternative<ValueOwnWrite>(op.operation) && !element && !computed) ||
      op.use_count != (computed ? 3U : 2U)) return {};
  const auto operand = ResolveEvaluationOperand(plan, graph.uses[op.first_use.value].operand);
  const auto* base = std::get_if<ValueId>(&operand);
  const auto* result = base ? std::get_if<OpResult>(&graph.values[base->value].origin) : nullptr;
  if (!result) return {};
  if (element) return literal_kinds[result->op.value] == JointLiteralKind::kIndexed ?
      std::optional{*base} : std::nullopt;
  const auto* allocation = std::get_if<ValueObjectAllocation>(&graph.ops[result->op.value].operation);
  // A checked staged definition retains its original private allocation
  // through the exact base occurrence. The regional buffer is optional;
  // the joint use and native field interval still prove every observation.
  if (!allocation || (!allocation->literal && !computed && !IsStagedLiteral(literals, owner))) return {};
  return *base;
}
}  // namespace
static std::vector<JointSelectionUse> DeriveJointSelectionUses(const ValueProgram& graph,
    const EvaluationPlan& plan, const ControlPlan* control, TreeCheckBudget& budget,
    std::optional<std::span<const JointSelectionUse>> published = {},
    std::span<const SelectionRegion> discovered = {}) {
  using namespace analysis;
  struct Uses {
    std::optional<UseId> only, keep, base, receiver_use, save;
    std::size_t predicates = 0;
    bool other = false, invalid = false, receiver = false, repeated_receiver = false, early_read = false;
  };
  std::vector<Uses> uses;
  std::vector<JointLiteralKind> literal_kinds;
  budget.Array(literal_kinds, graph.ops.size());
  if (plan.literals) for (const auto& object : plan.literals->objects) {
    budget.Step();
    auto& kind = literal_kinds[object.allocation.value];
    if (object.indexed_first) kind = JointLiteralKind::kIndexed;
    else if (!published && object.requires_native)
      kind = JointLiteralKind::kNativeObject;
  }
  budget.Array(uses,graph.values.size());
  std::optional<ValueFlowProof> checked_flow;
  const auto dominators = [&]() -> const DominatorTree& {
    if (!checked_flow) {
      auto checked = VerifyValueFlow(graph, budget.Remaining());
      if (const auto* error = std::get_if<ValueAvailabilityError>(&checked)) {
        if (*error == ValueAvailabilityError::kWorkLimit) throw TreeStructureError::kWorkLimit;
        if (*error == ValueAvailabilityError::kResourceLimit) throw TreeStructureError::kResourceLimit;
        throw TreeStructureError::kOwnership;
      }
      checked_flow = std::get<ValueFlowProof>(std::move(checked));
      budget.Admit(checked_flow->allocated_bytes, 1); budget.Step(checked_flow->work);
      budget.Release(checked_flow->allocated_bytes - checked_flow->RetainedBytes());
    }
    return checked_flow->dominators;
  };
  const auto precedes = [&](UseId current, UseId previous) {
    const auto& a = graph.ops[std::get<OpId>(graph.uses[current.value].owner).value];
    const auto& b = graph.ops[std::get<OpId>(graph.uses[previous.value].owner).value];
    return a.block == b.block ? std::pair{a.order, current} < std::pair{b.order, previous} :
        dominators().Dominates({a.block.value}, {b.block.value});
  };
  const auto assignment_result = [&](std::size_t i) {
    return i < plan.assignment_values.size() && plan.assignment_values[i].has_value();
  };
  for(std::size_t i=0;i<graph.uses.size();++i) {
    budget.Step();const auto& use=graph.uses[i];
    if(use.life!=ValueLife::kLive || IsIdentityPhiInput(plan,use) || assignment_result(i))continue;
    if(const auto* owner=std::get_if<OpId>(&use.owner)) {
      const auto kind=plan.operations[owner->value].kind;
      if(kind==EvaluationKind::kAlias || kind==EvaluationKind::kElidedPure)continue;
    }
    const auto input=ResolveEvaluationOperand(plan,use.operand);const auto* value=std::get_if<ValueId>(&input);if(!value)continue;
    // A literal's own field definitions store into it: not a separate use.
    if(const auto* owner=std::get_if<OpId>(&use.owner); owner && i==graph.ops[owner->value].first_use.value &&
        LiteralBase(graph,plan,*owner,literal_kinds)==*value)continue;
    auto& set=uses[value->value];if(set.only)set.other=true;else set.only=UseId{static_cast<std::uint32_t>(i)};
    if (use.role == OperandRole::kArgument && use.purpose == ReadPurpose::kOperand &&
        std::holds_alternative<PhiDefinition>(graph.values[value->value].origin)) {
      if (const auto* call = std::get_if<OpId>(&use.owner)) {
        if (const auto property = MemberProperty(graph, plan, *call)) {
          const auto placement = BeforeLogicalFusion(graph, plan, property->value);
          const UseId occurrence{static_cast<std::uint32_t>(i)};
          if (placement.kind == EvaluationKind::kRoot && placement.temporary == TemporaryReason::kCrossRegionValue &&
              (!set.save || precedes(occurrence, *set.save))) set.save = occurrence;
        }
      }
    }
    if(std::holds_alternative<ValueId>(use.owner) && use.role==OperandRole::kPhiInput && use.incoming && std::holds_alternative<EdgeId>(*use.incoming)) {
      if(set.keep)set.invalid=true;else set.keep=UseId{static_cast<std::uint32_t>(i)};
    } else if(PredicateInput(graph,plan,use)) {++set.predicates;}
    else if(!set.base && MemberBase(graph,plan,use)) set.base=UseId{static_cast<std::uint32_t>(i)};
    else if(GuardedReceiver(graph,use)) {
      set.receiver=true;
      if(set.receiver_use)set.repeated_receiver=true;
      else set.receiver_use=UseId{static_cast<std::uint32_t>(i)};
    }
    else set.invalid=true;
  }
  const auto needs_test_save = [&](ValueId value) {
    const auto& set = uses[value.value];
    return set.invalid && set.predicates && std::holds_alternative<PhiDefinition>(graph.values[value.value].origin);
  };
  bool has_test_saves = false, has_saves = false;
  for (std::uint32_t i = 0; i < uses.size(); ++i) {
    budget.Step();
    has_test_saves |= needs_test_save({i});
    has_saves |= uses[i].save && uses[i].other;
  }
  // Preserve existing joint truth/keep ownership. If an ordinary downstream
  // read prevents that proof, the pure test itself is an eager save candidate.
  if (has_test_saves) for (std::uint32_t i = 0; i < graph.uses.size(); ++i) {
    budget.Step(); const auto& use = graph.uses[i];
    if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use) || assignment_result(i)) continue;
    const auto input = ResolveEvaluationOperand(plan, use.operand);
    const auto* value = std::get_if<ValueId>(&input);
    if (!value || !needs_test_save(*value) || !PredicateInput(graph, plan, use)) continue;
    const auto kind = plan.operations[std::get<OpId>(use.owner).value].kind;
    if (kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure) continue;
    auto& save = uses[value->value].save;
    if (!save || precedes({i}, *save)) save = UseId{i};
    has_saves = true;
  }
  // A retained selection can save its value at its first eager use.
  // Every later SSA occurrence must be after that successful evaluation,
  // including phi reads on departures and cycles. The Reference domain still
  // has to prove the order of callee, arguments and the selected expression.
  if (has_saves) {
    for (std::uint32_t i = 0; i < graph.uses.size(); ++i) {
      budget.Step();
      const auto& use = graph.uses[i];
      if (use.life != ValueLife::kLive || IsIdentityPhiInput(plan, use) || assignment_result(i)) continue;
      const auto input = ResolveEvaluationOperand(plan, use.operand);
      const auto* value = std::get_if<ValueId>(&input);
      if (!value) continue;
      auto& set = uses[value->value];
      if (!set.save || !set.other || set.early_read || set.save == UseId{i}) continue;
      const auto& save = graph.ops[std::get<OpId>(graph.uses[set.save->value].owner).value];
      if (const auto* reader = std::get_if<OpId>(&use.owner)) {
        const auto kind = plan.operations[reader->value].kind;
        if (kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure) continue;
        const auto& op = graph.ops[reader->value];
        set.early_read = op.block == save.block ? std::pair{op.order, UseId{i}} < std::pair{save.order, *set.save} :
            !dominators().Dominates({save.block.value}, {op.block.value});
      } else {
        const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
        set.early_read = !edge || !dominators().Dominates({save.block.value}, {graph.edges[edge->value].source.value});
      }
    }
  }
  if (checked_flow) {
    const auto bytes = checked_flow->RetainedBytes();
    checked_flow.reset(); budget.Release(bytes);
  }
  const auto eager_save = [](const Uses& set) { return set.save && set.other && !set.early_read; };
  // A native member Reference evaluates its base once. Its explicit VM
  // receiver is that same observation only when the actual callee read and
  // receiver identity agree. Additional reads remain outside this proof.
  const auto member_reference = [&](const Uses& set) {
    if(set.keep || !set.base || !set.receiver_use || set.repeated_receiver || set.predicates || set.invalid)return false;
    const auto& receiver=graph.uses[set.receiver_use->value];
    if(!IsMemberReceiver(graph,plan,receiver))return false;
    const auto property=MemberProperty(graph,plan,std::get<OpId>(receiver.owner));
    return property && graph.uses[set.base->value].owner==decltype(receiver.owner){*property} &&
        graph.ops[property->value].first_use==*set.base;
  };
  const auto observed = [&](std::size_t i) {
    const auto& set = uses[i];
    return eager_save(set) || (std::holds_alternative<PhiDefinition>(graph.values[i].origin) && (set.keep || set.base) &&
        !(set.keep && (set.base || set.receiver)) && !set.invalid &&
        (set.predicates || member_reference(set)));
  };
  const auto listed = [&](std::size_t i) {
    budget.Step(1 + std::bit_width(published->size()));
    const auto found = std::ranges::lower_bound(*published, ValueId{static_cast<std::uint32_t>(i)},
        {}, &JointSelectionUse::value);
    return found != published->end() && found->value.value == i;
  };
  using Owner = decltype(JointSelectionUse::owner);
  std::vector<std::optional<Owner>> roots;
  if (!published) {
    budget.Array(roots,graph.values.size());
    if (const auto* arrays = ArrayInitializations(plan)) {
      // The exact selected operand is a local evaluation consumer. Its
      // incoming tested-and-kept values can use the same joint proof as a
      // standalone selection. The array still verifies every occurrence.
      for (const auto occurrence : arrays->selection_order) {
        budget.Step();
        if (const auto input = SelectedArrayInput(plan, occurrence)) roots[input->value] = JointLocalOwner{};
      }
    }
    const auto retained = budget.ActiveBytes();
    std::vector<std::optional<ValueId>> parents;
    std::vector<ValueId> path;
    enum class Visit : std::uint8_t {kUnseen,kActive,kDone};
    std::vector<Visit> visited;
    std::vector<std::optional<OpId>> deciders;
    budget.Array(parents,graph.values.size());
    budget.Array(path,graph.values.size());budget.Array(visited,graph.values.size());
    for(std::size_t i=0;i<uses.size();++i) {
      budget.Step();const auto& set=uses[i];
      // A tested-and-kept operation result (`o[k] ?? d`) routes like a joint phi;
      // only phis are published below.
      const auto* produced=std::get_if<OpResult>(&graph.values[i].origin);
      const bool kept_root=produced && Kept(BeforeLogicalFusion(graph,plan,produced->op.value));
      const bool phi=std::holds_alternative<PhiDefinition>(graph.values[i].origin);
      const bool joint=(phi || kept_root) && set.keep && !set.base && !set.receiver && set.predicates && !set.invalid;
      // An intermediate call result can be the next Reference's base and
      // receiver. Follow that same source occurrence for operation results
      // so an earlier guarded selection reaches the enclosing consumer.
      const bool guarded = (phi && !set.keep && set.base && set.predicates && !set.invalid) ||
          member_reference(set);
      auto use = eager_save(set) ? set.save : joint ? set.keep : guarded ? set.base :
          !set.other ? set.only : std::nullopt;
      if (!use && produced) {
        // A checked snapshot assigns the operation at one eager use. Its
        // remaining reads observe that saved value, so follow the assignment
        // to find the enclosing argument. This only proposes ancestry.
        const auto& placement = plan.operations[produced->op.value];
        if (placement.kind == EvaluationKind::kPredicateSnapshot) use = placement.consumer;
      }
      if (!use) continue;
      if (const auto* store = std::get_if<OpId>(&graph.uses[use->value].owner);
          store && store->value < plan.assignment_consumers.size()) {
        if (const auto consumer = plan.assignment_consumers[store->value]) {
          // The forest is indexed by SSA value. The stored value stands for
          // the assignment's syntax node and connects to its exact consumer.
          // Base/key operands reach the same node through the stored value.
          const auto input = ResolveEvaluationOperand(plan, graph.uses[consumer->value].operand);
          const auto* stored = std::get_if<ValueId>(&input);
          RequireTree(stored, TreeStructureError::kOwnership);
          if (stored->value != i) { parents[i] = *stored; continue; }
          use = consumer;
        }
      }
      const auto& occurrence=graph.uses[use->value];
      if(const auto* phi=std::get_if<ValueId>(&occurrence.owner)) parents[i]=*phi;
      else {
        const auto owner=std::get<OpId>(occurrence.owner);
        if(const auto property=MemberProperty(graph,plan,owner);property && BeforeLogicalFusion(graph,plan,property->value).kind==EvaluationKind::kRoot && BeforeLogicalFusion(graph,plan,property->value).temporary==TemporaryReason::kCrossRegionValue) roots[i]=JointReferenceOwner{owner};
        const auto placement=BeforeLogicalFusion(graph,plan,owner.value);
        if(graph.ops[owner.value].result && (placement.kind==EvaluationKind::kInline || placement.kind==EvaluationKind::kPhiInput || Kept(placement) || Saved(placement)))
          parents[i]=graph.ops[owner.value].result;
        // A field's exact stored operand can reach a native object through
        // nested allocations. Its private interval still proves every field.
        else if (const auto base = LiteralBase(graph, plan, owner, literal_kinds); base) {
          const bool computed = IsComputedDataDefinition(graph.ops[owner.value].operation);
          if (occurrence.role == OperandRole::kStoredValue || (computed && occurrence.role == OperandRole::kKey)) {
            parents[i] = *base;
            const auto allocation = std::get<OpResult>(graph.values[base->value].origin).op;
            if (literal_kinds[allocation.value] != JointLiteralKind::kOrdinary || computed)
              roots[i] = JointLiteralOwner{allocation};
          }
        }
        // A tested value belongs to the selection its branch decides
        // (`!(a || b)?.c`, `(a || b)?.c ? x : y`); resolved below.
        else if(std::holds_alternative<ValueBranch>(graph.ops[owner.value].operation)) {
          if(deciders.empty())budget.Array(deciders,graph.values.size());
          deciders[i]=owner;
        }
      }
    }
    if (!deciders.empty()) {
      RequireTree(control, TreeStructureError::kOwnership);
      // Use the verified continuation to propose ancestry before either arm
      // has an expression. Requiring completed arm ownership here would
      // prevent an earlier selection from joining an otherwise valid route.
      auto shared_joins = IndexSharedDecisionJoins(*control, budget);
      std::vector<std::optional<ValueId>> phis;
      std::vector<std::uint8_t> multiple;
      budget.Array(phis, graph.blocks.size());
      budget.Array(multiple, graph.blocks.size());
      for (std::uint32_t i = 0; i < graph.values.size(); ++i) {
        budget.Step();
        const auto& value = graph.values[i];
        const auto* phi = std::get_if<PhiDefinition>(&value.origin);
        if (!phi || value.life != ValueLife::kLive) continue;
        if (phis[phi->block.value]) multiple[phi->block.value] = 1;
        else phis[phi->block.value] = ValueId{i};
      }
      bool indexed_regions = false, indexed_enclosing_joins = false;
      for (std::size_t i = 0; i < deciders.size(); ++i) {
        budget.Step();
        if (!deciders[i] || parents[i]) continue;
        auto join = SelectionDecisionJoin(graph, *control, *deciders[i], shared_joins);
        if (!join && !indexed_regions && !discovered.empty()) {
          // A nested condition can reconverge at an enclosing phi without
          // a local `next` in the control tree. Recover that exit from the
          // existing candidate regions; the full interval must still seal it.
          if (shared_joins.empty()) budget.Array(shared_joins, control->nodes.size());
          for (const auto& region : discovered) {
            budget.Step();
            const auto owner = control->edges[graph.blocks[region.header.value].first_edge.value].owner;
            if (!shared_joins[owner.value]) shared_joins[owner.value] = region.join;
          }
          indexed_regions = true;
          join = SelectionDecisionJoin(graph, *control, *deciders[i], shared_joins);
        }
        if (!join && !indexed_enclosing_joins) {
          if (shared_joins.empty()) budget.Array(shared_joins, control->nodes.size());
          IndexEnclosingJoins(*control, shared_joins, budget);
          indexed_enclosing_joins = true;
          join = SelectionDecisionJoin(graph, *control, *deciders[i], shared_joins);
        }
        if (join && !multiple[join->value]) parents[i] = phis[join->value];
      }
    }
    // Compress the value-use forest, including phi keep edges. A completed
    // Reference owns its inputs even if its result feeds a later call.
    // Other nested inputs inherit the outer owner. A cyclic suffix has no
    // enclosing owner, but it cannot invalidate a Reference reached earlier.
    {
      ReferenceCompletionOrder completion(graph, plan, budget);
      for (std::size_t i = 0; i < parents.size(); ++i) {
        budget.Step();
        if (visited[i] == Visit::kDone) continue;
        ValueId at{static_cast<std::uint32_t>(i)};
        std::size_t count = 0;
        while (visited[at.value] == Visit::kUnseen) {
          budget.Step(); visited[at.value] = Visit::kActive; path[count++] = at;
          if (!parents[at.value]) break;
          at = *parents[at.value];
        }
        auto cycle_entry = parents[at.value] && visited[at.value] == Visit::kActive
            ? std::optional{at} : std::nullopt;
        auto root = cycle_entry ? std::nullopt : roots[at.value];
        while (count) {
          budget.Step(); const auto id = path[--count];
          const auto seed = roots[id.value];
          if (!cycle_entry && seed) {
            const auto* call = std::get_if<JointReferenceOwner>(&*seed);
            const auto* enclosing = root ? std::get_if<JointReferenceOwner>(&*root) : nullptr;
            if (!root || (call && enclosing && call->call != enclosing->call &&
                completion.BeforeReference(call->call, enclosing->call))) root = seed;
          }
          roots[id.value] = root; visited[id.value] = Visit::kDone;
          if (cycle_entry == id) cycle_entry.reset();
        }
      }
    }
    budget.Release(budget.ActiveBytes() - retained);
  }
  std::vector<std::optional<std::size_t>> indices;
  budget.Array(indices, graph.values.size());
  std::size_t capacity = 0;
  for (std::size_t i = 0; i < uses.size(); ++i) {
    budget.Step();
    if (observed(i) && (published ? listed(i) : roots[i].has_value())) indices[i] = capacity++;
  }
  if (!capacity) return {};
  std::vector<JointSelectionUse> result;
  budget.Admit(capacity,sizeof(JointSelectionUse));result.reserve(capacity);
  budget.Admit(result.capacity()-capacity,sizeof(JointSelectionUse));
  for(std::size_t i=0;i<uses.size();++i) {
    budget.Step();
    if (!indices[i]) continue;
    const auto& set = uses[i];
    // In replay, interval verification reconstructs the published owner.
    const auto owner = published ? Owner{JointLocalOwner{}} : *roots[i];
    if (eager_save(set)) {
      indices[i].reset();
      result.push_back({ValueId{static_cast<std::uint32_t>(i)}, *set.save, owner, {}, true});
      continue;
    }
    result.push_back({ValueId{static_cast<std::uint32_t>(i)}, (set.keep ? *set.keep : *set.base), owner, {}, !set.keep});
    auto& predicates=result.back().predicates;budget.Admit(set.predicates,sizeof(UseId));predicates.reserve(set.predicates);
    budget.Admit(predicates.capacity()-set.predicates,sizeof(UseId));
  }
  for(std::size_t i=0;i<graph.uses.size();++i) {
    budget.Step();const auto& use=graph.uses[i];if(use.life!=ValueLife::kLive || assignment_result(i))continue;
    const auto input=ResolveEvaluationOperand(plan,use.operand);const auto* value=std::get_if<ValueId>(&input);
    if(value && indices[value->value] && PredicateInput(graph,plan,use))result[*indices[value->value]].predicates.push_back(UseId{static_cast<std::uint32_t>(i)});
  }
  // Guarded values save at the first test; a member Reference saves at its base.
  for(auto& proof:result) if(proof.snapshot && !proof.predicates.empty()) proof.keep=proof.predicates.front();
  return result;
}
std::vector<JointSelectionUse> FindJointSelectionUses(const ValueProgram& graph,
    const EvaluationPlan& plan, const ControlPlan& control, TreeCheckBudget& budget,
    std::span<const SelectionRegion> discovered) {
  const auto before = budget.ActiveBytes();
  auto result = DeriveJointSelectionUses(graph, plan, &control, budget, {}, discovered);
  auto retained = result.capacity() * sizeof(JointSelectionUse);
  for (const auto& proposal : result) {
    budget.Step();
    retained += proposal.predicates.capacity() * sizeof(UseId);
  }
  budget.Release(budget.ActiveBytes() - before - retained);
  return result;
}
void VerifyJointSelectionUses(const analysis::ValueProgram& graph,const EvaluationPlan& plan,
    std::span<const JointSelectionUse> proofs,TreeCheckBudget& budget) {
  RequireTree(plan.logical_values.size() == graph.values.size(), TreeStructureError::kOwnership);
  std::size_t required = 0;
  for (const auto& placement : plan.operations) {
    budget.Step();
    if (placement.logical_observations == LogicalObservations::kJoint) ++required;
  }
  RequireTree(required == proofs.size(), TreeStructureError::kOwnership);
  if (!required) return;
  std::optional<ValueId> previous;
  for (const auto& proof : proofs) {
    budget.Step();
    RequireTree(proof.value.value < plan.logical_values.size() &&
        (!previous || *previous < proof.value), TreeStructureError::kOwnership);
    const auto branch = plan.logical_values[proof.value.value];
    RequireTree(branch && branch->value < plan.operations.size() &&
        plan.operations[branch->value].logical_observations == LogicalObservations::kJoint, TreeStructureError::kOwnership);
    previous = proof.value;
  }
  const auto before = budget.ActiveBytes();
  {
    const auto fresh = DeriveJointSelectionUses(graph, plan, nullptr, budget, proofs);
    RequireTree(fresh.size() == proofs.size(), TreeStructureError::kOwnership);
    for (std::size_t i = 0; i < proofs.size(); ++i) {
      const auto& proof = proofs[i];
      const auto& observed = fresh[i];
      budget.Step(1 + proof.predicates.size());
      RequireTree(observed.value == proof.value && observed.keep == proof.keep &&
          observed.predicates == proof.predicates && observed.snapshot == proof.snapshot, TreeStructureError::kOwnership);
    }
  }
  budget.Release(budget.ActiveBytes() - before);
}
}
