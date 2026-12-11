// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/call_plan.h"
#include "../../../src/source/logical_evaluation.h"
#include "../../../src/source/tree_checks.h"
#include "analysis/ssa_fixture.h"
#include <iostream>
#include "../../../src/analysis/phased_value_import.h"
#include "abcd/analysis/exception_locals.h"
#include "abcd/analysis/value_simplify.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
struct Graph {
  ValueProgram g;
  WorkBlockId block;
  void Block() {
    block = {static_cast<std::uint32_t>(g.blocks.size())};
    g.blocks.push_back({{static_cast<std::uint32_t>(g.ops.size())}, 0,
                       {static_cast<std::uint32_t>(g.edges.size())}, 0});
  }
  EdgeId Edge(WorkBlockId to, FlowEdgeKind kind) {
    EdgeId id{static_cast<std::uint32_t>(g.edges.size())};
    g.edges.push_back({block, to, kind, g.blocks[block.value].edge_count++});
    return id;
  }
  OpId Op(ValueOperation value,
          std::initializer_list<std::pair<OperandRole, ValueOperand>> inputs = {},
          bool result = false, LanguageEffect effect = LanguageEffect::kNone,
          bool throws = false) {
    OpId id{static_cast<std::uint32_t>(g.ops.size())};
    UseId first{static_cast<std::uint32_t>(g.uses.size())};
    for (auto [role, value] : inputs)
      g.uses.push_back({id, role, ReadPurpose::kOperand, value});
    std::optional<ValueId> out;
    if (result) {
      out = ValueId{static_cast<std::uint32_t>(g.values.size())};
      g.values.push_back({OpResult{id}, ValueKinds::Language()});
    }
    g.ops.push_back({value, block, g.blocks[block.value].op_count++, first,
        static_cast<std::uint32_t>(inputs.size()), out, effect,
        throws ? effect : LanguageEffect::kNone,
        throws ? ExceptionalCompletion::kMayThrow : ExceptionalCompletion::kImpossible,
        {id.value}});
    g.origins.push_back({{id.value}, {id.value}, {}});
    if (throws) g.exceptional_exits.push_back({id, {id.value}, effect, {}});
    return id;
  }
  ValueId Result(OpId op) { return *g.ops[op.value].result; }
  ValueOperand Copy(ValueId v, bool copies) {
    return copies ? ValueOperand{Result(Op(ValueCopy{}, {{OperandRole::kInput, v}}, true))}
                  : ValueOperand{v};
  }
  ValueProgram Finish() {
    for (std::uint32_t u = 0; u < g.uses.size(); ++u)
      if (const auto* value = std::get_if<ValueId>(&g.uses[u].operand)) {
        auto& head = g.values[value->value].first_use;
        g.uses[u].next = head;
        if (head) g.uses[head->value].previous = UseId{u};
        head = UseId{u};
      }
    return std::move(g);
  }
};
ValueProgram Build(unsigned count, bool copies = false, bool split = false,
                   bool intervening = false, bool member_reference = true, bool duplicate = false) {
  Graph b;
  b.g.values = {{EntryDefinition{ParameterEntry{0}}, ValueKinds::Language()},
                {EntryDefinition{ParameterEntry{1}}, ValueKinds::Language()}};
  b.Block();
  for (unsigned n = 0; n < count; ++n) {
    const auto member = b.Result(b.Op(ValueNamedRead{{0}}, {{OperandRole::kBase, ValueId{1}}},
        true, LanguageEffect::kHeapRead | LanguageEffect::kUserCode, true));
    const auto condition = b.Result(b.Op(ValueUnary{UnaryOperator::kToBoolean},
        {{OperandRole::kInput, ValueId{0}}}, true));
    b.g.values[condition.value].domain = ValueKinds::Boolean();
    b.Op(ValueBranch{UnaryOperator::kTrueOrNonzeroNumber}, {{OperandRole::kCondition, condition}});
    const auto header = b.block.value;
    const auto arm_blocks = split ? 2U : 1U;
    const WorkBlockId yes{header + 1}, no{header + 1 + arm_blocks}, join{header + 1 + 2 * arm_blocks};
    b.Edge(yes, FlowEdgeKind::kTaken); b.Edge(no, FlowEdgeKind::kFallthrough);
    std::pair<ValueId, EdgeId> arms[2];
    for (unsigned a = 0; a < 2; ++a) {
      b.Block();
      const auto read = b.Result(b.Op(ValueLexicalLoad{{{0}, {static_cast<std::uint16_t>(a)}}}, {}, true,
          LanguageEffect::kLexicalRead | LanguageEffect::kEnvironmentRead));
      const auto input = b.Copy(read, copies);
      if (split) { b.Edge({b.block.value + 1}, FlowEdgeKind::kFallthrough); b.Block(); }
      if (intervening) b.Op(ValueNamedRead{{0}}, {{OperandRole::kBase, ValueId{1}}}, true,
          LanguageEffect::kHeapRead | LanguageEffect::kUserCode, true);
      b.Op(ValueGuard{abc::PoolIndex{1}}, {{OperandRole::kGuardValue, input}}, false, LanguageEffect::kGuard, true);
      if (duplicate)
        b.Op(ValueGuard{abc::PoolIndex{1}}, {{OperandRole::kGuardValue, input}}, false, LanguageEffect::kGuard, true);
      arms[a] = {read, b.Edge(join, FlowEdgeKind::kFallthrough)};
    }
    b.Block();
    const ValueId merged{static_cast<std::uint32_t>(b.g.values.size())};
    b.g.values.push_back({PhiDefinition{join}, ValueKinds::Language()});
    for (auto [value, edge] : arms)
      b.g.uses.push_back({merged, OperandRole::kPhiInput, ReadPurpose::kOperand, value, edge});
    if (member_reference)
      b.Op(ValueInvoke{InvokeReceiver::kExplicit, 1}, {{OperandRole::kCallee, member},
          {OperandRole::kReceiver, ValueId{1}}, {OperandRole::kArgument, merged}}, true,
          LanguageEffect::kUserCode, true);
    else
      b.Op(ValueInvoke{InvokeReceiver::kUndefined, 1}, {{OperandRole::kCallee, member},
          {OperandRole::kArgument, merged}}, true, LanguageEffect::kUserCode, true);
  }
  b.Op(ValueReturn{}, {{OperandRole::kReturnValue, SpecialValue::kUndefined}});
  return b.Finish();
}
EvaluationPlan Plan(const ValueProgram& graph, SemanticBudget budget = {}) {
  auto result = BuildEvaluationPlan(graph, budget, IncomingCells::kConditional);
  if (const auto* e = std::get_if<EvaluationFailure>(&result)) std::cerr << "evaluation " << int(e->kind) << '\n';
  test::Check(std::holds_alternative<EvaluationPlan>(result));
  return std::get<EvaluationPlan>(std::move(result));
}
void Run(unsigned count, bool copies = false) {
  auto graph = Build(count, copies);
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph, graph.revision)));
  const auto plan = Plan(graph);
  test::Check(std::holds_alternative<CallPlan>(BuildCallPlan(graph, plan)));
  auto bad = plan;
  bad.logical_values.clear();
  test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, bad)));
  if (count == 1) for (unsigned i = 0; i < graph.ops.size(); ++i) {
    if (plan.operations[i].kind == EvaluationKind::kCellGuard) {
      bad = plan; bad.operations[i].kind = EvaluationKind::kRoot;
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, bad)));
      bad = plan; bad.operations[i].kind = EvaluationKind::kElidedPure;
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, bad)));
      auto wrong = graph;
      for (auto& exit : wrong.exceptional_exits) if (exit.op == OpId{i})
        exit.handler = ValueHandler{{{0}, {0}, {0}}, {0}};
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(wrong, plan)));
    }
    if (plan.operations[i].kind != EvaluationKind::kPhiInput) continue;
    bad = plan; bad.operations[i].consumer = graph.ops[i].first_use;
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, bad)));
    bad = plan; bad.operations[i].consumer.reset();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, bad)));
  }
  test::Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(graph,
      {SemanticBudget{}.bytes, plan.work}, IncomingCells::kConditional)));
  test::Check(std::get<EvaluationFailure>(BuildEvaluationPlan(graph,
      {SemanticBudget{}.bytes, plan.work - 1}, IncomingCells::kConditional)) == EvaluationError::kWorkLimit);
  std::size_t low = 0, high = SemanticBudget{}.bytes;
  while (low + 1 < high) {
    const auto middle = low + (high - low)/2;
    if (std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(graph, {middle, SemanticBudget{}.work},
        IncomingCells::kConditional))) high = middle; else low = middle;
  }
  test::Check(std::get<EvaluationFailure>(BuildEvaluationPlan(graph, {high - 1, SemanticBudget{}.work},
      IncomingCells::kConditional)) == EvaluationError::kResourceLimit);
  std::cout << count << ' ' << plan.work << ' ' << high << '\n';
}
std::uint64_t Phased(unsigned count, bool copies = false, bool split = false, bool foreign = false) {
  // Large decoded phase graphs exceed the default per-method scratch size;
  // this test allowance measures scaling without changing production limits.
  constexpr SemanticBudget kScaleBudget{256ULL * 1024 * 1024, 100000000};
  constexpr std::uint8_t kCallee = 0, kArgument = 1, kCopy = 2, kObject = 7, kCondition = 8;
  std::vector<std::uint8_t> bytes;
  const auto emit = [&](abc::Opcode op) {
    const auto code = static_cast<std::uint16_t>(op);
    bytes.push_back(static_cast<std::uint8_t>(code));
    if (code > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(code >> 8));
  };
  const auto load = [&](std::uint8_t reg) { emit(abc::Opcode::kLDA_V8); bytes.push_back(reg); };
  const auto save = [&](std::uint8_t reg) { emit(abc::Opcode::kSTA_V8); bytes.push_back(reg); };
  const auto jump = [&](abc::Opcode op) { const auto pc = bytes.size(); emit(op); bytes.push_back(0); return pc; };
  const auto bind = [&](std::size_t pc) { test::Check(bytes.size() - pc < INT8_MAX); bytes[pc+1] = static_cast<std::uint8_t>(bytes.size()-pc); };
  emit(abc::Opcode::kNEWLEXENV_IMM8); bytes.push_back(2);
  for (std::uint8_t slot = 0; slot < 2; ++slot) {
    load(slot ? kCondition : kObject); emit(abc::Opcode::kSTLEXVAR_IMM4_IMM4); bytes.push_back(slot << 4);
  }
  const auto begin = static_cast<std::uint32_t>(bytes.size());
  for (unsigned n = 0; n < count; ++n) {
    load(kObject); emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16); bytes.insert(bytes.end(), {0,0,0}); save(kCallee);
    load(kCondition); const auto no = jump(abc::Opcode::kJEQZ_IMM8);
    const auto arm = [&](std::uint8_t slot) {
      emit(abc::Opcode::kLDLEXVAR_IMM4_IMM4); bytes.push_back(slot << 4); save(kArgument);
      if (copies) { emit(abc::Opcode::kMOV_V8_V8); bytes.insert(bytes.end(), {kCopy,kArgument}); load(kCopy); }
      if (split) { const auto next = jump(abc::Opcode::kJMP_IMM8); bind(next); }
      if (foreign) {
        load(kObject); emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16); bytes.insert(bytes.end(), {0,1,0}); load(kArgument);
      }
      emit(abc::Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16); bytes.insert(bytes.end(), {0,0});
      load(kArgument);
    };
    arm(0); const auto join = jump(abc::Opcode::kJMP_IMM8); bind(no); arm(1); bind(join); save(kArgument);
    load(kCallee); emit(abc::Opcode::kCALLTHIS1_IMM8_V8_V8); bytes.insert(bytes.end(), {0,kObject,kArgument});
  }
  emit(abc::Opcode::kRETURN);
  const auto catch_pc = static_cast<std::uint32_t>(bytes.size()); emit(abc::Opcode::kRETURN);
  auto body = test::Body(bytes);
  abc::TryRegion region; region.offset = {begin}; region.length = catch_pc-begin; region.handler_count = 1;
  abc::CatchHandler handler; handler.offset = {catch_pc}; handler.length = 1;
  body.tries.push_back(region); body.handlers.push_back(handler);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(4,5,{true,true,false,true}));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body,abc::ProfileId::kDynamic1206,frame.registers));
  IdfQuota sq{kDefaultSemanticWork}; const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers,sq));
  std::vector<EntryValueFact> entries;
  for (std::uint32_t i = 0; i < ssa.Values().size(); ++i) {
    const auto& value = ssa.Values()[i];
    const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    if (reg && reg->value >= frame.locals && std::holds_alternative<MethodEntry>(value.origin))
      entries.push_back({{i}, ValueKinds::Language()});
  }
  const auto env = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto local = std::get<ExceptionLocals>(ProveExceptionLocals(flow,env));
  IdfQuota vq{kDefaultSemanticWork};
  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entries,vq,{},PendingExceptionValues::kLanguage,local.loads,{},CallResultValues::kLanguage));
  const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow,ssa,env,values));
  const PhasedValueInput input{flow,ssa,env,values,proof,frame};
  const auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
  const auto build = [&](SemanticBudget budget = {}) { return BuildPhasedEvaluationPlan(graph,budget); };
  const auto built = build(kScaleBudget); test::Check(std::holds_alternative<EvaluationPlan>(built));
  const auto& plan = std::get<EvaluationPlan>(built);
  const auto verified = VerifyPhasedEvaluationPlan(graph, plan, kScaleBudget);
  test::Check(std::holds_alternative<std::uint64_t>(verified));
  test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph,plan,kScaleBudget)) == !foreign);
  if (!foreign) test::Check(plan.phase_selections.size() == count);
  TreeCheckBudget indexing(kScaleBudget);
  const auto indexed = IndexPhiExpressionInputs(graph,*plan.phis,{}, {},indexing,plan.aliases,&plan);
  TreeCheckBudget exact({indexing.Bytes(),indexing.Work()});
  test::Check(IndexPhiExpressionInputs(graph,*plan.phis,{}, {},exact,plan.aliases,&plan) == indexed);
  for (const bool bytes : {false,true}) {
    TreeCheckBudget limited({indexing.Bytes()-(bytes?1:0),indexing.Work()-(bytes?0:1)});
    bool denied = false;
    try { (void)IndexPhiExpressionInputs(graph,*plan.phis,{}, {},limited,plan.aliases,&plan); }
    catch (TreeStructureError error) {
      denied = error == (bytes ? TreeStructureError::kResourceLimit : TreeStructureError::kWorkLimit);
    }
    test::Check(denied);
  }
  if (count == 1 && !foreign) {
    for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
      if (plan.operations[i].kind != EvaluationKind::kCellGuard) continue;
      auto forged = plan; forged.operations[i].kind = EvaluationKind::kElidedPure;
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph,forged)));
      forged = plan;
      auto missing_reads = std::make_shared<CellEvaluation>(*plan.cells);
      missing_reads->initialization.reads.assign(missing_reads->initialization.reads.size(), {});
      forged.cells = std::move(missing_reads);
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph,forged)));
      auto wrong = graph;
      const auto value = std::get<ValueId>(wrong.uses[wrong.ops[i].first_use.value].operand);
      wrong.values[value.value].domain = ValueKinds::Hole();
      test::Check(!IsInitializedCellGuard(wrong,*plan.cells,OpId{i}));
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(wrong,plan)));
    }
  }
  // A successful plan records work across optional attempts. A tighter
  // builder grant can change their order or availability. Check the exact
  // verifier boundary on the original, unchanged plan.
  const auto verified_work = std::get<std::uint64_t>(verified);
  const auto exact_verification = VerifyPhasedEvaluationPlan(graph, plan, {kScaleBudget.bytes, verified_work});
  test::Check(std::get<std::uint64_t>(exact_verification) == verified_work);
  test::Check(std::get<EvaluationFailure>(
      VerifyPhasedEvaluationPlan(graph, plan, {kScaleBudget.bytes, verified_work - 1})) == EvaluationError::kWorkLimit);
  std::cout << "phased " << count << ' ' << plan.work << '\n';
  return plan.work;
}

}
int main() {
  {
    // Projection precedes the full plan census. An incomplete saved-value
    // map must remain diagnosable rather than indexing absent metadata.
    Graph fixture; fixture.Block();
    const auto input = fixture.Op(ValueCopy{}, {{OperandRole::kInput, SpecialValue::kUndefined}}, true);
    const auto copy = fixture.Op(ValueCopy{}, {{OperandRole::kInput, fixture.Result(input)}}, true);
    const auto graph = fixture.Finish();
    EvaluationPlan incomplete; incomplete.flow = EvaluationFlow::kPhased;
    incomplete.operations.resize(graph.ops.size());
    incomplete.phase_transports.resize(graph.ops.size());
    incomplete.phase_transports[copy.value] = graph.ops[copy.value].first_use;
    incomplete.operations[copy.value] = {EvaluationKind::kInline, graph.ops[copy.value].first_use, {}};
    incomplete.saved_selections.push_back(*graph.ops[input.value].result);
    (void)BeforeLogicalFusion(graph, incomplete, copy.value);
  }
  Phased(1); Phased(1,true); Phased(1,true,true); Phased(1,true,true,true);
  std::uint64_t prior = 0;
  for (auto n : {200U,201U,400U,800U}) {
    const auto work = Phased(n); if (prior) test::Check(work < prior*3); prior = work;
  }
  const auto foreign = Build(1, false, false, true);
  test::Check(std::holds_alternative<CallPlanFailure>(BuildCallPlan(foreign, Plan(foreign))));
  const auto duplicate = Build(1, false, false, false, true, true);
  test::Check(std::holds_alternative<CallPlan>(BuildCallPlan(duplicate, Plan(duplicate))));
  const auto value_call = Build(1, false, false, false, false);
  const auto value_plan = Plan(value_call);
  TreeCheckBudget scratch({});
  const auto base = IndexPhiExpressionInputs(value_call, *value_plan.phis, {}, {}, scratch, value_plan.aliases);
  const auto proved = IndexPhiExpressionInputs(value_call, *value_plan.phis, {}, {}, scratch, value_plan.aliases, &value_plan);
  auto unproved = value_plan;
  auto missing_reads = std::make_shared<CellEvaluation>(*value_plan.cells);
  missing_reads->initialization.reads.assign(missing_reads->initialization.reads.size(), {});
  unproved.cells = std::move(missing_reads);
  const auto revoked = IndexPhiExpressionInputs(value_call, *unproved.phis, {}, {}, scratch, unproved.aliases, &unproved);
  unsigned captured = 0;
  for (unsigned i = 0; i < value_call.ops.size(); ++i) {
    if (!std::holds_alternative<ValueLexicalLoad>(value_call.ops[i].operation)) continue;
    test::Check(!base[i] && proved[i] && !revoked[i]);
    ++captured;
  }
  test::Check(captured == 2);
  test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(value_call, unproved)));
  auto split = Build(1, true, true);
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(split, split.revision)));
  const auto split_plan = Plan(split);
  for (unsigned i = 0; i < split.ops.size(); ++i)
    if (std::holds_alternative<ValueLexicalLoad>(split.ops[i].operation))
      test::Check(split_plan.operations[i].kind == EvaluationKind::kPhiInput);
  Run(1); Run(1, true); for (auto n : {200U, 201U, 400U, 800U}) Run(n); }
