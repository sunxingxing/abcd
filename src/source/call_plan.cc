// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../analysis/value_operation.h"
#include "call_plan.h"
#include "assignment_values.h"
#include "../analysis/value_edits.h"
#include "../analysis/value_phi.h"
#include "../analysis/value_phi_equations.h"
#include "evaluation_liveness.h"
#include "literal_field_forest.h"
#include "checked_read_event.h"
#include "effect_order.h"
#include "function_object.h"
#include "phase_evaluation.h"
#include "logical_evaluation.h"

#include <new>
#include <algorithm>
#include <stdexcept>
#include <type_traits>

namespace abcd::source {
bool HasUndefinedApplyReceiver(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, const analysis::ValueOp& op) {
  using namespace analysis;
  if (op.use_count < 2 || graph.uses.size() <= std::size_t{op.first_use.value} + 1) return false;
  const auto receiver = ResolveEvaluationOperand(plan, graph.uses[op.first_use.value + 1].operand);
  const auto undefined = [](const ValueOperand& operand) {
    const auto* constant = std::get_if<SpecialValue>(&operand);
    return constant && *constant == SpecialValue::kUndefined;
  };
  const auto* id = std::get_if<ValueId>(&receiver);
  if (!id) return undefined(receiver);
  if (const auto repeated = RepeatedEvaluationOperand(graph, plan, receiver))
    return undefined(*repeated);
  if (!HasRetainedEvaluationValue(graph, plan, *id)) return false;
  // A retained binding is evaluated by its own owner. Only the inert read
  // disappears from the call. Inline producers need an explicit elision proof.
  const auto* producer = std::get_if<OpResult>(&graph.values[id->value].origin);
  if (!producer || producer->op.value >= graph.ops.size() ||
      graph.ops[producer->op.value].result != *id) return false;
  const auto constant = ImmediateCopyOperand(graph, producer->op);
  return constant && undefined(*constant);
}

namespace {
// Private reads form a Reference with the same single evaluated receiver
// as public property reads. Assignments and membership tests do not.
bool ReferenceRead(const analysis::ValueOperation& operation) {
  if (const auto* member = std::get_if<analysis::ValuePrivateField>(&operation))
    return member->action == analysis::PrivateFieldAction::kRead;
  return analysis::IsValueOperation<analysis::ValueNamedRead>(operation) ||
      analysis::IsValueOperation<analysis::ValuePropertyRead>(operation);
}
std::optional<analysis::OpId> FindMemberProperty(const analysis::ValueProgram& graph,
    const EvaluationPlan* plan, analysis::OpId call) {
  const auto& op = graph.ops[call.value];
  const auto* invoke = std::get_if<analysis::ValueInvoke>(&op.operation);
  if (op.life != analysis::ValueLife::kLive || !invoke ||
      invoke->receiver != analysis::InvokeReceiver::kExplicit || !op.use_count ||
      (plan && (plan->operations[call.value].kind == EvaluationKind::kMemberProjection ||
          (invoke->form == analysis::CallArgumentForm::kApplyArray && HasUndefinedApplyReceiver(graph, *plan, op)))))
    return {};
  if (!plan && op.first_use.value >= graph.uses.size()) return {};
  const auto& raw = graph.uses[op.first_use.value].operand;
  const auto operand = plan ? ResolveEvaluationOperand(*plan, raw) : raw;
  const auto* value = std::get_if<analysis::ValueId>(&operand);
  if (!value || (!plan && value->value >= graph.values.size())) return {};
  const auto* result = std::get_if<analysis::OpResult>(&graph.values[value->value].origin);
  if (!result || (!plan && result->op.value >= graph.ops.size())) return {};
  const auto& property = graph.ops[result->op.value];
  if (property.life != analysis::ValueLife::kLive || !property.result ||
      (!plan && *property.result != *value) ||
      !ReferenceRead(property.operation)) return {};
  return result->op;
}
}  // namespace
std::optional<analysis::OpId> MemberProperty(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId call) {
  return FindMemberProperty(graph, &plan, call);
}
std::optional<analysis::OpId> MemberProperty(const analysis::ValueProgram& graph,
    analysis::OpId call) {
  return FindMemberProperty(graph, nullptr, call);
}
bool MemberReferenceInline(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    analysis::OpId call, analysis::OpId property) {
  const auto& placement = plan.operations[property.value];
  return (placement.kind == EvaluationKind::kInline ||
      (placement.kind == EvaluationKind::kNestedLiteral && plan.operations[call.value].kind == EvaluationKind::kNestedLiteral)) &&
      placement.consumer == graph.ops[call.value].first_use;
}
bool PhasedMemberReferencePlaced(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    analysis::OpId call, analysis::OpId property) {
  return MemberReferenceInline(graph, plan, call, property) ||
      (plan.operations[property.value].kind == EvaluationKind::kPredicateSnapshot &&
       PhasedGuardedCallee(graph, plan, property, call));
}
namespace {
using namespace analysis;
using Error = CallPlanError;
void Require(bool condition, Error error) { if (!condition) throw error; }
void CheckEvaluation(const ValueProgram& graph, const EvaluationPlan& evaluation, EvaluationFlow flow, const ForOfEvaluationInput* iteration) {
  const auto checked = flow == EvaluationFlow::kNormal ? VerifyEvaluationPlan(graph, evaluation)
      : VerifyPhasedEvaluationPlan(graph, evaluation, iteration);
  if (const auto* work = std::get_if<std::uint64_t>(&checked)) { return; }
  const auto error = std::get<EvaluationFailure>(checked);
  if (error == EvaluationError::kResourceLimit) throw Error::kResourceLimit;
  if (error == EvaluationError::kWorkLimit) throw Error::kWorkLimit;
  throw Error::kEvaluation;
}
bool SameValue(const ValueOperand& left, const ValueOperand& right) {
  if (left.index() != right.index()) return false;
  return std::visit([&](const auto& value) {
    using T = std::decay_t<decltype(value)>;
    const auto& other = std::get<T>(right);
    if constexpr (std::is_same_v<T, SpecialValue>) return value == other;
    else return value.value == other.value;
  }, left);
}
bool StableReceiver(const ValueProgram& graph, const EvaluationPlan& evaluation,
                    const ValueOperand& operand, UseId base) {
  const auto* id = std::get_if<ValueId>(&operand);
  if (!id) return true; // Primitive literal, with no property-key coercion here.
  if (HasRetainedEvaluationValue(graph, evaluation, *id)) return true;
  // Reads of a saved selection's copy after its first test read the save.
  if (SavedTransport(graph, evaluation, *id)) return true;
  // A for-in key read is the loop variable itself (bound per iteration).
  if (evaluation.for_in && id->value < evaluation.for_in->values.size() && evaluation.for_in->values[id->value] &&
      evaluation.for_in->values[id->value]->role == ForInRole::kNextResult) return true;
  // A proved assignment or update can supply this exact base occurrence.
  // The original SSA receiver still supplies its identity, not a second read.
  const auto producer = EvaluationProducer(graph, evaluation, base);
  if (!producer) return false;
  const auto& placement = evaluation.operations[producer->value];
  return (placement.kind == EvaluationKind::kInline || placement.kind == EvaluationKind::kNestedLiteral) && placement.consumer == base;
}
bool Property(const ValueOperation& operation) {
  return analysis::IsValueOperation<ValueNamedRead>(operation) || analysis::IsValueOperation<ValuePropertyRead>(operation);
}
enum class ReferenceCopyPlacement { kPrivate, kInline };
// Follow private copies through checked phi aliases. A native base must
// still read the current activation, so stop at any saved snapshot.
std::optional<ValueOperand> ReferenceInput(const ValueProgram& graph, const EvaluationPlan& evaluation,
    ValueOperand operand, ReferenceCopyPlacement placement) {
  while (const auto* id = std::get_if<ValueId>(&operand)) {
    const auto& value = graph.values[id->value];
    const auto* result = std::get_if<OpResult>(&value.origin);
    if (!result) break;
    if (placement == ReferenceCopyPlacement::kInline && evaluation.operations[result->op.value].kind != EvaluationKind::kInline) break;
    const auto& producer = graph.ops[result->op.value];
    if (producer.life != ValueLife::kLive || !analysis::IsValueOperation<ValueCopy>(producer.operation) ||
        producer.use_count != 1 || !CanErasePureOp(producer)) break;
    if (const auto immediate = ImmediateCopyOperand(graph, result->op)) return immediate;
    if (!value.first_use || graph.uses[value.first_use->value].next) break;
    operand = ResolveEvaluationOperand(evaluation, graph.uses[producer.first_use.value].operand);
  }
  return operand;
}
// Identify the value component of a Reference on each original incoming edge.
// This proof retains the two operands in the tree. Nullish syntax still has to
// prove its guard, discarded copies and evaluation order independently.
// Use the existing phi occurrence bundles. On an input follow only private
// copy chains, so shared tails cannot cause repeated walks through the graph.
struct JoinedReferenceInputs {
  bool scanned = false;
  std::optional<PhiEquationInputs> indexed;
  const PhiEquationInputs& Index(const ValueProgram& graph) {
    if (!indexed) {
      auto result = IndexPhiEquationInputs(graph);
      if (const auto* error = std::get_if<ValueSimplifyError>(&result)) {
        if (*error == ValueSimplifyError::kWorkLimit) throw Error::kWorkLimit;
        if (*error == ValueSimplifyError::kResourceLimit) throw Error::kResourceLimit;
        throw Error::kBinding;
      }
      indexed = std::get<PhiEquationInputs>(std::move(result));
    }
    return *indexed;
  }
};
std::optional<OpId> JoinedReferenceProperty(const ValueProgram& graph, const EvaluationPlan& evaluation,
    const ValueOp& call, JoinedReferenceInputs& inputs) {
  if (!evaluation.phis || call.use_count < 2) return {};
  const auto& phis = *evaluation.phis;
  const auto copy_input = [&](ValueOperand operand) {
    return ReferenceInput(graph, evaluation, ResolveEvaluationOperand(evaluation, operand), ReferenceCopyPlacement::kPrivate);
  };
  const auto call_phi = [&](UseId use) -> std::optional<ValueId> {
    const auto operand = copy_input(graph.uses[use.value].operand);
    const auto* id = operand ? std::get_if<ValueId>(&*operand) : nullptr;
    if (!id || !std::holds_alternative<PhiDefinition>(graph.values[id->value].origin)) return {};
    return *id;
  };
  const auto callee = call_phi(call.first_use);
  const auto receiver = call_phi(UseId{call.first_use.value + 1});
  if (!callee || !receiver || callee == receiver) return {};
  const auto join = std::get<PhiDefinition>(graph.values[callee->value].origin).block;
  if (!join.value || join != std::get<PhiDefinition>(graph.values[receiver->value].origin).block) return {};
  std::optional<OpId> property;
  bool absent = false;
  const auto pair = [&](EdgeId edge, const ValueOperand& function, const ValueOperand& base) {
    if (graph.edges[edge.value].kind == FlowEdgeKind::kException) return false;
    const auto function_input = copy_input(function);
    const auto receiver_input = copy_input(base);
    if (!function_input || !receiver_input) return false;
    if (SameValue(*function_input, SpecialValue::kUndefined)) {
      if (!SameValue(*receiver_input, SpecialValue::kUndefined)) return false;
      absent = true;
      return true;
    }
    const auto* id = std::get_if<ValueId>(&*function_input);
    const auto* result = id ? std::get_if<OpResult>(&graph.values[id->value].origin) : nullptr;
    if (!result || (property && *property != result->op)) return false;
    const auto& read = graph.ops[result->op.value];
    if (read.life != ValueLife::kLive || !Property(read.operation) || !read.use_count ||
        graph.uses[read.first_use.value].role != OperandRole::kBase) return false;
    const auto access_base = copy_input(graph.uses[read.first_use.value].operand);
    if (!access_base || !SameValue(*access_base, *receiver_input)) return false;
    property = result->op;
    return true;
  };
  // One queried join can reuse the edge-ordered bundles directly. Multiple
  // joins in one method need the existing phi-ordered use index to keep the
  // total bounded by original uses, without rebuilding predecessors.
  if (inputs.scanned || inputs.indexed) {
    const auto& index = inputs.Index(graph);
    const auto range = [&](ValueId id) {
      const auto& span = index.ranges[id.value];
      return std::span{index.inputs}.subspan(span.first, span.count);
    };
    const auto functions = range(*callee);
    const auto receivers = range(*receiver);
    if (functions.size() != receivers.size()) return {};
    for (std::size_t i = 0; i < functions.size(); ++i) {
      const auto& a = functions[i];
      const auto& b = receivers[i];
      if (!a.edge || a.edge != b.edge || !pair(*a.edge, graph.uses[a.use.value].operand,
            graph.uses[b.use.value].operand)) return {};
    }
    return absent ? property : std::nullopt;
  }
  inputs.scanned = true;
  for (const auto& bundle : phis.bundles) {
    const auto* edge = std::get_if<EdgeId>(&bundle.incoming);
    if (!edge || graph.edges[edge->value].target != join) continue;
    const ParallelCopy* function = nullptr;
    const ParallelCopy* base = nullptr;
    for (const auto& copy : std::span(phis.copies).subspan(bundle.first, bundle.count)) {
      if (copy.destination == callee) function = &copy;
      if (copy.destination == receiver) base = &copy;
    }
    if (!function || !base || !pair(*edge, function->source, base->source)) return {};
  }
  return absent ? property : std::nullopt;
}
// A failed native call can be one of several invocations of a single saved
// property result. Re-forming a member reference at each call would duplicate
// the getter. The verified alias table identifies the value across copies.
bool SharedCallee(const ValueProgram& graph, const EvaluationPlan& evaluation,
    OpId call, ValueId property) {
  const auto callee = ResolveEvaluationValue(evaluation, property);
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (i == call.value || op.life != ValueLife::kLive || !op.use_count ||
        !analysis::IsValueOperation<ValueInvoke>(op.operation)) continue;
    const auto placement = evaluation.operations[i].kind;
    if (placement == EvaluationKind::kMemberProjection || placement == EvaluationKind::kForOfEvent) continue;
    const auto operand = ResolveEvaluationOperand(evaluation, graph.uses[op.first_use.value].operand);
    if (const auto* other = std::get_if<ValueId>(&operand); other && *other == callee) return true;
  }
  return false;
}
// `o.m?.(...)`: the member read is a predicate snapshot; besides the call's
// callee, every live observation is a pure null/undefined comparison.
bool GuardedSnapshot(const ValueProgram& graph, const EvaluationPlan& evaluation, OpId call, OpId property) {
  const auto& read = graph.ops[property.value];
  if (evaluation.operations[property.value].kind != EvaluationKind::kPredicateSnapshot || !read.result) return false;
  if (evaluation.flow == EvaluationFlow::kPhased) return PhasedGuardedCallee(graph, evaluation, property, call);
  std::size_t callees = 0;
  for (auto at = graph.values[read.result->value].first_use; at; at = graph.uses[at->value].next) {
    const auto& use = graph.uses[at->value];
    if (use.life != ValueLife::kLive) continue;
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (!owner) return false;
    if (*owner == call && *at == graph.ops[call.value].first_use) { ++callees; continue; }
    const auto kind = evaluation.operations[owner->value].kind;
    if (kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure) return false;
    const auto& test = graph.ops[owner->value];
    const auto* binary = std::get_if<ValueBinary>(&test.operation);
    if (!binary || test.use_count != 2 || (binary->op != BinaryOperator::kStrictEqual && binary->op != BinaryOperator::kStrictNotEqual &&
        binary->op != BinaryOperator::kEqual && binary->op != BinaryOperator::kNotEqual)) return false;
    const auto other = test.first_use.value + (at->value == test.first_use.value ? 1 : 0);
    const auto constant = ResolveEvaluationOperand(evaluation, graph.uses[other].operand);
    const auto* special = std::get_if<SpecialValue>(&constant);
    if (!special || (*special != SpecialValue::kNull && *special != SpecialValue::kUndefined)) return false;
  }
  return callees == 1;
}
// Walk new joins through the original edge equations, never through a guessed arm.
// Already available values end this walk, including earlier loop phis.
bool IndependentCallInputs(const ValueProgram& graph, const EvaluationPlan& plan,
                           const DominatorTree& dominators, const ValueOp& lookup,
                           const ValueOp& invoke, JoinedReferenceInputs& joined,
                           std::vector<bool>& visited) {
  std::vector<ValueId> inputs;
  const auto add = [&](UseId use) {
    const auto input = ResolveEvaluationOperand(plan, graph.uses[use.value].operand);
    const auto* value = std::get_if<ValueId>(&input);
    if (!value || visited[value->value]) return;
    visited[value->value] = true;
    inputs.push_back(*value);
  };
  const auto enqueue = [&](const ValueOp& op) {
    for (std::uint32_t i = 0; i < op.use_count; ++i) add({op.first_use.value + i});
  };
  enqueue(invoke);
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    const auto id = inputs[i];
    if (ValueAvailableAt(graph, dominators, id, lookup.block, lookup.order)) continue;
    const auto* producer = std::get_if<OpResult>(&graph.values[id.value].origin);
    if (producer) {
      enqueue(graph.ops[producer->op.value]);
      continue;
    }
    // A fresh argument join belongs to the saved lookup only when every
    // incoming value was selected after that lookup on normal execution.
    const auto* phi = std::get_if<PhiDefinition>(&graph.values[id.value].origin);
    if (!phi || !lookup.result || !ValueAvailableAt(graph, dominators, *lookup.result, phi->block, 0)) return false;
    const auto& index = joined.Index(graph);
    const auto range = index.ranges[id.value];
    if (!range.count) return false;
    for (const auto& input : std::span{index.inputs}.subspan(range.first, range.count)) {
      if (!input.edge) return false;
      const auto& edge = graph.edges[input.edge->value];
      if (edge.kind == FlowEdgeKind::kException ||
          ValueAvailableAt(graph, dominators, id, edge.source, graph.blocks[edge.source.value].op_count)) return false;
      add(input.use);
    }
  }
  return true;
}

