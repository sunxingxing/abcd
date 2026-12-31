// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/call_plan.h"
#include "../../../src/source/record_host.h"
#include "../../../src/source/record_tree.h"
#include "../../../src/source/function_tree.h"
#include "analysis/guarded_fixture.h"

#include <cstdlib>
#include <cstdio>
#include <source_location>

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
void Check(bool value, std::source_location where = std::source_location::current()) { if (!value) { std::fprintf(stderr, "call_plan_test:%u\n", where.line()); std::abort(); } }

class Fixture {
 public:
  Fixture() {
    for (std::uint32_t ordinal = 0; ordinal < 2; ++ordinal)
      graph.values.push_back({EntryDefinition{ParameterEntry{ordinal}}, ValueKinds::Language(), {}});
  }
  OpId Add(ValueOperation operation, bool result,
      std::initializer_list<std::pair<OperandRole, ValueOperand>> inputs) {
    const OpId id{static_cast<std::uint32_t>(graph.ops.size())};
    std::optional<ValueId> value;
    if (result) {
      value = ValueId{static_cast<std::uint32_t>(graph.values.size())};
      graph.values.push_back({OpResult{id}, ValueKinds::Language(), {}});
    }
    graph.origins.push_back({{id.value}, {10 + id.value}, abcd::abc::CodeOffset{100 + id.value}});
    graph.ops.push_back({operation, {0}, id.value,
        {static_cast<std::uint32_t>(graph.uses.size())}, static_cast<std::uint32_t>(inputs.size()),
        value, LanguageEffect::kUserCode, LanguageEffect::kUserCode,
        ExceptionalCompletion::kMayThrow, {id.value}});
    for (const auto& [role, operand] : inputs) {
      const UseId use{static_cast<std::uint32_t>(graph.uses.size())};
      OperandUse occurrence{id, role, ReadPurpose::kOperand, operand, {}, {}, {}, {}};
      if (const auto* input = std::get_if<ValueId>(&operand)) {
        auto& definition = graph.values[input->value];
        occurrence.next = definition.first_use;
        if (occurrence.next) graph.uses[occurrence.next->value].previous = use;
        definition.first_use = use;
      }
      graph.uses.push_back(occurrence);
    }
    return id;
  }
  EvaluationPlan Evaluation() {
    graph.blocks = {{{0}, static_cast<std::uint32_t>(graph.ops.size()), {0}, 0}};
    auto result = BuildEvaluationPlan(graph);
    Check(std::holds_alternative<EvaluationPlan>(result));
    return std::get<EvaluationPlan>(std::move(result));
  }
  ValueProgram graph;
};
void DeferredGuardRetry() {
  const abc::EntityOffset method{43};
  TreeLocation capture, owner;
  capture.method = owner.method = method;
  capture.operation = OpId{1};
  owner.operation = OpId{7};
  owner.pc = abc::CodeOffset{30};
  owner.working_pc = abc::CodeOffset{24};
  const TreeFailureEvidence evidence{TreeObligation::kDeferredDeclaration, capture, owner};
  Check(GuardedStoreRetry(method, evidence) == std::pair{43u, 24u});
  Check(!GuardedStoreRetry(abc::EntityOffset{77}, evidence));
  for (unsigned change : {0u, 1u, 2u, 3u, 4u, 5u}) {
    auto bad = evidence;
    if (change == 0) bad.expected_owner.reset();
    if (change == 1) bad.expected_owner->working_pc.reset();
    if (change == 2) bad.expected_owner->method = abc::EntityOffset{78};
    if (change == 3) bad.location.operation.reset();
    if (change == 4) bad.expected_owner->operation.reset();
    if (change == 5) bad.obligation = TreeObligation::kStructure;
    Check(!GuardedStoreRetry(method, bad));
  }
}

