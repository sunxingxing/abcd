// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/call_plan.h"
#include "../../../src/analysis/value_call.h"
#include <limits>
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


void ValueCallProjection() {
  Fixture f;
  using Role = OperandRole;
  auto& graph = f.graph;
  const auto call = f.Add(ValueInvoke{InvokeReceiver::kExplicit, 2}, true,
      {{Role::kCallee, ValueId{0}}, {Role::kReceiver, ValueId{1}},
       {Role::kArgument, ValueId{1}}, {Role::kArgument, ValueId{1}}});
  const auto matches = [&] {
    const auto view = ProjectValueCall<ValueInvoke>(graph, call);
    return view && view->MatchReads(4, [&](std::uint32_t n, const OperandUse& use) {
      return &use == &graph.uses[n];
    });
  };
  Check(matches());
  // Equal values in separate occurrences still have independent purposes.
  graph.uses.back().purpose = ReadPurpose::kProtocol;
  Check(!matches());
  graph.uses.back().purpose = ReadPurpose::kOperand;
  Check(!ProjectValueCall<ValueConstruct>(graph, call));
  std::swap(graph.uses[0].role, graph.uses[1].role);
  Check(!matches());
  std::swap(graph.uses[0].role, graph.uses[1].role);
  graph.uses.back().owner = ValueId{0};
  Check(!matches());
  graph.uses.back().owner = call;
  graph.uses.back().role = Role::kReceiver;
  Check(!matches());
  graph.uses.back().role = Role::kArgument;
  graph.ops.front().first_use.value = 1;
  Check(!matches());
  graph.ops.front().first_use.value = 0;
  auto& invoke = std::get<ValueInvoke>(graph.ops.front().operation);
  invoke.arguments = std::numeric_limits<std::uint32_t>::max();
  Check(!matches());
  invoke.arguments = 2;
  invoke.range_semantics = RangeCallSemantics::kIsaLayout;
  Check(!matches());
  invoke.range_semantics = static_cast<RangeCallSemantics>(255);
  Check(!matches());
  invoke.range_semantics = RangeCallSemantics::kCommon;
  Check(matches());
  invoke.form = CallArgumentForm::kApplyArray;
  Check(!matches());

  const auto parent = f.Add(ValueSuperCall{1, {}}, true, {{Role::kArgument, ValueId{0}}});
  const auto spread = f.Add(ValueConstructApply{}, true,
      {{Role::kConstructor, ValueId{0}}, {Role::kInput, ValueId{1}}});
  const auto read = [](std::uint32_t, const OperandUse&) { return true; };
  const auto implicit = ProjectValueCall<ValueSuperCall>(graph, parent);
  Check(implicit && implicit->source == ir::TargetSource::kImplicit &&
        implicit->site.position == parent.value && implicit->site.origin == parent.value &&
        implicit->MatchReads(1, read) && implicit->HasLocalContinuation() &&
        implicit->PossibleRoute(ir::CallOutcome::kThrow) == ir::CallRoute::kUnwind &&
        !implicit->PossibleRoute(ir::CallOutcome::kFault));
  const auto construct = ProjectValueCall<ValueConstructApply>(graph, spread);
  Check(construct && construct->MatchReads(2, read));
  graph.uses.back().role = Role::kArgument;
  const auto malformed = ProjectValueCall<ValueConstructApply>(graph, spread);
  Check(malformed && !malformed->MatchReads(2, read));

  const auto super_spread = f.Add(ValueSuperSpread{0}, true,
      {{Role::kConstructor, ValueId{0}}, {Role::kInput, ValueId{0}}});
  const auto retained = [&] {
    const auto view = ProjectValueCall<ValueSuperSpread>(graph, super_spread);
    return view && MatchesRetainedReads(*view, 7);
  };
  auto& constructor = graph.uses[graph.ops[super_spread.value].first_use.value];
  auto& array = graph.uses.back();
  constructor.input = InputRead{{7}, 0};
  array.input = InputRead{{7}, 1};
  Check(!retained());
  graph.origins[graph.ops[super_spread.value].origin.value].site = {7};
  Check(retained());
  // Sharing a retained source with its original owner is permitted.
  graph.input.sites.resize(8);
  graph.input.sites[7] = parent;
  Check(retained());
  graph.input.sites[7] = super_spread;
  Check(!retained());
  graph.input.sites.clear();
  std::swap(constructor.input, array.input);
  Check(!retained());
  std::swap(constructor.input, array.input);
  array.purpose = ReadPurpose::kProtocol;
  Check(!retained());

  const auto empty = f.Add(ValueSuperCall{0, {}}, true, {});
  auto& origin = graph.ops[empty.value].origin;
  graph.origins[origin.value].site = {81};
  const auto zero = ProjectValueCall<ValueSuperCall>(graph, empty);
  Check(zero && MatchesRetainedReads(*zero, 81) && !MatchesRetainedReads(*zero, 82));
  auto& zero_op = graph.ops[empty.value];
  zero_op.operand_provenance = OperandProvenance::kImported;
  zero_op.normal = zero_op.before_throw = LanguageEffect::kUserCode |
      LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite | LanguageEffect::kAllocation;
  Check(ProjectValueCall<ValueSuperCall>(graph, empty).has_value());
  zero_op.normal = LanguageEffect::kUserCode;
  Check(!ProjectValueCall<ValueSuperCall>(graph, empty));
  zero_op.operand_provenance = OperandProvenance::kSynthetic;
  origin = {static_cast<std::uint32_t>(graph.origins.size())};
  const auto detached = ProjectValueCall<ValueSuperCall>(graph, empty);
  Check(detached && detached->MatchReads(0, read) && !MatchesRetainedReads(*detached, 81));

  const auto forward = f.Add(ValueSuperCall{0, {}, SuperArgumentSource::kInvocationFrame}, true,
      {{Role::kConstructor, ValueId{0}}});
  const auto forwards = [&] {
    const auto view = ProjectValueCall<ValueSuperCall>(graph, forward);
    return view && view->MatchReads(1, read);
  };
  Check(!forwards());
  graph.uses.back().purpose = ReadPurpose::kProtocol;
  Check(forwards());
  auto& forwarding = graph.ops[forward.value];
  forwarding.operand_provenance = OperandProvenance::kImported;
  graph.uses.back().input = InputRead{graph.origins[forwarding.origin.value].site, 0};
  forwarding.normal = forwarding.before_throw = LanguageEffect::kUserCode |
      LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite | LanguageEffect::kAllocation;
  Check(!forwards());
  forwarding.normal = forwarding.before_throw = forwarding.normal | LanguageEffect::kArgumentsRead;
  Check(forwards());
  forwarding.operand_provenance = OperandProvenance::kSynthetic;
  auto& parent_call = std::get<ValueSuperCall>(graph.ops[forward.value].operation);
  parent_call.source = SuperArgumentSource::kExplicit;
  parent_call.callee = SuperCalleeSource::kAccumulator;
  Check(!forwards());
  graph.uses.back().purpose = ReadPurpose::kOperand;
  Check(forwards());
  Check(!DescribeEvaluation(ValueSuperCall{0, {}, SuperArgumentSource::kExplicit,
                                            SuperCalleeSource::kAccumulator}));
  Check(!DescribeEvaluation(ValueSuperCall{1, {}, SuperArgumentSource::kInvocationFrame}));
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
  forged.operations.front() = ValueCall{};
  Check(std::get<CallPlanFailure>(VerifyCallPlan(fixture.graph, evaluation, forged)) == CallPlanError::kBinding);
  Check(std::holds_alternative<ValueCall>(forged.operations.front()));
  forged = plan;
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

// Reference validation of the first proposal fails, but a later call
// cannot even be proposed. Preserve proposal-first failure attribution.
void RejectionOrder() {
  Fixture fixture;
  fixture.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}});
  fixture.Add(ValueInvoke{InvokeReceiver::kExplicit, 0}, true,
      {{OperandRole::kCallee, ValueId{2}}, {OperandRole::kReceiver, ValueId{1}}});
  const auto last = fixture.Add(ValueInvoke{InvokeReceiver::kExplicit, 0}, true,
      {{OperandRole::kCallee, ValueId{0}}, {OperandRole::kReceiver, ValueId{1}}});
  const auto evaluation = fixture.Evaluation();
  const auto failure = std::get<CallPlanFailure>(BuildCallPlan(fixture.graph, evaluation));
  Check(failure.reference && failure.reference->call == last &&
        failure.reference->kind == CallReferenceError::kNotPropertyResult);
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
void ArgumentMultiplicity() {
  // The last observation must never wrap a compact many-use count to one.
  for (const auto count : {1u, 2u, 256u, 257u}) {
    Fixture f;
    const auto array = f.Add(ValueArrayAllocation{}, true, {});
    const auto carrier = *f.graph.ops[array.value].result;
    f.graph.ops[array.value].normal = LanguageEffect::kAllocation;
    f.graph.ops[array.value].before_throw = LanguageEffect::kNone;
    f.graph.ops[array.value].exceptional = ExceptionalCompletion::kImpossible;
    for (unsigned i = 0; i < count; ++i)
      f.Add(ValueInvoke{InvokeReceiver::kUndefined, 1}, true,
            {{OperandRole::kCallee, ValueId{0}}, {OperandRole::kArgument, carrier}});
    const auto evaluation = f.Evaluation();
    CallArgumentUses uses(f.graph, evaluation);
    Check(!uses.SoleUse(ValueId{UINT32_MAX}));
    Check(uses.SoleUse(carrier) == (count == 1));
    Check(!uses.SoleUse(ValueId{1}));
    Check(uses.SoleUse(ValueId{0}) == (count == 1));
    Check(uses.SoleUse(carrier) == (count == 1));
  }
}