// The native proof failed. A saved property and receiver may span a
// discarded observation that cannot simply move ahead of the lookup.
// This witness requests independent explicit-operand planning only. It
// never authorizes reordering, suppressing a throw or changing the receiver.
bool SavedAcrossEffect(const ValueProgram& graph, const EvaluationPlan& plan,
                       OpId property, OpId call, JoinedReferenceInputs& joined) {
  const auto& lookup = graph.ops[property.value];
  const auto& invoke = graph.ops[call.value];
  if (!lookup.result || !HasRetainedEvaluationValue(graph, plan, *lookup.result)) return false;
  const auto receiver = ResolveEvaluationOperand(plan, graph.uses[invoke.first_use.value + 1].operand);
  if (!SameValue(receiver, ResolveEvaluationOperand(plan, graph.uses[lookup.first_use.value].operand)) ||
      !StableReceiver(graph, plan, receiver, lookup.first_use)) return false;

  // VerifyCalls has already proved the private array's sole consumption.
  // A retained lookup precedes the inlined array construction, which can
  // run user code. Only request a retry, preserving both raw snapshots.
  if (std::get<ValueInvoke>(invoke.operation).form == CallArgumentForm::kApplyArray) return true;

  auto built = BuildEffectOrder(graph);
  if (const auto* error = std::get_if<ValueAvailabilityError>(&built)) {
    if (*error == ValueAvailabilityError::kResourceLimit) throw Error::kResourceLimit;
    if (*error == ValueAvailabilityError::kWorkLimit) throw Error::kWorkLimit;
    return false;
  }
  const auto& order = std::get<EffectOrder>(built);
  std::vector<bool> dependencies(graph.values.size());
  if (!IndependentCallInputs(graph, plan, order->Dominators(), lookup, invoke, joined, dependencies)) return false;

  // Follow original successful execution. Stop at a fresh lookup or the
  // consumer. Each block is visited at most once per observation state.
  struct Path { WorkBlockId block; bool observed; };
  std::vector<Path> pending;
  std::vector<bool> seen(graph.blocks.size()), observed(graph.blocks.size());
  const auto follow = [&](WorkBlockId id, bool effect) {
    const auto& block = graph.blocks[id.value];
    for (std::uint32_t i = 0; i < block.edge_count; ++i) {
      const auto& edge = graph.edges[block.first_edge.value + i];
      if (edge.kind == FlowEdgeKind::kException) continue;
      auto& visited = effect ? observed : seen;
      if (visited[edge.target.value]) continue;
      visited[edge.target.value] = true;
      pending.push_back({edge.target, effect});
    }
  };
  pending.push_back({lookup.block, false});
  for (std::size_t i = 0; i < pending.size(); ++i) {
    const auto [id, prior] = pending[i];
    const auto& block = graph.blocks[id.value];
    bool effect = prior;
    bool stopped = false;
    for (auto j = i ? block.first_op.value : property.value + 1;
         j < block.first_op.value + block.op_count; ++j) {
      if (j == property.value || j == call.value) {
        if (j == call.value && effect) return true;
        stopped = true;
        break;
      }
      const auto& op = graph.ops[j];
      if (!HasOrderedEffect(op)) continue;
      // A setter can replace the saved method or throw even when nested
      // in an earlier argument. Count the original event for retry only.
      // Its expression placement remains owned by the explicit plan.
      if (plan.operations[j].kind == EvaluationKind::kRoot || plan.operations[j].kind == EvaluationKind::kInline) {
        for (std::uint32_t u = 0; u < op.use_count; ++u)
          effect |= graph.uses[op.first_use.value + u].role == OperandRole::kStoredValue;
      }
      // An argument getter may replace the method even when every path
      // reaching the invocation passes through it. An independent effect
      // still needs a branch and an expression owner: a discarded predicate
      // can consume a getter without contributing to the argument value.
      // A retained standalone result alone supplies no such witness.
      effect |= op.result && dependencies[op.result->value];
      if (order.Before(graph, OpId{j}, invoke.block, invoke.order)) continue;
      effect |= plan.operations[j].consumer.has_value() ||
          NormalDiscardedExpression(op, plan.operations[j]) || DiscardedCheckedRead(plan, OpId{j});
    }
    if (!stopped) follow(id, effect);
  }
  return false;
}

