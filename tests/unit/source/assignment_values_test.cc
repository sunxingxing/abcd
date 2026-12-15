// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/function_values.h"
#include "../../../src/source/function_tree.h"
#include "../../../src/source/tree_semantics.h"
#include "abcd/source/tree_printer.h"
#include <sstream>
#include "../../../src/source/call_plan.h"
#include "../../../src/source/assignment_values.h"
#include "../../../src/source/evaluation_plan.h"
#include "../../../src/source/phase_corridor.h"

#include "../../../src/analysis/phased_value_import.h"
#include "analysis/ssa_fixture.h"
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <source_location>

namespace {
using namespace abcd::analysis;
using namespace abcd::source;
void Check(bool value, std::source_location where = std::source_location::current()) { if (!value) { std::fprintf(stderr, "assignment_values_test:%u\n", where.line()); std::abort(); } }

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
  EvaluationPlan Evaluation(std::span<const DeferredCellInitialization> declarations = {}) {
    graph.blocks = {{{0}, static_cast<std::uint32_t>(graph.ops.size()), {0}, 0}};
    auto result = BuildEvaluationPlan(graph, IncomingCells::kReject, {}, {}, {}, {},
        ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {}, nullptr, declarations);
    if (const auto* error = std::get_if<EvaluationFailure>(&result)) {
      std::fprintf(stderr, "evaluation kind=%u obligation=%u cause=%zu op=%u\n", unsigned(error->kind),
          unsigned(error->evaluation.obligation), error->evaluation.plan_cause.index(),
          error->evaluation.location.operation ? error->evaluation.location.operation->value : UINT32_MAX);
      if (const auto* cell = std::get_if<CellEvaluationError>(&error->evaluation.plan_cause))
        std::fprintf(stderr, "cell=%u\n", unsigned(*cell));
    }
    Check(std::holds_alternative<EvaluationPlan>(result));
    return std::get<EvaluationPlan>(std::move(result));
  }
  ValueProgram graph;
};