void IndependentReceiverReplay() {
  const abc::EntityOffset loop{7}, call{12};
  const std::uint32_t iterators[]{7};
  const std::uint32_t both[]{7, 12};
  const OmittedClassMember control{.constructor = {2}, .member = loop, .method = loop,
      .cause = CompletionError::kRetainedContinuation, .pc = abc::CodeOffset{11}};
  const auto native = [&] {
    PrintedSource source;
    source.incomplete = true;
    source.omitted_members.push_back(control);
    source.omitted_members.push_back({.constructor = {2}, .member = call, .method = call,
        .cause = CallReferenceError::kSavedAcrossEffect,
        .call_reference = CallReferenceEvidence{CallReferenceError::kSavedAcrossEffect, OpId{6}}});
    return source;
  };
  unsigned attempts = 0;
  const auto replay = [&](const auto& methods) {
    ++attempts;
    Check(methods.size() == 1 && methods.front() == call.value);
    PrintedSource output;
    output.incomplete = output.approximate = true;
    output.omitted_members.push_back(control);
    return output;
  };
  // A failed combined trial used to return both gaps without retrying.
  const auto recovered = RetryIndependentReceivers(native(), loop, iterators, replay);
  const auto& printed = std::get<PrintedSource>(recovered);
  Check(attempts == 1 && printed.incomplete && printed.approximate);
  Check(printed.omitted_members.size() == 1 && printed.omitted_members.front().method == loop);
  const auto unchanged = [](RecordSourceResult result) {
    const auto& source = std::get<PrintedSource>(result);
    Check(source.incomplete && !source.approximate && source.omitted_members.size() == 2);
  };
  unchanged(RetryIndependentReceivers(native(), call, iterators, replay));
  unchanged(RetryIndependentReceivers(native(), loop, both, replay));
  unchanged(RetryIndependentReceivers(native(), loop, {}, replay));
  auto older = native();
  older.contract = SourceContract::kLanguageSourceV9;
  unchanged(RetryIndependentReceivers(std::move(older), loop, iterators, replay));
  Check(attempts == 1);
  unchanged(RetryIndependentReceivers(native(), loop, iterators, [&](const auto& methods) {
    auto source = replay(methods);
    source.omitted_members.front().pc = abc::CodeOffset{13};
    return source;
  }));
  unchanged(RetryIndependentReceivers(native(), loop, iterators, [&](const auto&) { return native(); }));
  const auto changed = RetryIndependentReceivers(native(), loop, iterators, [](const auto&) {
    return RecordProgramFailure{RecordProgramError::kFileChanged};
  });
  Check(std::get<RecordProgramFailure>(changed).kind == RecordProgramError::kFileChanged);
}

void ArraySelectionRetry() {
  EvaluationEvidence evidence;
  evidence.obligation = EvaluationObligation::kLogicalInput;
  evidence.plan_cause = ArrayInitializationError::kOperand;
  evidence.use = evidence.expected_consumer = UseId{0};
  Check(!RetryArraySelection(evidence));
  evidence.value = ValueId{0};
  Check(RetryArraySelection(evidence));
  evidence.expected_consumer = UseId{1};
  Check(!RetryArraySelection(evidence));
  evidence.expected_consumer = evidence.use;
  evidence.obligation = EvaluationObligation::kPlan;
  Check(!RetryArraySelection(evidence));
  evidence.obligation = EvaluationObligation::kLogicalInput;
  evidence.plan_cause = ArrayInitializationError::kSharedOperand;
  Check(!RetryArraySelection(evidence));
}
void ReceiverFlow() {
  const std::uint32_t scheduled[]{2, 5};
  const auto path = [](TreeFlowError error, TreeObligation obligation) {
    FailureCauseChain causes;
    AppendFailureCause(causes, FunctionTreeError::kSemantics);
    AppendFailureCause(causes, error);
    AppendFailureCause(causes, obligation);
    return causes;
  };
  const auto flow = path(TreeFlowError::kStructure, TreeObligation::kFlow);
  const abc::EntityOffset method{5};
  Check(RetryReceiverFlow(flow, method, scheduled));
  Check(!RetryReceiverFlow(flow, abc::EntityOffset{3}, scheduled));
  Check(!RetryReceiverFlow(flow, {}, scheduled));
  Check(!RetryReceiverFlow(flow, method, {}));
  Check(!RetryReceiverFlow(path(TreeFlowError::kWorkLimit, TreeObligation::kFlow), method, scheduled));
  Check(!RetryReceiverFlow(path(TreeFlowError::kStructure, TreeObligation::kBindings), method, scheduled));
}


