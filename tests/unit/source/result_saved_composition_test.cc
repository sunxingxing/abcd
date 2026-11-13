#include "../../../src/source/phase_composition.h"
#include "../../../src/source/exception_result_stages.h"
#include "../../../src/source/call_plan.h"
#include "../../../src/analysis/phased_value_import.h"
#include "analysis/ssa_fixture.h"
#include "abcd/analysis/arithmetic_semantics.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
enum class Variant { kBase, kCopies, kSplit, kForeign, kOtherHandler };
void Run(abc::ProfileId profile, Variant variant) {
  const auto op = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr std::uint8_t kCallee = 0, kSaved = 1, kFirst = 2, kCopy = 3;
  constexpr std::uint8_t kInitialize = 8, kTarget = 9, kFirstCall = 10, kMake = 11;
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kLDA_V8), kInitialize,
      op(abc::Opcode::kCALLARG0_IMM8), 0, op(abc::Opcode::kSTA_V8), kSaved};
  const auto start = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kTarget,
      op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0, op(abc::Opcode::kSTA_V8), kCallee,
      op(abc::Opcode::kLDA_V8), kFirstCall, op(abc::Opcode::kCALLARG0_IMM8), 0,
      op(abc::Opcode::kSTA_V8), kFirst, op(abc::Opcode::kLDA_V8), kMake,
      op(abc::Opcode::kCALLARG0_IMM8), 0, op(abc::Opcode::kSTA_V8), kSaved});
  auto argument = kSaved;
  if (variant == Variant::kCopies) {
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kSaved, op(abc::Opcode::kSTA_V8), kCopy});
    argument = kCopy;
  }
  if (variant == Variant::kSplit) bytes.insert(bytes.end(), {op(abc::Opcode::kJMP_IMM8), 2});
  if (variant == Variant::kForeign) bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kTarget,
      op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0});
  const auto outer = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kCallee,
      op(abc::Opcode::kCALLTHIS2_IMM8_V8_V8_V8), 0, kTarget, kFirst, argument,
      op(abc::Opcode::kLDA_V8), kSaved, op(abc::Opcode::kRETURN)});
  const auto handler_pc = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), kSaved, op(abc::Opcode::kRETURN)});
  auto body = test::Body(bytes);
  abc::TryRegion region; region.offset = {start};
  region.length = (variant == Variant::kOtherHandler ? outer : handler_pc) - start; region.handler_count = 1;
  abc::CatchHandler handler; handler.offset = {handler_pc}; handler.length = 3;
  body.tries.push_back(region); body.handlers.push_back(handler);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(5, 7, {true, true, false, true}));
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
  const auto plan = std::get<EvaluationPlan>(BuildPhasedEvaluationPlan(graph, {}, IncomingCells::kReject));
  test::Check(std::holds_alternative<CallPlanFailure>(BuildPhasedCallPlan(graph, plan)));
  TreeCheckBudget stage_budget({});
  const auto stages = BuildExceptionResultStages(graph, plan, WorkBlockId{0}, stage_budget);
  TreeCheckBudget budget({}); const auto proposal = PlanResultSavedExpressions(graph, plan, stages, budget);
  const bool accepted = variant != Variant::kForeign && variant != Variant::kOtherHandler;
  test::Check(proposal.roots.size() == (accepted ? 1 : 0));
  TreeCheckBudget verification({}); VerifyResultSavedExpressions(graph, plan, stages, proposal, verification);
  if (!accepted) return;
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
int main() {
  for (auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301})
    for (auto variant : {Variant::kBase, Variant::kCopies, Variant::kSplit, Variant::kForeign, Variant::kOtherHandler})
      Run(profile, variant);
}