std::uint64_t Assignments(std::uint32_t count, bool earlier_read = false) {
  Fixture fixture;
  std::vector<OpId> stores;
  for (std::uint32_t i = 0; i < count; ++i) {
    const ValueId rhs{static_cast<std::uint32_t>(fixture.graph.values.size())};
    fixture.graph.values.push_back({EntryDefinition{ParameterEntry{i + 2}}, ValueKinds::Language(), {}});
    if (earlier_read) fixture.Add(ValueInvoke{InvokeReceiver::kUndefined, 1}, true,
        {{OperandRole::kCallee, ValueId{1}}, {OperandRole::kArgument, rhs}});
    const auto read = fixture.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}});
    const auto store = fixture.Add(ValueNamedWrite{{1}}, false,
        {{OperandRole::kBase, ValueId{1}}, {OperandRole::kStoredValue, rhs}});
    fixture.Add(ValueInvoke{InvokeReceiver::kExplicit, 1}, true,
        {{OperandRole::kCallee, *fixture.graph.ops[read.value].result},
         {OperandRole::kReceiver, ValueId{0}}, {OperandRole::kArgument, rhs}});
    stores.push_back(store);
  }
  const auto plan = fixture.Evaluation();
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
  Check(std::holds_alternative<CallPlan>(BuildCallPlan(fixture.graph, plan)));
  for (const auto store : stores) {
    Check(!fixture.graph.ops[store.value].result);
    Check(fixture.graph.ops[store.value].exceptional == ExceptionalCompletion::kMayThrow);
    Check(fixture.graph.ops[store.value].before_throw == LanguageEffect::kUserCode);
    Check(plan.operations[store.value].kind == EvaluationKind::kInline);
    auto forged = plan;
    const auto use = *forged.assignment_consumers[store.value];
    forged.assignment_values[use.value] = OpId{store.value - 1};
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, forged)));
    forged = plan; forged.assignment_values[use.value].reset();
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, forged)));
    forged = plan; forged.operations[store.value] = {EvaluationKind::kRoot, {}, {}};
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, forged)));
    auto changed = fixture.graph;
    changed.uses[use.value].operand = ValueId{0};
    bool refused = false;
    try { VerifyAssignmentValues(changed, plan, {}); }
    catch (EvaluationError error) { refused = error == EvaluationError::kOwnership; }
    Check(refused); // Stored RHS and argument no longer have the same SSA identity.
    if (count > 1) break; // A small mutation oracle; scale test itself is linear.
  }

  Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(fixture.graph)));

  if (count == 1) {

    Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(fixture.graph)));

  }
  return plan.work;
}
void CompetingAssignmentConsumers() {
  Fixture fixture;
  const ValueId rhs{1};
  const auto store = fixture.Add(ValueNamedWrite{{0}}, false,
      {{OperandRole::kBase, ValueId{0}}, {OperandRole::kStoredValue, rhs}});
  fixture.Add(ValueInvoke{InvokeReceiver::kUndefined, 2}, true,
      {{OperandRole::kCallee, ValueId{0}}, {OperandRole::kArgument, rhs}, {OperandRole::kArgument, rhs}});
  const auto plan = fixture.Evaluation();
  Check(plan.assignment_values.empty());
  Check(plan.operations[store.value].kind == EvaluationKind::kRoot);
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
}
std::uint64_t SharedArguments(std::uint32_t count) {
  Fixture fixture;
  std::vector<std::pair<OpId, OpId>> writes;
  const ValueId receiver{0}, input{1};
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto before = fixture.Add(ValueNamedWrite{{0}}, false,
        {{OperandRole::kBase, receiver}, {OperandRole::kStoredValue, input}});
    const auto lookup = fixture.Add(ValueNamedRead{{1}}, true, {{OperandRole::kBase, receiver}});
    const auto after = fixture.Add(ValueNamedWrite{{2}}, false,
        {{OperandRole::kBase, receiver}, {OperandRole::kStoredValue, input}});
    fixture.Add(ValueInvoke{InvokeReceiver::kExplicit, 2}, true,
        {{OperandRole::kCallee, *fixture.graph.ops[lookup.value].result}, {OperandRole::kReceiver, receiver},
         {OperandRole::kArgument, input}, {OperandRole::kArgument, input}});
    writes.emplace_back(before, after);
  }
  const auto plan = fixture.Evaluation();
  Check(plan.assignment_values.empty());
  Check(std::holds_alternative<CallPlan>(BuildCallPlan(fixture.graph, plan)));
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
  for (const auto [before, after] : writes) {
    Check(!plan.argument_prefixes.Owns(before) && plan.argument_prefixes.Owns(after));
    Check(plan.operations[after.value].kind == EvaluationKind::kRoot);
  }
  auto forged = plan;
  const auto [before, after] = writes.front();
  forged.argument_prefixes.owners[before.value] = forged.argument_prefixes.owners[after.value];
  forged.argument_prefixes.owners[after.value].reset();
  forged.argument_prefixes.roots.front() = before;
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, forged)));
  return plan.work;
}
// Assignment value identity does not depend on the consumer being a call.
void ComposedAssignment(bool intervening) {
  Fixture fixture;
  const auto store = fixture.Add(ValueNamedWrite{{0}}, false,
      {{OperandRole::kBase, ValueId{0}}, {OperandRole::kStoredValue, ValueId{1}}});
  if (intervening)
    fixture.Add(ValueInvoke{InvokeReceiver::kUndefined, 0}, true,
        {{OperandRole::kCallee, ValueId{0}}});
  const auto sum = fixture.Add(ValueBinary{BinaryOperator::kAdd}, true,
      {{OperandRole::kLeft, ValueId{0}}, {OperandRole::kRight, ValueId{1}}});
  const auto plan = fixture.Evaluation();
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
  const UseId consumer{fixture.graph.ops[sum.value].first_use.value + 1};
  if (intervening) {
    Check(!AssignmentProducer(plan, consumer));
    Check(plan.operations[store.value].kind == EvaluationKind::kRoot);
  } else {
    Check(AssignmentProducer(plan, consumer) == store);
    Check(plan.operations[store.value].kind == EvaluationKind::kInline);
    auto forged = plan;
    forged.assignment_values[consumer.value].reset();
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, forged)));
  }
}
void ExternalEvent() {
  Fixture fixture;
  const auto read=fixture.Add(ValueNamedRead{{0}},true,{{OperandRole::kBase,ValueId{0}}});
  const auto store=fixture.Add(ValueNamedWrite{{1}},false,{{OperandRole::kBase,ValueId{0}},{OperandRole::kStoredValue,ValueId{1}}});
  fixture.Add(ValueInvoke{InvokeReceiver::kUndefined,0},true,{{OperandRole::kCallee,ValueId{0}}});
  fixture.Add(ValueInvoke{InvokeReceiver::kExplicit,1},true,{{OperandRole::kCallee,*fixture.graph.ops[read.value].result},{OperandRole::kReceiver,ValueId{0}},{OperandRole::kArgument,ValueId{1}}});
  const auto plan=fixture.Evaluation();
  Check(plan.assignment_values.empty());
  Check(plan.operations[store.value].kind==EvaluationKind::kRoot);
  const auto calls = BuildCallPlan(fixture.graph, plan);
  Check(std::holds_alternative<CallPlan>(calls));
  Check(std::holds_alternative<std::uint64_t>(VerifyCallPlan(fixture.graph, plan, std::get<CallPlan>(calls))));
  const auto& prefixes = plan.argument_prefixes;
  Check(prefixes.roots == std::vector<OpId>{store, OpId{2}});
  auto forged = plan;
  std::swap(forged.argument_prefixes.roots[0], forged.argument_prefixes.roots[1]);
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, forged)));
}
void MultipleArguments(bool reversed, bool emit = false) {
  Fixture fixture;
  fixture.graph.values.push_back({EntryDefinition{ParameterEntry{2}}, ValueKinds::Language(), {}});
  fixture.graph.values.push_back({EntryDefinition{ParameterEntry{3}}, ValueKinds::Language(), {}});
  const auto callee=fixture.Add(ValueNamedRead{{0}},true,{{OperandRole::kBase,ValueId{0}}});
  for(auto v : {reversed?3U:2U,reversed?2U:3U})
    fixture.Add(ValueNamedWrite{{1}},false,{{OperandRole::kBase,ValueId{1}},{OperandRole::kStoredValue,ValueId{v}}});
  const auto call=fixture.Add(ValueInvoke{InvokeReceiver::kExplicit,2},true,
    {{OperandRole::kCallee,*fixture.graph.ops[callee.value].result}, {OperandRole::kReceiver,ValueId{0}},
     {OperandRole::kArgument,ValueId{2}},{OperandRole::kArgument,ValueId{3}}});
  const auto result = fixture.Add(ValueReturn{}, false,
      {{OperandRole::kReturnValue, *fixture.graph.ops[call.value].result}});
  auto& returned = fixture.graph.ops[result.value];
  returned.normal = returned.before_throw = LanguageEffect::kNone;
  returned.exceptional = ExceptionalCompletion::kImpossible;
  const auto plan=fixture.Evaluation();
  const auto calls=BuildCallPlan(fixture.graph,plan);
  const UseId first{fixture.graph.ops[call.value].first_use.value + 2};
  const UseId second{first.value + 1};
  if(reversed) {
    Check(std::holds_alternative<CallPlan>(calls));
    Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
    // The first original store runs as a prefix of the first argument.
    // Its value is still passed in the second argument position.
    Check(plan.argument_prefixes.Owns(OpId{1}));
    Check(plan.argument_prefixes.owners[1] == first);
    Check(AssignmentProducer(plan, first) == OpId{2});
    Check(!AssignmentProducer(plan, second));
    auto forged = plan;
    forged.argument_prefixes.owners[1] = second;
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, forged)));
  } else {
    Check(std::holds_alternative<CallPlan>(calls));
    auto forged=plan;
    std::swap(forged.assignment_values[first.value],forged.assignment_values[second.value]);
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph,forged)));
  }
  if (emit) {
    const auto& graph = fixture.graph;
    const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
    FunctionSyntax syntax{};
    syntax.callable = CallableKind::kFunction;
    syntax.strictness = Strictness::kStrict;
    syntax.names = {u"target", u"sink", u"first", u"second", u"member", u"field"};
    for (unsigned i = 0; i < 4; ++i) syntax.parameters.push_back({NameId{i}, NameEvidence::kDebugRange});
    std::vector<ExpressionConstant> constants(graph.ops.size());
    constants[callee.value] = NameId{4};
    constants[1] = constants[2] = NameId{5};
    const ExpressionConstants resolved{constants, syntax.names.size()};
    const auto built = BuildFunctionTree(graph, control, plan, syntax, resolved);
    Check(std::holds_alternative<ConstructedFunction>(built));
    const auto& tree = std::get<ConstructedFunction>(built).tree;
    Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph, control, plan, tree, resolved)));
    Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree, std::cout)));
  }
}
void Phased(bool snapshot, bool split, std::uint32_t copies, bool lexical = false, bool branch = false) {
  using namespace abcd;
  const auto op=[](abc::Opcode c){return static_cast<std::uint8_t>(c);};
  constexpr std::uint8_t callee=0, argument=1, receiver=6, rhs=5;
  std::vector<std::uint8_t> bytes;
  if (lexical) bytes = {op(abc::Opcode::kNEWLEXENV_IMM8), 1,
      op(abc::Opcode::kLDUNDEFINED), op(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0};
  const auto try_start = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {op(abc::Opcode::kMOV_V8_V8),argument,receiver,
    op(abc::Opcode::kLDA_V8),receiver,op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16),0,0,0,
    op(abc::Opcode::kSTA_V8),callee,op(abc::Opcode::kLDA_V8),rhs});
  for(std::uint32_t i=0;i<copies;++i) bytes.insert(bytes.end(),{op(abc::Opcode::kMOV_V8_V8),rhs,rhs});
  if (lexical) bytes.insert(bytes.end(), {op(abc::Opcode::kCALLARG0_IMM8), 0,
      op(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0});
  else bytes.insert(bytes.end(),{op(abc::Opcode::kSTOBJBYNAME_IMM8_ID16_V8),0,1,0,receiver});
  bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8),argument});
  if(split) bytes.insert(bytes.end(),{op(abc::Opcode::kJMP_IMM8),2});
  bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),callee,op(abc::Opcode::kCALLTHIS1_IMM8_V8_V8),0,receiver,argument});
  if (branch) bytes.insert(bytes.end(), {op(abc::Opcode::kISTRUE),
      op(abc::Opcode::kJEQZ_IMM8), 4, op(abc::Opcode::kLDTRUE), op(abc::Opcode::kRETURN),
      op(abc::Opcode::kLDFALSE)});
  bytes.push_back(op(abc::Opcode::kRETURN));
  const auto handler_pc=static_cast<std::uint32_t>(bytes.size());
  if(snapshot) bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),argument});
  bytes.push_back(op(abc::Opcode::kRETURN));
  auto body=test::Body(bytes);
  abc::TryRegion region; region.offset={try_start};region.length=handler_pc-try_start;region.handler_count=1;
  abc::CatchHandler handler; handler.offset={handler_pc};handler.length=snapshot?3:1;
  body.tries.push_back(region);body.handlers.push_back(handler);
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(3,4,{true,true,false,true}));
  const auto flow=std::get<ExceptionFlow>(BuildExceptionFlow(body,abc::ProfileId::kDynamic1301,frame.registers));

  const auto ssa=std::get<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers));
  std::vector<EntryValueFact> entries;
  for(std::size_t i=0;i<ssa.Values().size();++i){const auto& v=ssa.Values()[i];
    const auto* reg=std::get_if<abc::RegisterId>(&v.slot);
    if(reg && reg->value>=frame.locals && std::holds_alternative<MethodEntry>(v.origin)) entries.push_back({{static_cast<std::uint32_t>(i)},ValueKinds::Language()});}
  const auto env=std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));

  const auto values=std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entries,PendingExceptionValues::kLanguage, {}, {}, CallResultValues::kLanguage));
  const auto proof=std::get<ExceptionInputProof>(VerifyExceptionInputs(flow,ssa,env,values));
  const auto graph=std::get<ValueProgram>(ImportPhasedValues({flow,ssa,env,values,proof,frame}));
  const auto plan=std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph));
  Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph,plan)));
  const auto calls=BuildPhasedCallPlan(graph,plan);
  // Existing corridor projection supports fallthrough phase splitting. A
  // taken-edge jump still needs the general corridor extension; keep it refused.
  if(snapshot || split) Check(std::holds_alternative<CallPlanFailure>(calls));
  else {
    Check(std::holds_alternative<CallPlan>(calls));
    Check(!plan.assignment_values.empty());
    if (lexical) {
      const auto store = std::find_if(plan.assignment_consumers.begin(), plan.assignment_consumers.end(),
          [](const auto& use) { return use.has_value(); });
      Check(store != plan.assignment_consumers.end());
      const auto id = AssignmentProducer(plan, **store);
      Check(id.has_value());
      const auto value = graph.ops[id->value].first_use;
      const auto rhs = EvaluationProducer(graph, plan, value);
      Check(rhs && std::holds_alternative<ValueInvoke>(graph.ops[rhs->value].operation));
      Check(plan.operations[rhs->value] == OpEvaluation{EvaluationKind::kInline, value, {}});
    }
    auto forged=plan;
    for(std::size_t i=0;i<forged.assignment_consumers.size();++i) if(forged.assignment_consumers[i]){
      forged.operations[i]={EvaluationKind::kRoot,{}, {}};break;}
    Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph,forged)));
  }
}
} // namespace
enum class PhiBoundary { kNone, kExtraRead, kInterveningCall, kDifferentOutput };
void PhiAssignments(bool emit = false) {
  using namespace abcd;
  for(unsigned copies:{0u,1u,200u,201u})for(bool split:{false,true})for(bool invoke:{false,true})for(auto boundary:{PhiBoundary::kNone,PhiBoundary::kExtraRead,PhiBoundary::kInterveningCall,PhiBoundary::kDifferentOutput}) {
    const auto op=[](abc::Opcode code){return static_cast<std::uint8_t>(code);};
    std::vector<std::uint8_t> bytes{op(abc::Opcode::kLDA_V8),3,op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16),0,1,0,
      op(abc::Opcode::kSTA_V8),1,op(abc::Opcode::kLDA_V8),3,op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16),0,0,0,
      op(abc::Opcode::kSTA_V8),0,op(abc::Opcode::kLDNULL),op(abc::Opcode::kSTRICTEQ_IMM8_V8),0,0};
    const auto jump=[&](abc::Opcode code){const auto at=bytes.size();bytes.insert(bytes.end(),{op(code),0,0,0,0});return at;};
    const auto patch=[&](std::size_t at,std::size_t target){const auto delta=static_cast<std::uint32_t>(target-at);for(unsigned i=0;i<4;++i)bytes[at+1+i]=static_cast<std::uint8_t>(delta>>(8*i));};
    const auto first=jump(abc::Opcode::kJNEZ_IMM32);
    bytes.insert(bytes.end(),{op(abc::Opcode::kLDUNDEFINED),op(abc::Opcode::kSTRICTEQ_IMM8_V8),0,0});
    const auto second=jump(abc::Opcode::kJEQZ_IMM32);patch(first,bytes.size());
    bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),5});
    if(invoke)bytes.insert(bytes.end(),{op(abc::Opcode::kCALLARG0_IMM8),0});
    bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),0});
    for(unsigned i=0;i<copies;++i)bytes.insert(bytes.end(),{op(abc::Opcode::kMOV_V8_V8),2,0,op(abc::Opcode::kMOV_V8_V8),0,2});
    bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),0,op(abc::Opcode::kSTOBJBYNAME_IMM8_ID16_V8),0,0,0,3});
    switch(boundary){
      case PhiBoundary::kNone:break;
      case PhiBoundary::kExtraRead:bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),0,op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16),0,2,0});break;
      case PhiBoundary::kInterveningCall:bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),4,op(abc::Opcode::kCALLARG0_IMM8),0});break;
      case PhiBoundary::kDifferentOutput:bytes.insert(bytes.end(),{op(abc::Opcode::kLDUNDEFINED),op(abc::Opcode::kSTA_V8),0});break;
    }
    if(split){const auto at=jump(abc::Opcode::kJMP_IMM32);patch(at,bytes.size());}
    patch(second,bytes.size());
    bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),1,op(abc::Opcode::kCALLTHIS1_IMM8_V8_V8),0,3,0,op(abc::Opcode::kRETURN)});
    const auto body=test::Body(bytes);const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(3,3,{}));
    RouteInputIdentity identity;identity.profile=abc::ProfileId::kDynamic1206;
    const auto input=std::get<FunctionInput>(FunctionInput::Build(identity,{200},{100},body,frame,InputCaptureMode::kConditional));
    const auto graph=std::get<FunctionValues>(BuildFunctionValues(input,body,frame)).graph;
    const auto result=BuildEvaluationPlan(graph);Check(std::holds_alternative<EvaluationPlan>(result));
    const auto& plan=std::get<EvaluationPlan>(result);Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph,plan)));
    unsigned assignments=0;for(std::size_t i=0;i<plan.assignment_consumers.size();++i)if(plan.assignment_consumers[i]) {
      ++assignments;Check(plan.operations[i].kind==EvaluationKind::kPhiInput);
    }
    if(boundary!=PhiBoundary::kNone){
      Check(assignments==0);

      const auto retry=BuildEvaluationPlan(graph);
      Check(std::holds_alternative<EvaluationPlan>(retry));
      continue;
    }
    if(assignments!=1)std::fprintf(stderr,"phi assignment missing copies%u split%d\n",copies,split);
    Check(assignments==1);Check(std::holds_alternative<CallPlan>(BuildCallPlan(graph,plan)));
    const auto control=std::get<ControlPlan>(BuildControlPlan(graph));
    FunctionSyntax syntax{};syntax.identity=identity;syntax.method={200};syntax.callable=CallableKind::kFunction;syntax.strictness=Strictness::kStrict;
    syntax.names={u"target",u"flag",u"rhs",u"field",u"member"};
    syntax.parameters={{NameId{0},NameEvidence::kDebugRange},{NameId{1},NameEvidence::kDebugRange},{NameId{2},NameEvidence::kDebugRange}};
    std::vector<ExpressionConstant> constants(graph.ops.size());
    for(std::size_t i=0;i<graph.ops.size();++i) {
      if(const auto* read=std::get_if<ValueNamedRead>(&graph.ops[i].operation))constants[i]=NameId{read->name.value+3};
      if(const auto* write=std::get_if<ValueNamedWrite>(&graph.ops[i].operation))constants[i]=NameId{write->name.value+3};
    }
    const ExpressionConstants resolved{constants,syntax.names.size()};
    const auto built=BuildFunctionTree(graph,control,plan,syntax,resolved);
    if(!std::holds_alternative<ConstructedFunction>(built))std::fprintf(stderr,"phi tree failed copies%u split%d invoke%d\n",copies,split,invoke);
    Check(std::holds_alternative<ConstructedFunction>(built));const auto& tree=std::get<ConstructedFunction>(built).tree;
    Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph,control,plan,tree,resolved)));
    bool mutated=false;
    for(std::size_t i=0;i<tree.expressions.size();++i)if(const auto* assignment=std::get_if<AssignmentExpr>(&tree.expressions[i].expression);
        assignment&&std::holds_alternative<MemberTarget>(assignment->target)) {
      auto wrong=tree;wrong.expressions[i].expression=tree.expressions[assignment->value.value].expression;
      Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph,control,plan,wrong,resolved)));mutated=true;break;
    }
    Check(mutated);
    std::ostringstream output;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,output)));
    if(emit){
      constexpr char hex[]="0123456789abcdef";std::cout<<invoke<<' '<<copies<<' '<<split<<' ';
      for(const unsigned char c:output.str())std::cout<<hex[c>>4]<<hex[c&15];
      std::cout<<'\n';
    }

  }
}