void Member(bool wrong_receiver, bool shared_callee) {
  Fixture fixture;
  fixture.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}});
  const auto call = fixture.Add(ValueInvoke{InvokeReceiver::kExplicit, 0}, true,
      {{OperandRole::kCallee, ValueId{2}},
       {OperandRole::kReceiver, ValueId{wrong_receiver ? 1U : 0U}}});
  if (shared_callee)
    fixture.Add(ValueInvoke{InvokeReceiver::kUndefined, 0}, true,
        {{OperandRole::kCallee, ValueId{2}}});
  const auto evaluation = fixture.Evaluation();
  auto result = BuildCallPlan(fixture.graph, evaluation);
  if (wrong_receiver || shared_callee) {
    const auto& failure = std::get<CallPlanFailure>(result);
    Check(failure == (shared_callee ? CallPlanError::kReference : CallPlanError::kReceiver));
    if (!shared_callee) {
      Check(failure.reference && failure.reference->kind == CallReferenceError::kReceiverIdentity &&
            failure.reference->call == call && failure.reference->property == OpId{0});
    }
    if (shared_callee) {
      Check(failure.pc == abcd::abc::CodeOffset{101} && failure.working_pc == abcd::abc::CodeOffset{11});
      Check(failure.reference && failure.reference->call == call && failure.reference->property == OpId{0});
      Check(failure.reference->kind == CallReferenceError::kSharedCallee &&
          failure.reference->placement == evaluation.operations[0].kind &&
          failure.reference->temporary == evaluation.operations[0].temporary &&
          failure.reference->consumer == evaluation.operations[0].consumer);
    }
    return;
  }
  auto plan = std::get<CallPlan>(std::move(result));
  Check(std::holds_alternative<MemberCall>(plan.operations[call.value]));
  Check(std::holds_alternative<std::uint64_t>(VerifyCallPlan(fixture.graph, evaluation, plan)));
  auto forged = plan;
  std::get<MemberCall>(forged.operations[call.value]).property = call;
  Check(std::get<CallPlanFailure>(VerifyCallPlan(fixture.graph, evaluation, forged)) == CallPlanError::kReference);
  forged = plan;
  ++std::get<MemberCall>(forged.operations[call.value]).receiver.value;
  Check(std::get<CallPlanFailure>(VerifyCallPlan(fixture.graph, evaluation, forged)) == CallPlanError::kBinding);
  forged = plan;
  ++forged.revision.value;
  Check(std::get<CallPlanFailure>(VerifyCallPlan(fixture.graph, evaluation, forged)) == CallPlanError::kRevision);
  Check(std::holds_alternative<CallPlan>(BuildCallPlan(fixture.graph, evaluation)));


}

void SavedReference(bool reuse) {
  Fixture fixture;
  fixture.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}});
  const auto alias = fixture.Add(ValueCopy{}, true, {{OperandRole::kInput, ValueId{2}}});
  auto& copy = fixture.graph.ops[alias.value];
  copy.normal = copy.before_throw = LanguageEffect::kNone;
  copy.exceptional = ExceptionalCompletion::kImpossible;
  const auto saved = *copy.result;
  // The intervening call is an independent effect. It only consumes the
  // original callee in the reuse variant, through the saved register copy.
  fixture.Add(ValueInvoke{InvokeReceiver::kUndefined, 0}, true,
      {{OperandRole::kCallee, reuse ? ValueOperand{saved} : ValueOperand{ValueId{1}}}});
  const auto call = fixture.Add(ValueInvoke{InvokeReceiver::kExplicit, 0}, true,
      {{OperandRole::kCallee, ValueId{2}}, {OperandRole::kReceiver, ValueId{0}}});
  const auto evaluation = fixture.Evaluation();
  const auto failure = std::get<CallPlanFailure>(BuildCallPlan(fixture.graph, evaluation));
  Check(failure.kind == CallPlanError::kReference && failure.reference && failure.reference->call == call);
  Check(failure.reference->kind == (reuse ? CallReferenceError::kSharedCallee : CallReferenceError::kNotInline));
  if (!reuse) {
    auto evidence = *failure.reference;
    evidence.placement = EvaluationKind::kRoot;
    evidence.temporary = TemporaryReason::kCrossRegionValue;
    Check(NeedsSavedReceiver(evidence));
    evidence.placement = EvaluationKind::kInline;
    Check(!NeedsSavedReceiver(evidence));
    evidence.placement = EvaluationKind::kRoot;
    evidence.property.reset();
    Check(!NeedsSavedReceiver(evidence));
  }
}