[[noreturn]] void ReferenceFailure(const ValueProgram& graph, const EvaluationPlan& evaluation,
    OpId call, std::optional<OpId> property, CallReferenceError reason) {
  CallPlanFailure failure{reason == CallReferenceError::kReceiverIdentity ? Error::kReceiver : Error::kReference};
  failure.cause = reason;
  failure.reference = CallReferenceEvidence{reason, call, property, {}, {}, {}};
  if (property) {
    const auto& placement = evaluation.operations[property->value];
    failure.reference->placement = placement.kind;
    failure.reference->temporary = placement.temporary;
    failure.reference->consumer = placement.consumer;
  }
  const auto detail = std::lower_bound(evaluation.checked_failures.begin(), evaluation.checked_failures.end(), call,
      [](const GuardedCallFailure& value, OpId id) { return value.call < id; });
  if (detail != evaluation.checked_failures.end() && detail->call == call) failure.reference->checked = *detail;
  const auto route = std::ranges::lower_bound(evaluation.call_route_refusals, call, {}, &CallRouteNote::call);
  if (route != evaluation.call_route_refusals.end() && route->call == call) failure.reference->route = route->refusal;
  const auto origin = graph.ops[call.value].origin;
  if (origin.value < graph.origins.size()) {
    const auto& site = graph.origins[origin.value];
    failure.pc = site.original.value_or(site.pc); failure.working_pc = site.pc;
  }
  throw failure;
}
std::vector<std::size_t> ArrayUses(const ValueProgram& graph, const EvaluationPlan& evaluation) {
  bool needed = false;
  for (const auto& op : graph.ops) {
    needed |= op.life == ValueLife::kLive &&
        (analysis::IsValueOperation<ValueConstructApply>(op.operation) ||
         (analysis::IsValueOperation<ValueInvoke>(op.operation) && std::get<ValueInvoke>(op.operation).form == CallArgumentForm::kApplyArray));
  }
  if (!needed) return {};
  std::vector<std::size_t> counts(graph.values.size());
  for (const auto& use : graph.uses) {
    if (const auto* owner = std::get_if<OpId>(&use.owner)) {
      const auto kind = evaluation.operations[owner->value].kind;
      if (graph.ops[owner->value].life != ValueLife::kLive || kind == EvaluationKind::kAlias ||
          kind == EvaluationKind::kElidedPure) continue;
      // Fresh LiteralPlan checks these receiver occurrences as own definitions,
      // not observations. A stored self-reference is still counted separately.
      if (kind == EvaluationKind::kInitializer && use.role == OperandRole::kBase) continue;
      if (kind == EvaluationKind::kArrayCursor) continue;
      if (kind == EvaluationKind::kInitializer &&
          analysis::IsValueOperation<ValueArraySpread>(graph.ops[owner->value].operation) &&
          use.role == OperandRole::kDestination) continue;
    }
    const auto canonical = ResolveEvaluationOperand(evaluation, use.operand);
    if (const auto* value = std::get_if<ValueId>(&canonical)) ++counts[value->value];
  }
  return counts;
}
OpId ApplyArray(const ValueProgram& graph, const EvaluationPlan& evaluation, const ValueOp& call,
    std::span<const std::size_t> uses) {
  Require(call.use_count == 2, Error::kArrayArguments);
  const UseId use{call.first_use.value + 1};
  const auto input = ResolveEvaluationOperand(evaluation, graph.uses[use.value].operand);
  const auto* value = std::get_if<ValueId>(&input);
  Require(value && value->value < graph.values.size() && value->value < uses.size() &&
      uses[value->value] == 1, Error::kArrayArguments);
  const auto* result = std::get_if<OpResult>(&graph.values[value->value].origin);
  Require(result && result->op.value < graph.ops.size(), Error::kArrayArguments);
  const auto& allocation = graph.ops[result->op.value];
  const auto& placement = evaluation.operations[result->op.value];
  // Fresh evaluation verification proves the canonical sole consumer, complete
  // literal interval and catch order. No repeated use-chain scan per argument.
  Require(allocation.life == ValueLife::kLive &&
      analysis::IsValueOperation<ValueArrayAllocation>(allocation.operation) &&
      (((placement.kind == EvaluationKind::kInline || placement.kind == EvaluationKind::kNestedLiteral) &&
        placement.consumer == use) || (placement.kind == EvaluationKind::kRoot && placement.temporary)),
      Error::kArrayArguments);
  return result->op;
}
[[noreturn]] void SpreadFailure(const ValueProgram& graph, const ValueOp& op, CallSpreadError cause) {
  CallPlanFailure failure{Error::kArrayArguments}; failure.cause = cause;
  if (op.origin.value < graph.origins.size()) {
    const auto& site = graph.origins[op.origin.value];
    failure.pc = site.original.value_or(site.pc); failure.working_pc = site.pc;
  }
  throw failure;
}
std::optional<OpId> SpreadArray(const ValueProgram& graph, const EvaluationPlan& evaluation,
    const ValueOp& call, std::span<const std::size_t> uses) {
  const auto& invoke = std::get<ValueInvoke>(call.operation);
  if (invoke.form == CallArgumentForm::kRegisters) return {};
  if (CallSpread(evaluation.call_spread_contract) != CallSpreadSemantics::kPrivateArgumentsV1)
    SpreadFailure(graph, call, CallSpreadError::kPremise);
  if (invoke.receiver != InvokeReceiver::kExplicit || invoke.arguments != 1 || call.use_count != 3)
    SpreadFailure(graph, call, CallSpreadError::kCorrespondence);
  const UseId use{call.first_use.value + 2};
  const auto operand = ResolveEvaluationOperand(evaluation, graph.uses[use.value].operand);
  const auto* value = std::get_if<ValueId>(&operand);
  if (!value || value->value >= graph.values.size() || value->value >= uses.size())
    SpreadFailure(graph, call, CallSpreadError::kConstruction);
  if (uses[value->value] != 1) SpreadFailure(graph, call, CallSpreadError::kEscape);
  const auto* result = std::get_if<OpResult>(&graph.values[value->value].origin);
  if (!result || result->op.value >= graph.ops.size() ||
      !analysis::IsValueOperation<ValueArrayAllocation>(graph.ops[result->op.value].operation))
    SpreadFailure(graph, call, CallSpreadError::kConstruction);
  const auto& placement = evaluation.operations[result->op.value];
  if ((placement.kind != EvaluationKind::kInline && placement.kind != EvaluationKind::kNestedLiteral) ||
      placement.consumer != use) SpreadFailure(graph, call, CallSpreadError::kOrder);
  // Fresh evaluation verification owns the original LiteralPlan/array-step
  // census, cursor equations, RHS order and catch correspondence. No new
  // opcode/block admission or repeated per-argument scans here.
  return result->op;
}
ConstructCall ApplyConstructor(const ValueProgram& graph, const EvaluationPlan& evaluation,
    const ValueOp& call, OpId array, HostOperationSet host, FamilySourceDestination destination) {
  const auto input = ResolveEvaluationOperand(evaluation, graph.uses[call.first_use.value].operand);
  const auto* value = std::get_if<ValueId>(&input);
  const auto* result = value && value->value < graph.values.size() ?
      std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
  // Runtime NewObject dispatches Proxy::ConstructInternal before checking
  // IsConstructor. A proxy of an arrow can run a trap that native `new` skips.
  // A certified host primitive retains the original dispatch for any value.
  if (result && result->op.value < graph.ops.size() &&
      DirectFunctionObject(graph.ops[result->op.value].operation).has_value()) return {array, result->op};
  if (host.Contains(HostOperation::kConstructApply)) return {array, {}, ArrayArgumentForm::kHostConstructApply};
  if (CanRecompileArkConstructSpread(destination) && CanRecompileConstructSpread(evaluation, call, array))
    return {array, {}, ArrayArgumentForm::kArkConstructSpread};
  if (destination == FamilySourceDestination::kCommonJs && CommonJsConstructHosts(host) &&
      evaluation.call_spread_contract == SourceContract::kLanguageSourceV10 &&
      CanRecompileConstructSpread(evaluation, call, array))
    return {array, {}, ArrayArgumentForm::kCommonJsConstructSpread};
  CallPlanFailure failure{Error::kConstructorIdentity};
  if (call.origin.value < graph.origins.size()) {
    const auto& site = graph.origins[call.origin.value];
    failure.pc = site.original.value_or(site.pc);
    failure.working_pc = site.pc;
  }
  throw failure;
}
bool CanHost(const ValueProgram& graph, const EvaluationPlan& plan, OpId call,
             const ValueInvoke& invoke, HostOperationSet host) {
  if (!host.Contains(HostOperation::kCallReceiver) || invoke.receiver != InvokeReceiver::kExplicit) return false;
  // SpreadArray validates the private argument carrier before either
  // construction or verification of this explicit receiver binding.
  if (UsesExplicitReceiver(plan, call)) return true;
  const auto& op = graph.ops[call.value];
  // A native plan may have consumed the receiver as the property base.
  // Reusing a live snapshot is safe. Replaying an inline producer would
  // duplicate its evaluation, even if it has the same SSA identity.
  if (op.use_count < 2 || std::size_t{op.first_use.value} + 1 >= graph.uses.size()) return false;
  const auto receiver = ResolveEvaluationOperand(plan, graph.uses[op.first_use.value + 1].operand);
  const auto* id = std::get_if<ValueId>(&receiver);
  return !id || HasRetainedEvaluationValue(graph, plan, *id);
}
void CheckExplicitReceiverOperands(const ValueProgram& graph, const ValueOp& op, const ValueInvoke& invoke) {
  constexpr std::uint32_t kPrefix = 2;  // Callee followed by the explicit receiver.
  Require(op.use_count >= kPrefix && op.use_count - kPrefix == invoke.arguments &&
      graph.uses[op.first_use.value].role == OperandRole::kCallee &&
      graph.uses[op.first_use.value + 1].role == OperandRole::kReceiver, Error::kBinding);
  for (std::uint32_t i = kPrefix; i < op.use_count; ++i) {
    Require(graph.uses[op.first_use.value + i].role == OperandRole::kArgument, Error::kBinding);
  }
}
std::variant<std::uint64_t, CallPlanFailure> VerifyCalls(const ValueProgram& graph,
    const EvaluationPlan& evaluation, const CallPlan& plan, EvaluationFlow flow,
    const ForOfEvaluationInput* iteration, HostOperationSet host, FamilySourceDestination destination,
    std::span<CallBinding> alternatives = {});