void CallReadIdentity() {
  Fixture f;
  const auto invoke = f.Add(ValueInvoke{InvokeReceiver::kUndefined, 2}, true,
      {{OperandRole::kCallee, ValueId{0}}, {OperandRole::kArgument, ValueId{1}},
       {OperandRole::kArgument, ValueId{1}}});
  const auto construct = f.Add(ValueConstruct{1}, true,
      {{OperandRole::kConstructor, ValueId{0}}, {OperandRole::kArgument, ValueId{1}}});
  for (auto id : {invoke, construct}) {
    auto& op = f.graph.ops[id.value];
    // Input sites need not coincide with operation IDs or PCs.
    const InputSiteId site{17 + id.value};
    f.graph.origins[op.origin.value].site = site;
    for (std::uint32_t n = 0; n < op.use_count; ++n)
      f.graph.uses[op.first_use.value + n].input = InputRead{site, n};
  }
  auto& imported = f.graph.ops[invoke.value];
  imported.operand_provenance = OperandProvenance::kImported;
  imported.normal = imported.before_throw = LanguageEffect::kHeapRead |
      LanguageEffect::kHeapWrite | LanguageEffect::kUserCode;
  const auto evaluation = f.Evaluation();
  const auto plan = std::get<CallPlan>(BuildCallPlan(f.graph, evaluation));
  imported.before_throw = LanguageEffect::kNone;
  Check(std::holds_alternative<EvaluationFailure>(BuildEvaluationPlan(f.graph)));
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(f.graph, evaluation)));
  imported.before_throw = imported.normal;
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(f.graph, evaluation)));
  imported.operand_provenance = OperandProvenance::kSynthetic;
  const auto ordered = [&] {
    const auto view = ProjectValueCall<ValueInvoke>(f.graph, invoke);
    return view && view->MatchReads(3, [](auto, const OperandUse&) { return true; });
  };
  Check(ordered());
  const auto rejected = [&] {
    Check(!ordered());
    Check(std::holds_alternative<CallPlanFailure>(VerifyCallPlan(f.graph, evaluation, plan)));
    Check(std::holds_alternative<CallPlanFailure>(BuildCallPlan(f.graph, evaluation)));
  };
  auto& uses = f.graph.uses;
  const auto saved = uses[1].input;
  uses[1].input.reset();
  rejected();
  uses[1].input = saved;
  const auto target = uses[0].input;
  uses[0].input.reset();
  rejected();
  uses[0].input = target;
  std::swap(uses[1].input, uses[2].input);
  rejected();
  std::swap(uses[1].input, uses[2].input);
  std::swap(uses[1].input, uses[4].input);
  rejected();
  std::swap(uses[1].input, uses[4].input);
  Check(std::holds_alternative<std::uint64_t>(VerifyCallPlan(f.graph, evaluation, plan)));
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
  for (auto site : {call, construct}) {
    auto& occurrence = fixture.graph.uses[fixture.graph.ops[site.value].first_use.value];
    const auto saved = occurrence;
    const auto reject = [&] {
      Check(std::get<CallPlanFailure>(VerifyCallPlan(fixture.graph, evaluation, plan)) ==
            CallPlanError::kEvaluation);
      occurrence = saved;
    };
    occurrence.owner = ValueId{0};
    reject();
    occurrence.role = OperandRole::kReceiver;
    reject();
    occurrence.purpose = ReadPurpose::kProtocol;
    reject();
  }
  Check(std::holds_alternative<std::uint64_t>(VerifyCallPlan(fixture.graph, evaluation, plan)));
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
  test::WithCapturedExceptionGraph(body, 3, [&](const auto& graph, const auto&, const auto& input) {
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
      if (!copies) {
        auto swapped = graph;
        const auto joined = std::ranges::find_if(accepted.operations, [](const auto& binding) {
          return std::holds_alternative<JoinedReceiverCall>(binding);
        });
        const auto first = swapped.ops.at(joined - accepted.operations.begin()).first_use.value;
        auto& target_read = swapped.uses.at(first).input;
        auto& receiver_read = swapped.uses.at(first + 1).input;
        test::Check(target_read && receiver_read);
        std::swap(target_read, receiver_read);
        test::Check(std::holds_alternative<CallPlanFailure>(VerifyPhasedCallPlan(swapped, plan, accepted)));
        test::Check(std::holds_alternative<CallPlanFailure>(BuildPhasedCallPlan(swapped, plan)));
        const auto index = static_cast<std::size_t>(joined - accepted.operations.begin());
        const auto& call = graph.ops.at(index);
        const auto site = graph.origins.at(call.origin.value).site;
        test::Check(call.operand_provenance == OperandProvenance::kImported);
        const auto reject = [&] {
          test::Check(std::holds_alternative<CallPlanFailure>(VerifyPhasedCallPlan(swapped, plan, accepted)));
          test::Check(std::holds_alternative<CallPlanFailure>(BuildPhasedCallPlan(swapped, plan)));
        };
        target_read.reset();
        receiver_read.reset();
        reject();
        swapped = graph;
        swapped.input.sites.at(site.value).reset();
        reject();
        // Changing both the origin and the reads must not transfer
        // ownership of another site's inputs to this call.
        swapped = graph;
        const InputSiteId other{site.value ? 0u : 1u};
        swapped.origins.at(call.origin.value).site = other;
        for (std::uint32_t i = 0; i < call.use_count; ++i)
          swapped.uses.at(first + i).input->site = other;
        reject();
        swapped = graph;
        swapped.ops.at(index).operand_provenance = OperandProvenance::kSynthetic;
        test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(swapped, input)));
        reject();
        swapped.ops.at(index).before_throw = LanguageEffect::kNone;
        test::Check(std::holds_alternative<EvaluationFailure>(BuildPhasedEvaluationPlan(swapped)));
        test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(swapped, plan)));
        swapped = graph;
        swapped.origins.at(call.origin.value).disposition = OriginDisposition::kElidedPure;
        reject();
      }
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
  ValueCallProjection();
  Member(false, false);
  Member(true, false);
  Member(false, true);
  RejectionOrder();
  SavedReference(false);
  SavedReference(true);
  ArgumentMultiplicity();
  CallReadIdentity();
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