void NonProperty() {
  Fixture fixture;
  const auto call = fixture.Add(ValueInvoke{InvokeReceiver::kExplicit, 0}, true,
      {{OperandRole::kCallee, ValueId{0}}, {OperandRole::kReceiver, ValueId{1}}});
  const auto evaluation = fixture.Evaluation();
  const auto failure = std::get<CallPlanFailure>(BuildCallPlan(fixture.graph, evaluation));
  Check(failure.kind == CallPlanError::kReference && failure.reference &&
      failure.reference->kind == CallReferenceError::kNotPropertyResult &&
      failure.reference->call == call && !failure.reference->property && !failure.reference->placement);
  Check(NeedsSavedReceiver(*failure.reference));
  auto unrelated = *failure.reference;
  unrelated.kind = CallReferenceError::kJoinedReference;
  Check(!NeedsSavedReceiver(unrelated));
}
void ScopedReceiverReplay() {
  Fixture fixture;
  fixture.Add(ValueInvoke{InvokeReceiver::kExplicit, 0}, true,
      {{OperandRole::kCallee, ValueId{0}}, {OperandRole::kReceiver, ValueId{1}}});
  const auto evaluation = fixture.Evaluation();
  GlobalScope scope{};
  scope.receiver_call_binding = &kProjectedReceiver;
  scope.iterator_bindings = &kProjectedIterator;
  const std::uint32_t selected[] = {11, 19};
  scope.saved_receiver_methods = selected;
  const auto entry = MethodHostOperations(&scope, {13});
  const auto member = MethodHostOperations(&scope, {19});
  Check(entry.Contains(HostOperation::kAcquireIterator) && !entry.Contains(HostOperation::kCallReceiver));
  Check(std::holds_alternative<CallPlanFailure>(BuildCallPlan(fixture.graph, evaluation, nullptr, entry)));
  const auto plan = std::get<CallPlan>(BuildCallPlan(fixture.graph, evaluation, nullptr, member));
  Check(std::holds_alternative<HostedReceiverCall>(plan.operations.front()));
  Check(std::holds_alternative<std::uint64_t>(VerifyCallPlan(fixture.graph, evaluation, plan, nullptr, member)));
  scope.saved_receiver_methods = {};
  Check(MethodHostOperations(&scope, {13}).Contains(HostOperation::kCallReceiver));
  Check(MethodHostOperations(nullptr, {19}).Empty());
}