void AssignmentProtection(std::size_t padding) {
  using namespace abcd;
  const auto take = []<class T, class... Errors>(std::variant<T, Errors...> result,
      std::source_location at = std::source_location::current()) {
    Check(std::holds_alternative<T>(result), at);
    return std::get<T>(std::move(result));
  };
  const auto op = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr std::uint8_t kParameter = 3;
  for (const bool outside : {false, true}) {
    std::vector<std::uint8_t> bytes{op(abc::Opcode::kNEWLEXENV_IMM8), 1,
        op(abc::Opcode::kLDA_V8), kParameter};
    const auto store_pc = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0});
    bytes.insert(bytes.end(), padding, op(abc::Opcode::kNOP));
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kParameter});
    const auto read_pc = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0, op(abc::Opcode::kRETURN)});
    const auto handler = static_cast<std::uint32_t>(bytes.size());
    bytes.push_back(op(abc::Opcode::kRETURN));
    auto body = test::Body(bytes);
    const auto start = outside ? read_pc : store_pc;
    body.tries = {{{start}, handler - start, 0, 1}};
    body.handlers = {{std::nullopt, {handler}, 1}};
    const auto frame = take(abc::BuildFrameLayout(0, 4, {true, true, false, true}));
    const auto flow = take(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, frame.registers));
    const auto ssa = take(ExceptionSsa::Build(flow, frame.registers));
    const auto env = take(AnalyzeExceptionEnvironments(flow));
    std::vector<EntryValueFact> inputs;
    for (std::uint32_t i = 0; i < ssa.Values().size(); ++i) {
      if (std::holds_alternative<abc::RegisterId>(ssa.Values()[i].slot) &&
          std::holds_alternative<MethodEntry>(ssa.Values()[i].origin))
        inputs.push_back({{i}, ValueKinds::Language()});
    }
    const auto values = take(ExceptionValueFlow::Build(flow, ssa, inputs, PendingExceptionValues::kLanguage));
    const auto proof = take(VerifyExceptionInputs(flow, ssa, env, values));
    const auto graph = take(ImportPhasedValues({flow, ssa, env, values, proof, frame}));
    const auto layout = take(BuildExceptionRegions(body, flow));
    const auto store = std::ranges::find_if(graph.ops, [](const ValueOp& value) {
      return std::holds_alternative<ValueLexicalStore>(value.operation);
    });
    Check(store != graph.ops.end());
    const auto id = OpId{static_cast<std::uint32_t>(store - graph.ops.begin())};
    const auto without_protection = take(BuildPhasedEvaluationPlan(graph));
    Check(without_protection.operations[id.value].kind == EvaluationKind::kInline);
    const ScopedExceptionLayout scope(graph, &layout);
    const auto plan = take(BuildPhasedEvaluationPlan(graph));
    Check(plan.operations[id.value].kind == (outside ? EvaluationKind::kRoot : EvaluationKind::kInline));
    Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, plan)));
    if (outside) Check(std::holds_alternative<EvaluationFailure>(
        VerifyPhasedEvaluationPlan(graph, without_protection)));
  }
}

