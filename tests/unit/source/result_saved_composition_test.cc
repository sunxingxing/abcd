// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/source_variables.h"
#include "../../../src/source/family_print.h"
#include <sstream>
#include <string_view>
#include "../../../src/source/exception_tree.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/phase_composition.h"
#include "../../../src/source/exception_result_stages.h"
#include "../../../src/source/call_plan.h"
#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/analysis/phased_availability_scope.h"
#include "analysis/ssa_fixture.h"
#include "abcd/analysis/arithmetic_semantics.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
enum class Variant { kBase, kCopies, kSplit, kUndefined, kCatchRead, kForeign, kOtherHandler, kPostfix, kSplitPostfix };
void CheckPostfixStages(const ValueProgram& graph, const EvaluationPlan& plan, UnaryOperator operation) {
  test::Check(plan.result_saved.has_value());
  const auto increment = std::find_if(graph.ops.begin(), graph.ops.end(), [&](const auto& op) {
    const auto* unary = std::get_if<ValueUnary>(&op.operation);
    return unary && unary->op == operation;
  });
  test::Check(increment != graph.ops.end());
  const OpId update{static_cast<std::uint32_t>(increment - graph.ops.begin())};
  const auto conversion = PostfixSource(graph, plan, update);
  test::Check(conversion && graph.ops[conversion->value].result && increment->result);
  test::Check(plan.operations[update.value].kind == EvaluationKind::kPostfixUpdate);

  TreeCheckBudget budget({});
  const auto& stages = plan.result_saved->stages;
  const auto saved = std::find_if(stages.writes.begin(), stages.writes.end(),
      [&](const auto& write) { return write.producer == update; });
  test::Check(saved != stages.writes.end() && saved->value == increment->result);
  const auto& proposal = plan.result_saved->composition;
  test::Check(proposal.roots.size() == 1);
  test::Check(std::ranges::any_of(proposal.operands, [&](const auto& operand) {
    return operand.producer == *conversion && operand.placement.kind == EvaluationKind::kInline;
  }));
  (void)VerifyResultSavedEvaluation(graph, plan, budget);
  const auto call = proposal.roots.front();
  const auto member = MemberProperty(graph, plan, call);
  test::Check(member && MemberReferenceInline(graph, plan, call, *member));

  // A successful conversion produces the old operand. That operand cannot
  // supply the catch save after the increment/decrement committed.
  auto stale = stages;
  auto& write = stale.writes[saved - stages.writes.begin()];
  write.producer = conversion;
  write.value = *graph.ops[conversion->value].result;
  write.commit = *std::get<OpResult>(graph.values[write.value.value].origin).commit;
  bool rejected = false;
  try {
    TreeCheckBudget check({});
    VerifyExceptionResultStages(graph, plan, WorkBlockId{0}, stale, check);
  } catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
  test::Check(rejected);
}
void Print(const ExceptionFunctionDraft& draft, const TreeFlow& flow, std::ostream& output) {
  const auto family = std::get<ConstructedFamily>(BuildFunctionFamily({{draft.tree, flow, {}}}, draft.tree.owner));
  std::ostringstream printed;
  test::Check(std::holds_alternative<PrintedFamilyDraft>(PrintFamilyDraft(family, printed)));
  output << printed.str() << ",\n";
}
void Run(abc::ProfileId profile, Variant variant, std::ostream* output) {
  const auto op = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr std::uint8_t kCallee = 0, kSaved = 1, kFirst = 2, kCopy = 3;
  constexpr std::uint8_t kInitialize = 8, kTarget = 9, kFirstCall = 10, kMake = 11;
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kLDA_V8), kInitialize,
      op(abc::Opcode::kCALLARG0_IMM8), 0, op(abc::Opcode::kSTA_V8), kSaved};
  if (variant == Variant::kUndefined || variant == Variant::kCatchRead)
    bytes = {op(abc::Opcode::kLDUNDEFINED), op(abc::Opcode::kSTA_V8), kSaved};
  const auto start = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kTarget,
      op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0, op(abc::Opcode::kSTA_V8), kCallee});
  const bool postfix = variant == Variant::kPostfix || variant == Variant::kSplitPostfix;
  if (postfix) {
    const auto arithmetic = variant == Variant::kPostfix ? abc::Opcode::kINC_IMM8 : abc::Opcode::kDEC_IMM8;
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kMake, op(abc::Opcode::kTONUMERIC_IMM8), 0,
        op(abc::Opcode::kSTA_V8), kFirst, op(arithmetic), 0, op(abc::Opcode::kSTA_V8), kSaved});
  } else bytes.insert(bytes.end(), {
      op(abc::Opcode::kLDA_V8), kFirstCall, op(abc::Opcode::kCALLARG0_IMM8), 0,
      op(abc::Opcode::kSTA_V8), kFirst, op(abc::Opcode::kLDA_V8), kMake,
      op(abc::Opcode::kCALLARG0_IMM8), 0, op(abc::Opcode::kSTA_V8), kSaved});
  auto argument = postfix ? kFirstCall : kSaved;
  if (variant == Variant::kCopies) {
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kSaved, op(abc::Opcode::kSTA_V8), kCopy});
    argument = kCopy;
  }
  if (variant == Variant::kSplit || variant == Variant::kSplitPostfix)
    bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM8), 2});
  if (variant == Variant::kForeign) bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kTarget,
      op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
  const auto outer = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kCallee,
      op(abc::Opcode::kCALLTHIS2_IMM8_V8_V8_V8), 0, kTarget, kFirst, argument,
      op(abc::Opcode::kLDA_V8), kSaved, op(abc::Opcode::kRETURN)});
  const auto handler_pc = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kSaved, op(abc::Opcode::kRETURN)});
  if (variant == Variant::kCatchRead) {
    bytes.resize(handler_pc);
    constexpr std::uint8_t kCaught = 4, kRead = 12;
    bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), kCaught, op(abc::Opcode::kLDA_V8), kRead,
        op(abc::Opcode::kCALLARGS2_IMM8_V8_V8), 0, kCaught, kSaved, op(abc::Opcode::kRETURN)});
  }
  auto body = test::Body(bytes);
  abc::TryRegion region; region.offset = {start};
  region.length = (variant == Variant::kOtherHandler ? outer : handler_pc) - start; region.handler_count = 1;
  abc::CatchHandler handler; handler.offset = {handler_pc}; handler.length = static_cast<std::uint32_t>(bytes.size()) - handler_pc;
  body.tries.push_back(region); body.handlers.push_back(handler);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(5, variant == Variant::kCatchRead ? 8 : 7, {true, true, false, true}));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, profile, frame.registers));
  IdfQuota ssa_work{kDefaultSemanticWork};
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers, ssa_work));
  std::vector<EntryValueFact> entries;
  for (std::size_t i = 0; i < ssa.Values().size(); ++i) {
    const auto& value = ssa.Values()[i]; const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    if (reg && reg->value >= frame.locals && std::holds_alternative<MethodEntry>(value.origin))
      entries.push_back({{static_cast<std::uint32_t>(i)}, ValueKinds::Language()});
  }
  const auto env = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  IdfQuota value_work{kDefaultSemanticWork};
  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, entries,
      value_work, {}, PendingExceptionValues::kLanguage, {}, {}, CallResultValues::kLanguage,
      FrameReceiver::kUnknown, ArithmeticSemantics::kSourceNumeric));
  const auto inputs = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, env, values));
  const PhasedValueInput input{flow, ssa, env, values, inputs, frame};
  const auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
  auto plan = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph, {}, IncomingCells::kReject));
  if (postfix) {
    CheckPostfixStages(graph, plan, variant == Variant::kPostfix ? UnaryOperator::kIncrement : UnaryOperator::kDecrement);
    const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
    const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
    const ExceptionTreeInput context{body, input, regions, control};
    std::vector<ExpressionConstant> constants(graph.ops.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i)
      if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation)) constants[i] = NameId{0};
    FunctionSyntax syntax{}; syntax.callable = CallableKind::kFunction;
    syntax.strictness = Strictness::kStrict; syntax.names = {u"field"}; syntax.parameters.resize(frame.parameters);
    const auto generated = BuildExceptionFunctionDraft(graph, context, plan, syntax, {constants, 1});
    if (const auto* failure = std::get_if<FunctionTreeFailure>(&generated)) {
      std::cerr << "postfix draft " << unsigned(failure->kind) << " cause " << failure->cause.index();
      if (const auto* expression = std::get_if<ExpressionFailure>(&failure->cause))
        std::cerr << " expression " << unsigned(expression->kind) << " cause " << expression->cause.index();
      if (const auto* semantic = std::get_if<TreeSemanticFailure>(&failure->cause))
        std::cerr << " semantic " << unsigned(semantic->kind) << " op "
                  << (semantic->location.operation ? int(semantic->location.operation->value) : -1);
      std::cerr << std::endl;
    }
    test::Check(std::holds_alternative<ExceptionFunctionDraft>(generated));
    const auto& draft = std::get<ExceptionFunctionDraft>(generated);
    const auto flow = std::get<TreeFlow>(VerifyExceptionTreeFlow(graph, context, plan, draft.tree));
    test::Check(flow.postfix_values.size() == 1);
    const auto& site = flow.postfix_values.front();
    const auto reject = [&](ExprId expression, SymbolId symbol) {
      auto changed = draft.tree;
      std::get<SymbolExpr>(changed.expressions[expression.value].expression).symbol = symbol;
      test::Check(std::holds_alternative<TreeFlowError>(VerifyExceptionTreeFlow(graph, context, plan, changed)));
    };
    const auto read_new = *flow.expressions[site.update.value];
    const auto scratch = std::get<SymbolExpr>(draft.tree.expressions[read_new.value].expression).symbol;
    reject(site.read, scratch);
    reject(read_new, site.binding);
    if (output) Print(draft, flow, *output);
    return;
  }
  const bool expected_saved = variant != Variant::kForeign && variant != Variant::kOtherHandler;
  test::Check(plan.result_saved.has_value() == expected_saved);
  if (expected_saved) {
    test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph, plan)));
    plan.operations = std::move(plan.result_saved->original); plan.result_saved.reset();
  }
  test::Check(std::holds_alternative<CallPlanFailure>(BuildPhasedCallPlan(graph, plan)));
  TreeCheckBudget stage_budget({});
  const auto stages = BuildExceptionResultStages(graph, plan, WorkBlockId{0}, stage_budget);
  TreeCheckBudget budget({}); const auto proposal = PlanResultSavedExpressions(graph, plan, stages, budget);
  const bool accepted = variant != Variant::kForeign && variant != Variant::kOtherHandler;
  test::Check(proposal.roots.size() == (accepted ? 1 : 0));
  TreeCheckBudget verification({}); VerifyResultSavedExpressions(graph, plan, stages, proposal, verification);
  {
    const PhasedAvailabilityScope availability(graph, {});
    test::Check(PhasedAvailabilityScope::Verified(graph));
    TreeCheckBudget shared_budget({}), shared_verification({});
    const auto shared = PlanResultSavedExpressions(graph, plan, stages, shared_budget);
    VerifyResultSavedExpressions(graph, plan, stages, shared, shared_verification);
    test::Check(shared.roots == proposal.roots && shared.operands.size() == proposal.operands.size());
    for (std::size_t i = 0; i < shared.operands.size(); ++i) {
      test::Check(shared.operands[i].producer == proposal.operands[i].producer &&
          shared.operands[i].placement == proposal.operands[i].placement);
    }
    test::Check(shared_budget.Work() < budget.Work() &&
        shared_verification.Work() < verification.Work());
  }
  if (!accepted) return;
  auto projected = plan;
  TreeCheckBudget application({}); ApplyResultSavedExpressions(graph, projected, stages, proposal, application);
  TreeCheckBudget borrowed_budget({}), separate_budget({});
  const auto borrowed = IndexExceptionResultStages(
      graph, projected, WorkBlockId{0}, projected.result_saved->stages, borrowed_budget);
  const auto separate = IndexExceptionResultStages(
      graph, projected, WorkBlockId{0}, stages, separate_budget);
  test::Check(borrowed.copies == separate.copies && borrowed.saved_slots == separate.saved_slots);
  test::Check(borrowed_budget.Work() < separate_budget.Work());
  const auto evaluation_check = VerifyPhasedEvaluationPlan(graph, projected);
  if (const auto* failure = std::get_if<EvaluationFailure>(&evaluation_check))
    std::cerr << "projected evaluation " << unsigned(failure->kind) << std::endl;
  test::Check(std::holds_alternative<std::uint64_t>(evaluation_check));
  test::Check(std::holds_alternative<CallPlan>(BuildPhasedCallPlan(graph, projected)));
  const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
  const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
  ExceptionTreeInput context{body, input, regions, control};
  context.result_stages.emplace(ResultStageTreeInput{projected.result_saved->stages, WorkBlockId{0}});
  std::vector<ExpressionConstant> constants(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i)
    if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation)) constants[i] = NameId{0};
  FunctionSyntax syntax{}; syntax.callable = CallableKind::kFunction;
  syntax.strictness = Strictness::kStrict; syntax.names = {u"field"}; syntax.parameters.resize(frame.parameters);
  auto generated = BuildExceptionFunctionDraft(graph, context, projected, syntax, {constants, 1});
  if (const auto* failure = std::get_if<FunctionTreeFailure>(&generated))
    {std::cerr << "draft " << unsigned(failure->kind) << " cause " << failure->cause.index();
     if(const auto* semantic=std::get_if<TreeSemanticFailure>(&failure->cause))
       std::cerr << " semantic " << unsigned(semantic->kind) << " op " << (semantic->location.operation ? int(semantic->location.operation->value) : -1) << " expr " << (semantic->location.expression ? int(semantic->location.expression->value) : -1);
     std::cerr << std::endl;}
  test::Check(std::holds_alternative<ExceptionFunctionDraft>(generated));
  const auto& draft = std::get<ExceptionFunctionDraft>(generated);
  test::Check(std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(
      graph, context, projected, draft.tree, {constants, 1})));
  auto untracked = projected;
  untracked.operations[proposal.operands.back().producer.value] = plan.operations[proposal.operands.back().producer.value];
  test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, untracked)));
  auto incomplete = projected;
  incomplete.result_saved->composition.operands.pop_back();
  test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, incomplete)));
  auto normal = projected; normal.flow = EvaluationFlow::kNormal;
  test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, normal)));
  auto missing = stages;
  missing.writes.clear();
  for (auto& slot : missing.slots) if (slot == ExceptionResultStageStatus::kProven) slot = ExceptionResultStageStatus::kUnproven;
  auto wrong_context = context;
  wrong_context.result_stages.emplace(ResultStageTreeInput{missing, WorkBlockId{0}});
  test::Check(std::holds_alternative<TreeFlowError>(VerifyExceptionTreeFlow(graph, wrong_context, projected, draft.tree)));
  auto absent_context = context; absent_context.result_stages.reset();
  test::Check(std::holds_alternative<TreeFlow>(VerifyExceptionTreeFlow(graph, absent_context, projected, draft.tree)));
  const auto fresh = VerifyExceptionTreeFlow(graph, context, projected, draft.tree);
  test::Check(std::holds_alternative<TreeFlow>(fresh));
  const auto& fresh_flow = std::get<TreeFlow>(fresh);
  for (const auto& operand : proposal.operands) if (operand.placement.kind == EvaluationKind::kPredicateSnapshot) {
    test::Check(fresh_flow.snapshots[operand.producer.value].has_value());
    const auto symbol = *fresh_flow.snapshots[operand.producer.value];
    auto changed = draft.tree; bool found = false;
    for (auto& node : changed.expressions) if (auto* assignment = std::get_if<AssignmentExpr>(&node.expression)) {
      if (const auto* target = std::get_if<SymbolTarget>(&assignment->target); target && target->symbol == symbol) {
        assignment->target = SymbolTarget{changed.parameters[0].symbol}; found = true; break;
      }
    }
    test::Check(found && std::holds_alternative<TreeFlowError>(VerifyExceptionTreeFlow(graph, context, projected, changed)));
  }
  const auto variables = PrepareSourceVariables(draft.tree, {}, fresh_flow.original.get());
  if(const auto* error=std::get_if<TreeStructureError>(&variables))std::cerr << "variables " << unsigned(*error) << std::endl;
  test::Check(std::holds_alternative<SourceVariables>(variables));
  if (output && variant != Variant::kUndefined && variant != Variant::kCatchRead) Print(draft, fresh_flow, *output);
  std::size_t saved = 0;
  for (const auto& operand : proposal.operands) saved += operand.placement.kind == EvaluationKind::kPredicateSnapshot;
  test::Check(saved == 1 && proposal.operands.size() == 3);
  TreeCheckBudget exact({budget.Bytes(), budget.Work()});
  (void)PlanResultSavedExpressions(graph, plan, stages, exact);
  TreeCheckBudget exact_verify({verification.Bytes(), verification.Work()});
  VerifyResultSavedExpressions(graph, plan, stages, proposal, exact_verify);
  for (bool verify : {false, true}) for (bool work : {false, true}) {
    const auto& cost = verify ? verification : budget; bool refused = false;
    try {
      TreeCheckBudget short_budget({cost.Bytes() - !work, cost.Work() - work});
      if (verify) VerifyResultSavedExpressions(graph, plan, stages, proposal, short_budget);
      else (void)PlanResultSavedExpressions(graph, plan, stages, short_budget);
    } catch (TreeStructureError error) {
      refused = error == (work ? TreeStructureError::kWorkLimit : TreeStructureError::kResourceLimit);
    } catch (EvaluationError error) {
      refused = error == (work ? EvaluationError::kWorkLimit : EvaluationError::kResourceLimit);
    }
    test::Check(refused);
  }
  const auto reject = [&](ResultSavedComposition mutant) {
    bool refused = false;
    try { TreeCheckBudget check({}); VerifyResultSavedExpressions(graph, plan, stages, mutant, check); }
    catch (EvaluationError) { refused = true; }
    test::Check(refused);
  };
  auto reordered = proposal;
  std::reverse(reordered.operands.begin(), reordered.operands.end());
  TreeCheckBudget reordered_budget({});
  VerifyResultSavedExpressions(graph, plan, stages, reordered, reordered_budget);
  auto mutant = proposal; mutant.roots.clear(); reject(mutant);
  mutant = proposal; mutant.operands.push_back(mutant.operands.back()); reject(mutant);
  mutant = proposal;
  for (auto& operand : mutant.operands) if (operand.placement.kind == EvaluationKind::kPredicateSnapshot) {
    operand.placement.kind = EvaluationKind::kInline; operand.placement.temporary.reset();
  }
  reject(mutant);
  mutant = proposal; mutant.operands.pop_back(); reject(mutant);
}
}
int main(int argc, char** argv) {
  const bool emit = argc == 2 && std::string_view(argv[1]) == "--emit";
  const bool emit_postfix = argc == 2 && std::string_view(argv[1]) == "--emit-postfix";
  test::Check(argc == 1 || emit || emit_postfix);
  if (emit || emit_postfix) std::cout << "export default [\n";
  for (auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
    if (!emit_postfix) for (auto variant : {Variant::kBase, Variant::kCopies, Variant::kSplit, Variant::kUndefined, Variant::kCatchRead, Variant::kForeign, Variant::kOtherHandler})
      Run(profile, variant, emit ? &std::cout : nullptr);
    if (!emit) for (auto variant : {Variant::kPostfix, Variant::kSplitPostfix})
      Run(profile, variant, emit_postfix ? &std::cout : nullptr);
  }
  if (emit || emit_postfix) std::cout << "];\n";
}