void RejectReplayedReceiver() {
  Fixture fixture;
  const auto factory = fixture.Add(ValueInvoke{InvokeReceiver::kUndefined, 0}, true,
      {{OperandRole::kCallee, ValueId{0}}});
  const auto receiver = *fixture.graph.ops[factory.value].result;
  const auto lookup = fixture.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, receiver}});
  const auto call = fixture.Add(ValueInvoke{InvokeReceiver::kExplicit, 0}, true,
      {{OperandRole::kCallee, *fixture.graph.ops[lookup.value].result}, {OperandRole::kReceiver, receiver}});
  const auto evaluation = fixture.Evaluation();
  Check(evaluation.operations[factory.value].kind == EvaluationKind::kInline);
  HostOperationSet host;
  host.Add(HostOperation::kCallReceiver);
  auto plan = std::get<CallPlan>(BuildCallPlan(fixture.graph, evaluation, nullptr, host));
  Check(std::holds_alternative<MemberCall>(plan.operations[call.value]));
  plan.operations[call.value] = HostedReceiverCall{};
  Check(std::get<CallPlanFailure>(VerifyCallPlan(fixture.graph, evaluation, plan, nullptr, host)) ==
      CallPlanError::kBinding);
}
void HostedReceiver(bool read_property, bool matching_receiver, bool reuse_callee) {
  Fixture fixture;
  ValueId callee{0};
  if (read_property) {
    fixture.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}});
    callee = ValueId{2};
  }
  const auto call = fixture.Add(ValueInvoke{InvokeReceiver::kExplicit, 2}, true,
      {{OperandRole::kCallee, callee},
       {OperandRole::kReceiver, ValueId{matching_receiver ? 0U : 1U}},
       {OperandRole::kArgument, ValueId{1}},
       {OperandRole::kArgument, ValueId{0}}});
  if (reuse_callee)
    fixture.Add(ValueInvoke{InvokeReceiver::kUndefined, 0}, true, {{OperandRole::kCallee, callee}});
  const auto evaluation = fixture.Evaluation();
  HostOperationSet hosted;
  hosted.Add(HostOperation::kCallReceiver);
  auto result = BuildCallPlan(fixture.graph, evaluation, nullptr, hosted);
  const auto& plan = std::get<CallPlan>(result);
  if (read_property && matching_receiver && !reuse_callee) {
    Check(std::holds_alternative<MemberCall>(plan.operations[call.value]));
    return;
  }
  Check(std::holds_alternative<HostedReceiverCall>(plan.operations[call.value]));
  Check(std::holds_alternative<std::uint64_t>(VerifyCallPlan(fixture.graph, evaluation, plan, nullptr, hosted)));
  Check(std::get<CallPlanFailure>(VerifyCallPlan(fixture.graph, evaluation, plan)) == CallPlanError::kBinding);
  auto forged = plan;
  forged.operations[call.value] = ValueCall{};
  Check(std::get<CallPlanFailure>(VerifyCallPlan(fixture.graph, evaluation, forged, nullptr, hosted)) ==
      CallPlanError::kBinding);
}
void ValueAndConstruction() {
  Fixture fixture;
  fixture.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}});
  const auto call = fixture.Add(ValueInvoke{InvokeReceiver::kUndefined, 0}, true,
      {{OperandRole::kCallee, ValueId{2}}});
  const auto construct = fixture.Add(ValueConstruct{0}, true,
      {{OperandRole::kConstructor, ValueId{1}}});
  const auto evaluation = fixture.Evaluation();
  auto result = BuildCallPlan(fixture.graph, evaluation);
  auto plan = std::get<CallPlan>(std::move(result));
  // A property-origin function value must not regain its property receiver.
  Check(std::get<ValueCall>(plan.operations[call.value]).eval == EvalMode::kIndirect);
  Check(std::holds_alternative<ConstructCall>(plan.operations[construct.value]));
  plan.operations[call.value] = ConstructCall{};
  Check(std::get<CallPlanFailure>(VerifyCallPlan(fixture.graph, evaluation, plan)) == CallPlanError::kBinding);
}
void JoinedReference(bool wrong_receiver, unsigned copies) {
  const auto op = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr std::uint8_t base = 0, callee = 1, receiver = 2;
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kLDGLOBAL), op(abc::Opcode::kSTA_V8), base,
      op(abc::Opcode::kLDNULL), op(abc::Opcode::kSTRICTNOTEQ_IMM8_V8), 0, base};
  const auto branch = [&](abc::Opcode code) {
    const auto pc = bytes.size();
    bytes.insert(bytes.end(), {op(code), 0});
    return pc;
  };
  const auto land = [&](std::size_t pc) {
    test::Check(bytes.size() - pc <= INT8_MAX);
    bytes[pc + 1] = static_cast<std::uint8_t>(bytes.size() - pc);
  };
  const auto present = branch(abc::Opcode::kJNEZ_IMM8);
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDUNDEFINED), op(abc::Opcode::kSTA_V8), receiver,
      op(abc::Opcode::kSTA_V8), callee});
  const auto join = branch(abc::Opcode::kJMP_IMM8);
  land(present);
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), base,
      op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0, op(abc::Opcode::kSTA_V8), callee});
  if (wrong_receiver) {
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDFALSE), op(abc::Opcode::kSTA_V8), receiver});
  } else {
    bytes.insert(bytes.end(), {op(abc::Opcode::kMOV_V8_V8), receiver, base});
  }
  land(join);
  for (unsigned i = 0; i < copies; ++i)
    bytes.insert(bytes.end(), {op(abc::Opcode::kMOV_V8_V8), callee, callee});
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), callee,
      op(abc::Opcode::kCALLTHIS0_IMM8_V8), 0, receiver, op(abc::Opcode::kRETURN)});
  const auto handler_pc = static_cast<std::uint32_t>(bytes.size());
  bytes.push_back(op(abc::Opcode::kRETURN));
  auto body = test::Body(bytes);
  abc::TryRegion region;
  region.length = handler_pc;
  region.handler_count = 1;
  abc::CatchHandler handler;
  handler.offset = {handler_pc};
  handler.length = 1;
  body.tries.push_back(region);
  body.handlers.push_back(handler);
  test::WithCapturedExceptionGraph(body, 3, [&](const auto& graph, const auto&, const auto&) {
    const auto plan = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph));
    const auto calls = BuildPhasedCallPlan(graph, plan);
    if (wrong_receiver) {
      const auto& failure = std::get<CallPlanFailure>(calls);
      test::Check(failure.reference && failure.reference->kind == CallReferenceError::kNotPropertyResult);
    } else {
      const auto& accepted = std::get<CallPlan>(calls);
      test::Check(std::ranges::any_of(accepted.operations, [](const auto& call) {
        return std::holds_alternative<JoinedReceiverCall>(call);
      }));
      test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedCallPlan(graph, plan, accepted)));
    }
  });
}
}  // namespace

int main() {
  ReceiverFlow();
  DeferredGuardRetry();
  IndependentReceiverReplay();
  ArraySelectionRetry();
  ScopedReceiverReplay();
  Member(false, false);
  Member(true, false);
  Member(false, true);
  SavedReference(false);
  SavedReference(true);
  ValueAndConstruction();
  NonProperty();
  JoinedReference(false, 0);
  JoinedReference(false, 201);
  JoinedReference(true, 0);
  RejectReplayedReceiver();
  HostedReceiver(false, false, false);
  HostedReceiver(true, false, false);
  HostedReceiver(true, true, true);
  HostedReceiver(true, true, false);
}