std::variant<CallPlan, CallPlanFailure> BuildCalls(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, EvaluationFlow flow,
    const ForOfEvaluationInput* iteration, HostOperationSet host, FamilySourceDestination destination) {
  try {
    CheckEvaluation(graph, evaluation, flow, iteration);
    CallPlan plan{graph.revision, graph.cfg_revision, {}};
    plan.operations.resize(graph.ops.size());
    const auto array_uses = ArrayUses(graph, evaluation);
    JoinedReferenceInputs joined_inputs;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      if (op.life != ValueLife::kLive || evaluation.operations[i].kind == EvaluationKind::kMemberProjection || evaluation.operations[i].kind == EvaluationKind::kForOfEvent) continue;
      if (analysis::IsValueOperation<ValueConstruct>(op.operation)) {
        plan.operations[i] = ConstructCall{};
        continue;
      }
      if (analysis::IsValueOperation<ValueConstructApply>(op.operation)) {
        const auto array = ApplyArray(graph, evaluation, op, array_uses);
        plan.operations[i] = ApplyConstructor(graph, evaluation, op, array, host, destination);
        continue;
      }
      const auto* invoke = std::get_if<ValueInvoke>(&op.operation);
      if (!invoke) continue;
      const auto spread = SpreadArray(graph, evaluation, op, array_uses);
      if (!NeedsMemberReference(graph, evaluation, OpId{static_cast<std::uint32_t>(i)})) {
        plan.operations[i] = ValueCall{EvalMode::kIndirect, spread};
        continue;
      }
      const auto& callee = graph.uses[op.first_use.value];
      const auto resolved = ResolveEvaluationOperand(evaluation, callee.operand);
      const auto* value = std::get_if<ValueId>(&resolved);
      const auto* result = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
      const OpId call{static_cast<std::uint32_t>(i)};
      if (CanHost(graph, evaluation, call, *invoke, host) &&
          (!result || !ReferenceRead(graph.ops[result->op.value].operation))) {
        plan.operations[i] = HostedReceiverCall{};
        continue;
      }
      Require(value != nullptr, Error::kCallee);
      if (!result || !ReferenceRead(graph.ops[result->op.value].operation)) {
        const auto joined = JoinedReferenceProperty(graph, evaluation, op, joined_inputs);
        if (joined && invoke->form == CallArgumentForm::kRegisters) {
          plan.operations[i] = JoinedReceiverCall{*joined};
          continue;
        }
        ReferenceFailure(graph, evaluation, {static_cast<std::uint32_t>(i)}, joined,
            joined ? CallReferenceError::kJoinedReference : CallReferenceError::kNotPropertyResult);
      }
      const UseId receiver{op.first_use.value + 1};
      plan.operations[i] = MemberCall{result->op, receiver, spread,
          !MemberReferenceInline(graph, evaluation, call, result->op) && GuardedSnapshot(graph, evaluation, call, result->op)};
    }
    // Independent checking below validates the proposed property/receiver
    // association, including the suppressed raw receiver occurrence.
    const auto verified = VerifyCalls(graph, evaluation, plan, flow, iteration, host, destination, plan.operations);
    if (const auto* error = std::get_if<CallPlanFailure>(&verified)) return *error;
    return plan;
  } catch (const CallPlanFailure& failure) { return failure;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<std::uint64_t, CallPlanFailure> VerifyCalls(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, const CallPlan& plan, EvaluationFlow flow,
    const ForOfEvaluationInput* iteration, HostOperationSet host, FamilySourceDestination destination, std::span<CallBinding> alternatives) {
  try {
    Require(plan.revision == graph.revision && plan.cfg_revision == graph.cfg_revision, Error::kRevision);
    Require(plan.operations.size() == graph.ops.size(), Error::kBinding);
    CheckEvaluation(graph, evaluation, flow, iteration);
    const auto array_uses = ArrayUses(graph, evaluation);
    JoinedReferenceInputs joined_inputs;
    std::optional<ValueIdentities> identities;
    const auto same_identity = [&](const ValueOperand& left, const ValueOperand& right) {
      if (SameValue(left, right)) return true;
      const auto* a = std::get_if<ValueId>(&left);
      const auto* b = std::get_if<ValueId>(&right);
      if (!a || !b) return false;
      if (!identities) {
        auto analyzed = AnalyzeValueIdentities(graph);
        if (const auto* error = std::get_if<ValueSimplifyError>(&analyzed)) {
          if (*error == ValueSimplifyError::kWorkLimit) throw Error::kWorkLimit;
          if (*error == ValueSimplifyError::kResourceLimit) throw Error::kResourceLimit;
          throw Error::kReceiver;
        }
        identities = std::get<ValueIdentities>(std::move(analyzed));
      }
      return identities->canonical[a->value] == identities->canonical[b->value];
    };
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      const auto& binding = plan.operations[i];
      const auto* invoke = std::get_if<ValueInvoke>(&op.operation);
      if (op.life != ValueLife::kLive || evaluation.operations[i].kind == EvaluationKind::kMemberProjection || evaluation.operations[i].kind == EvaluationKind::kForOfEvent ||
          (!invoke && !analysis::IsValueOperation<ValueConstruct>(op.operation) &&
           !analysis::IsValueOperation<ValueConstructApply>(op.operation))) {
        Require(std::holds_alternative<NoCall>(binding), Error::kBinding); continue;
      }
      if (!invoke) {
        const auto* construct = std::get_if<ConstructCall>(&binding);
        Require(construct, Error::kBinding);
        if (analysis::IsValueOperation<ValueConstructApply>(op.operation)) {
          const auto array = ApplyArray(graph, evaluation, op, array_uses);
          Require(construct->array == array, Error::kArrayArguments);
          Require(*construct == ApplyConstructor(graph, evaluation, op, array, host, destination), Error::kConstructorIdentity);
        } else Require(*construct == ConstructCall{}, Error::kBinding);
        continue;
      }
      const auto spread = SpreadArray(graph, evaluation, op, array_uses);
      if (!NeedsMemberReference(graph, evaluation, OpId{static_cast<std::uint32_t>(i)})) {
        const auto* value = std::get_if<ValueCall>(&binding);
        Require(value && value->eval == EvalMode::kIndirect && value->array == spread, Error::kBinding); continue;
      }
      const bool may_host = CanHost(graph, evaluation, OpId{static_cast<std::uint32_t>(i)}, *invoke, host);
      if (std::holds_alternative<HostedReceiverCall>(binding)) {
        Require(may_host, Error::kBinding);
        CheckExplicitReceiverOperands(graph, op, *invoke);
        continue;
      }
      if (const auto* joined = std::get_if<JoinedReceiverCall>(&binding)) {
        Require(!spread && invoke->form == CallArgumentForm::kRegisters, Error::kBinding);
        CheckExplicitReceiverOperands(graph, op, *invoke);
        if (alternatives.empty())
          Require(JoinedReferenceProperty(graph, evaluation, op, joined_inputs) == joined->property,
              Error::kBinding);
        continue;
      }
      const auto* member = std::get_if<MemberCall>(&binding);
      Require(member && member->array == spread && member->property.value < graph.ops.size() &&
          member->receiver.value == op.first_use.value + 1, Error::kBinding);
      const auto& property = graph.ops[member->property.value];
      // Fresh evaluation verification owns availability and total effect order,
      // including selected regions and phases. CFG block placement is not a
      // Reference semantic: retain the original property result/base instead.
      if (!(property.life == ValueLife::kLive && ReferenceRead(property.operation) && property.result))
        ReferenceFailure(graph, evaluation, {static_cast<std::uint32_t>(i)}, {},
            CallReferenceError::kNotPropertyResult);
      const bool inline_read = MemberReferenceInline(graph, evaluation, {static_cast<std::uint32_t>(i)}, member->property);
      Require(!member->guarded || (!inline_read &&
          GuardedSnapshot(graph, evaluation, {static_cast<std::uint32_t>(i)}, member->property)), Error::kBinding);
      // With an explicit receiver operation available, preserve the raw
      // snapshots when the optional call still depends on a later projection.
      const bool native_reference = inline_read || (member->guarded && (!may_host || alternatives.empty()));
      if (!native_reference) {
        if (!may_host || alternatives.empty()) {
          const OpId call{static_cast<std::uint32_t>(i)};
          ReferenceFailure(graph, evaluation, call, member->property,
              SharedCallee(graph, evaluation, call, *property.result) ?
                  CallReferenceError::kSharedCallee :
                  SavedAcrossEffect(graph, evaluation, member->property, call, joined_inputs) ?
                      CallReferenceError::kSavedAcrossEffect : CallReferenceError::kNotInline);
        }
      } else {
        Require(SameValue(ResolveEvaluationOperand(evaluation, graph.uses[op.first_use.value].operand),
            *property.result), Error::kCallee);
        const auto receiver = ResolveEvaluationOperand(evaluation, graph.uses[member->receiver.value].operand);
        const auto base = ResolveEvaluationOperand(evaluation, graph.uses[property.first_use.value].operand);
        // Native Reference identity may pass through retained or inline copies.
        // Actual source availability remains a final flow obligation.
        if (StableReceiver(graph, evaluation, receiver, property.first_use)) {
          if (InlineReceiverIdentity(graph, evaluation, base, receiver) || same_identity(base, receiver)) continue;
        }
        if (!may_host || alternatives.empty())
          ReferenceFailure(graph, evaluation, OpId{static_cast<std::uint32_t>(i)}, member->property,
                           CallReferenceError::kReceiverIdentity);
      }
      // Only plan construction may replace a failed native reference. Its
      // already-verified evaluation and the raw operand order remain the same.
      CheckExplicitReceiverOperands(graph, op, *invoke);
      alternatives[i] = HostedReceiverCall{};
    }
    return std::uint64_t{};
  } catch (const CallPlanFailure& failure) { return failure;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace
bool InlineReceiverIdentity(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    const analysis::ValueOperand& base, const analysis::ValueOperand& receiver) {
  if (SameValue(base, receiver)) return true;
  if (!std::holds_alternative<analysis::ValueId>(receiver)) return false;
  const auto input = ReferenceInput(graph, evaluation, base, ReferenceCopyPlacement::kInline);
  return input && SameValue(*input, receiver);
}
bool CanRecompileConstructSpread(const EvaluationPlan& evaluation, const analysis::ValueOp& call, analysis::OpId array) {
  const auto& placement = evaluation.operations[array.value];
  if ((placement.kind != EvaluationKind::kInline && placement.kind != EvaluationKind::kNestedLiteral) ||
      placement.consumer != analysis::UseId{call.first_use.value + 1}) return false;
  const auto* literal = ArrayLiteralFor(evaluation, array);
  return literal && literal->has_spread;
}
bool NeedsMemberReference(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    analysis::OpId call) {
  const auto& op = graph.ops[call.value];
  const auto kind = plan.operations[call.value].kind;
  const auto* invoke = std::get_if<analysis::ValueInvoke>(&op.operation);
  return op.life == analysis::ValueLife::kLive && kind != EvaluationKind::kMemberProjection &&
      kind != EvaluationKind::kForOfEvent && invoke && invoke->receiver == analysis::InvokeReceiver::kExplicit &&
      !(invoke->form == analysis::CallArgumentForm::kApplyArray && HasUndefinedApplyReceiver(graph, plan, op));
}
std::variant<CallArgumentUses, CallPlanError> IndexCallArgumentUses(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation) {
  try {
    auto uses = ArrayUses(graph, evaluation);
    return CallArgumentUses{std::move(uses)};
  } catch (CallPlanError error) { return error;
  } catch (const std::bad_alloc&) { return CallPlanError::kResourceLimit;
  } catch (const std::length_error&) { return CallPlanError::kResourceLimit; }
}
std::variant<CallPlan, CallPlanFailure> BuildCallPlan(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, const ForOfEvaluationInput* iteration, HostOperationSet host, FamilySourceDestination destination) {
  return BuildCalls(graph, evaluation, EvaluationFlow::kNormal, iteration, host, destination);
}
std::variant<std::uint64_t, CallPlanFailure> VerifyCallPlan(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, const CallPlan& plan, const ForOfEvaluationInput* iteration, HostOperationSet host, FamilySourceDestination destination) {
  return VerifyCalls(graph, evaluation, plan, EvaluationFlow::kNormal, iteration, host, destination);
}
std::variant<CallPlan, CallPlanFailure> BuildPhasedCallPlan(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, const ForOfEvaluationInput* iteration, HostOperationSet host, FamilySourceDestination destination) {
  return BuildCalls(graph, evaluation, EvaluationFlow::kPhased, iteration, host, destination);
}
std::variant<std::uint64_t, CallPlanFailure> VerifyPhasedCallPlan(const analysis::ValueProgram& graph,
    const EvaluationPlan& evaluation, const CallPlan& plan, const ForOfEvaluationInput* iteration, HostOperationSet host, FamilySourceDestination destination) {
  return VerifyCalls(graph, evaluation, plan, EvaluationFlow::kPhased, iteration, host, destination);
}
}  // namespace abcd::source