std::uint64_t CellAssignments(std::uint32_t count, bool declaration, bool observed = false) {
  Fixture fixture;
  const auto allocation = fixture.Add(ValueEnvironmentPush{static_cast<std::uint16_t>(count), {}}, true, {});
  auto& push = fixture.graph.ops[allocation.value];
  push.normal = LanguageEffect::kEnvironmentWrite | LanguageEffect::kAllocation;
  push.before_throw = LanguageEffect::kNone;
  fixture.graph.values[push.result->value].domain = ValueKinds::Environment();
  std::vector<OpId> stores;
  std::vector<DeferredCellInitialization> declarations;
  std::vector<OpId> reads;
  const auto store_cell = [&](std::uint32_t slot, ValueOperand value) {
    const auto id = fixture.Add(ValueLexicalStore{{{0}, {static_cast<std::uint16_t>(slot)}}}, false, {{OperandRole::kStoredValue, value}});
    auto& op = fixture.graph.ops[id.value];
    op.normal = LanguageEffect::kLexicalWrite | LanguageEffect::kEnvironmentRead;
    op.before_throw = LanguageEffect::kNone; op.exceptional = ExceptionalCompletion::kImpossible;
    return id;
  };
  for (std::uint32_t slot = 0; slot < count; ++slot) {
    if (!declaration) store_cell(slot, SpecialValue::kUndefined);
    const ValueId value{static_cast<std::uint32_t>(fixture.graph.values.size())};
    fixture.graph.values.push_back({EntryDefinition{ParameterEntry{slot + 2}}, ValueKinds::Language(), {}});
    std::optional<ValueId> read;
    if (!declaration) {
      const auto load = fixture.Add(ValueLexicalLoad{{{0}, {static_cast<std::uint16_t>(slot)}}}, true, {});
      reads.push_back(load); auto& op = fixture.graph.ops[load.value];
      op.normal = LanguageEffect::kLexicalRead | LanguageEffect::kEnvironmentRead;
      op.before_throw = LanguageEffect::kNone; op.exceptional = ExceptionalCompletion::kImpossible;
      read = op.result;
      auto operand = *read;
      for (unsigned i = 0; i < 2; ++i) {
        const auto copy = fixture.Add(ValueCopy{}, true, {{OperandRole::kInput, operand}});
        auto& transport = fixture.graph.ops[copy.value];
        transport.normal = transport.before_throw = LanguageEffect::kNone;
        transport.exceptional = ExceptionalCompletion::kImpossible;
        operand = *transport.result;
      }
      const auto guard = fixture.Add(ValueGuard{abcd::abc::PoolIndex{0}}, false, {{OperandRole::kGuardValue, operand}});
      fixture.graph.ops[guard.value].normal = fixture.graph.ops[guard.value].before_throw = LanguageEffect::kGuard;
    }
    const auto store = store_cell(slot, value); stores.push_back(store);
    if (declaration) declarations.push_back({{slot}, store});
    if (observed) fixture.Add(ValueInvoke{InvokeReceiver::kUndefined, 2}, true,
        {{OperandRole::kCallee, ValueId{0}}, {OperandRole::kArgument, value}, {OperandRole::kArgument, *read}});
    else fixture.Add(ValueInvoke{InvokeReceiver::kUndefined, 1}, true,
        {{OperandRole::kCallee, ValueId{0}}, {OperandRole::kArgument, value}});
  }
  const auto end = fixture.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, SpecialValue::kUndefined}});
  fixture.graph.ops[end.value].normal = LanguageEffect::kNone;
  fixture.graph.ops[end.value].before_throw = LanguageEffect::kNone;
  fixture.graph.ops[end.value].exceptional = ExceptionalCompletion::kImpossible;
  for (std::uint32_t i = 0; i < fixture.graph.ops.size(); ++i) {
    const auto& op = fixture.graph.ops[i];
    if (op.exceptional != ExceptionalCompletion::kImpossible)
      fixture.graph.exceptional_exits.push_back({{i}, op.origin, op.before_throw, {}});
  }
  const auto plan = fixture.Evaluation(declarations);
  Check(bool(plan.cells));
  for (const auto store : stores) {
    Check(plan.operations[store.value].kind == (declaration ? EvaluationKind::kRoot : EvaluationKind::kInline));
    if (!declaration) Check(plan.assignment_consumers[store.value].has_value());
  }
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(fixture.graph, plan)));
  for (const auto read : reads) {
    Check((plan.operations[read.value].kind == EvaluationKind::kElidedPure) == !observed);
    if (observed) {
      auto forged = plan; forged.operations[read.value] = {EvaluationKind::kElidedPure, {}, {}};
      Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, forged)));
      break;
    }
  }
  auto changed = plan;
  if (declaration) {
    auto wrong_declaration = std::make_shared<CellEvaluation>(*changed.cells);
    wrong_declaration->deferred.front() = allocation;
    changed.cells = std::move(wrong_declaration);
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, changed)));
  } else {
    changed.assignment_values[changed.assignment_consumers[stores.front().value]->value].reset();
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(fixture.graph, changed)));
  }
  if (count == 1 && declaration) {
    const auto build = [&]() {
      return BuildEvaluationPlan(fixture.graph, IncomingCells::kReject, {}, {}, {}, {},
          ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {}, nullptr, declarations);
    };

    Check(std::holds_alternative<EvaluationPlan>(build()));


    Check(std::holds_alternative<EvaluationPlan>(build()));

  }
  return plan.work;
}

int main(int argc,char** argv) {
  for (const auto operation : {GlobalOp::kWriteName, GlobalOp::kWriteVar,
                               GlobalOp::kInitConst, GlobalOp::kInitMutable}) {
    const auto shape = DescribeEvaluation(ValueGlobalWrite{operation, {0}});
    Check(shape && !shape->expression);
    if (operation == GlobalOp::kWriteName) Check(shape->assignment_result == OperandRole::kStoredValue);
    else Check(!shape->assignment_result);
  }
  if(argc==2&&std::string_view(argv[1])=="--phi-sources"){PhiAssignments(true);return 0;}
  if (argc == 2 && std::string_view(argv[1]) == "--ordered-argument-source") {
    MultipleArguments(true, true);
    return 0;
  }
  PhiAssignments();
  ComposedAssignment(false); ComposedAssignment(true);
  for (const bool declaration : {false, true}) {
    std::uint64_t previous = 0;
    for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
      const auto work = CellAssignments(count, declaration);
      if (count >= 201) Check(work <= previous * 3);
      previous = work;
    }
  }
  CellAssignments(1, false, true); CellAssignments(201, false, true);
  std::uint64_t previous=0;
  for (auto n : {1U,200U,201U,400U,800U}) {
    const auto work=Assignments(n);
    if(n>=201) Check(work<=previous*3);
    previous=work;
  }
  previous = 0;
  for (const auto count : {1U, 200U, 201U, 400U}) {
    const auto work = Assignments(count, true);
    if (count >= 201) Check(work <= previous * 3);
    previous = work;
  }
  CompetingAssignmentConsumers();
  previous = 0;
  for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
    const auto work = SharedArguments(count);
    if (count >= 201) Check(work <= previous * 3);
    previous = work;
  }
  MultipleArguments(false); MultipleArguments(true);
  for (const auto padding : {0U, 200U, 201U, 400U}) AssignmentProtection(padding);
  for (const auto copies : {0U, 4U, 200U, 201U, 400U, 800U}) Phased(false, false, copies, true);
  for (const auto copies : {0U, 201U}) Phased(false, false, copies, true, true);
  Phased(true, false, 4, true); Phased(false, true, 4, true);
  ExternalEvent(); Phased(false,false,0); Phased(false,false,4);
  Phased(false,true,0); Phased(true,false,0);
}
