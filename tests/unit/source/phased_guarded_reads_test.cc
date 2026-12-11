// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/evaluation_plan.h"
#include "../../../src/source/exception_tree.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/phase_composition.h"
#include "analysis/guarded_fixture.h"
#include "source/action_regions.h"
#include "abcd/source/tree_printer.h"
#include <iostream>
#include <sstream>

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
auto Run(std::size_t count, bool copies = false, bool split = false, bool reordered = false) {
  return test::WithGuardedGraph(count, copies, split, false, [&](auto& graph, const auto& body, const auto& input) {
    const auto raw = std::get<GuardedReads>(ProveGuardedReads(graph));
    test::Check(raw.reads.size() == count);
    const auto build = [&](SemanticBudget budget = {}) {
      return BuildPhasedEvaluationPlan(graph, budget, IncomingCells::kConditional, {}, {}, {}, {}, ClosureWrites::kLanguage, {}, raw.reads);
    };
    const auto built = build(); test::Check(std::holds_alternative<EvaluationPlan>(built));
    const auto& plan = std::get<EvaluationPlan>(built);
    test::Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, plan)));
    const auto& pair = raw.reads.front();
    test::Check(plan.operations[pair.read.value].kind == EvaluationKind::kRoot &&
        plan.operations[pair.guard.value].kind == EvaluationKind::kGuardedCellRead);
    auto changed = plan; changed.operations[pair.guard.value].kind = EvaluationKind::kCellGuard;
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, changed)));
    changed = plan; changed.guarded_reads.front().value.value++;
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, changed)));
    changed = plan; changed.guarded_reads.front().success = graph.ops[pair.read.value].block;
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, changed)));
    changed = plan; changed.guarded_peers[pair.guard.value].reset();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, changed)));
    changed = plan; changed.operations[pair.read.value] = {EvaluationKind::kInline, graph.ops[pair.guard.value].first_use, {}};
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, changed)));
    auto wrong = graph;
    for (auto& exit : wrong.exceptional_exits) if (exit.op == pair.guard) exit.handler.reset();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(wrong, plan)));
    const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
    const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
    const ExceptionTreeInput exceptions{body, input, regions, control};
    FunctionSyntax syntax{}; syntax.owner = {2}; syntax.callable = CallableKind::kFunction;
    syntax.strictness = Strictness::kStrict; syntax.names = {u"capture"};
    test::Check(plan.cells && plan.cells->cells.cells.size() == 1);
    syntax.captures.push_back({CellId{0}, {{1}, {0}}, {0}});
    std::vector<ExpressionConstant> constants(graph.ops.size());
    const auto result = BuildExceptionFunctionDraft(graph, exceptions, plan, syntax, {constants, 1});
    test::Check(std::holds_alternative<ExceptionFunctionDraft>(result));
    const auto& draft = std::get<ExceptionFunctionDraft>(result);
    test::Check(draft.flow && draft.flow->original && draft.flow->original->action_regions.size() == count);
    test::Check(std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(graph, exceptions, plan, draft.tree, {constants, 1})));
    test::CheckActionRegions(draft.tree, *draft.flow->original);
    if (count == 1) {
      auto tree = draft.tree;
      const auto expr = *draft.flow->expressions[pair.read.value];
      tree.expressions[expr.value].expression = TreeLiteral{UndefinedLiteral{}};
      test::Check(std::holds_alternative<TreeSemanticError>(VerifyExceptionTreeSemantics(graph, exceptions, plan, tree, {constants, 1})));
      // No independent root can silently turn into a composed operand.
      changed = plan; changed.phase_compositions.push_back(pair.read);
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, changed)));
    }
    // Actual returned work admits the pass; one fewer unit refuses. Byte
    // boundary is found by a slow test-only oracle, never production retries.
    test::Check(std::holds_alternative<EvaluationPlan>(build({SemanticBudget{}.bytes, plan.work})));
    test::Check(std::get<EvaluationFailure>(build({SemanticBudget{}.bytes, plan.work - 1})) == EvaluationError::kWorkLimit);
    std::size_t low = 0, high = SemanticBudget{}.bytes;
    while (low + 1 < high) {
      const auto mid = low + (high - low) / 2;
      if (std::holds_alternative<EvaluationPlan>(build({mid, SemanticBudget{}.work}))) high = mid;
      else low = mid;
    }
    test::Check(std::holds_alternative<EvaluationPlan>(build({high, SemanticBudget{}.work})));
    test::Check(std::get<EvaluationFailure>(build({high - 1, SemanticBudget{}.work})) == EvaluationError::kResourceLimit);
    return std::pair{plan.work, high};
  }, reordered);
}

enum class LiteralUse { kProperty, kElement, kSpread };

void GuardedLiteral(LiteralUse use, bool transport, bool print) {
  std::vector<std::uint8_t> bytes;
  const auto op = [&](abc::Opcode opcode, std::initializer_list<std::uint8_t> operands = {}) {
    const auto wire = static_cast<std::uint16_t>(opcode);
    bytes.push_back(static_cast<std::uint8_t>(wire));
    if (wire > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(wire >> 8));
    bytes.insert(bytes.end(), operands);
  };
  if (use == LiteralUse::kProperty) op(abc::Opcode::kCREATEEMPTYOBJECT);
  else op(abc::Opcode::kCREATEEMPTYARRAY_IMM8, {0});
  op(abc::Opcode::kSTA_V8, {0});
  if (use == LiteralUse::kSpread) {
    op(abc::Opcode::kLDAI_IMM32, {0,0,0,0});
    op(abc::Opcode::kSTA_V8, {1});
  }
  op(abc::Opcode::kLDLEXVAR_IMM4_IMM4, {0});
  if (transport) {
    op(abc::Opcode::kSTA_V8, {2});
    op(abc::Opcode::kLDA_V8, {2});
  }
  op(abc::Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16, {0,0});
  switch (use) {
    case LiteralUse::kProperty: op(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8, {0,0,0,0}); break;
    case LiteralUse::kElement: op(abc::Opcode::kSTOWNBYINDEX_IMM8_V8_IMM16, {0,0,0,0}); break;
    case LiteralUse::kSpread: op(abc::Opcode::kSTARRAYSPREAD_V8_V8, {0,1}); break;
  }
  op(abc::Opcode::kLDA_V8, {0});
  op(abc::Opcode::kRETURN);
  const auto handler = static_cast<std::uint32_t>(bytes.size());
  op(abc::Opcode::kRETURN);
  auto body = test::Body(bytes);
  abc::TryRegion region; region.length = handler; region.handler_count = 1;
  abc::CatchHandler caught; caught.offset = {handler}; caught.length = 1;
  body.tries.push_back(region); body.handlers.push_back(caught);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(3, 0, {}));
  const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, abc::ProfileId::kDynamic1301, frame.registers));
  IdfQuota quota{kDefaultSemanticWork};
  const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers, quota));
  const auto environments = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto captures = std::get<ExceptionCaptures>(PlanExceptionCaptures(flow, environments));
  IdfQuota value_work{kDefaultSemanticWork};
  const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, {}, value_work, {},
      PendingExceptionValues::kLanguage, captures.loads, {}, CallResultValues::kLanguage));
  const auto proof = std::get<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, environments, values));
  const PhasedValueInput input{flow, ssa, environments, values, proof, frame};
  const auto graph = std::get<ValueProgram>(ImportPhasedValues(input));
  const auto raw = std::get<GuardedReads>(ProveGuardedReads(graph));
  test::Check(raw.reads.size() == 1);
  const auto pair = raw.reads.front();
  std::vector<ExpressionConstant> constants(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (std::holds_alternative<ValueOwnWrite>(graph.ops[i].operation)) constants[i] = NameId{1};
    if (std::holds_alternative<ValueIndexedWrite>(graph.ops[i].operation)) constants[i] = NameId{2};
  }
  FunctionSyntax syntax{};
  syntax.owner = {2}; syntax.callable = CallableKind::kFunction;
  syntax.strictness = Strictness::kStrict; syntax.identity.contract = kSourceContract;
  syntax.names = {u"capture",u"field",u"0"};
  syntax.captures.push_back({CellId{0}, {{1}, {0}}, {0}});
  const ExpressionConstants resolved{constants, syntax.names.size()};
  const auto built = BuildPhasedEvaluationPlan(graph, {}, IncomingCells::kConditional, {}, {}, {}, {},
      ClosureWrites::kLanguage, {kSourceContract,resolved,syntax.names}, raw.reads);
  if (const auto* error = std::get_if<EvaluationFailure>(&built)) {
    std::cerr << "literal " << static_cast<unsigned>(use) << " transport " << transport
              << " evaluation " << static_cast<unsigned>(error->kind) << '\n';
  }
  test::Check(std::holds_alternative<EvaluationPlan>(built));
  const auto& plan = std::get<EvaluationPlan>(built);
  test::Check(plan.operations[pair.read.value].kind == EvaluationKind::kNestedLiteral);
  test::Check(plan.operations[pair.guard.value].kind == EvaluationKind::kGuardedCellRead);
  auto forged = plan;
  forged.operations[pair.read.value].consumer = graph.ops[pair.guard.value].first_use;
  test::Check(std::holds_alternative<EvaluationFailure>(VerifyPhasedEvaluationPlan(graph, forged)));
  const auto regions = std::get<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
  const auto control = std::get<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
  const ExceptionTreeInput exceptions{body, input, regions, control};
  const auto drafted = BuildExceptionFunctionDraft(graph, exceptions, plan, syntax, resolved);
  if (const auto* error = std::get_if<FunctionTreeFailure>(&drafted)) {
    std::cerr << "literal " << static_cast<unsigned>(use) << " transport " << transport
              << " tree " << static_cast<unsigned>(error->kind) << '\n';
    if (const auto* cause = std::get_if<TreeSemanticFailure>(&error->cause))
      if (const auto* flow = std::get_if<TreeFlowError>(&cause->cause))
        std::cerr << "flow " << static_cast<unsigned>(*flow) << '\n';
  }
  test::Check(std::holds_alternative<ExceptionFunctionDraft>(drafted));
  const auto& draft = std::get<ExceptionFunctionDraft>(drafted);
  test::Check(draft.flow && draft.flow->original && draft.flow->original->action_regions.size() == 1);
  test::Check(draft.flow->expressions[pair.read.value] == draft.flow->expressions[pair.guard.value]);
  test::CheckActionRegions(draft.tree, *draft.flow->original);
  auto changed = draft.tree;
  changed.expressions[draft.flow->expressions[pair.read.value]->value].expression = TreeLiteral{UndefinedLiteral{}};
  test::Check(std::holds_alternative<TreeSemanticError>(VerifyExceptionTreeSemantics(graph, exceptions, plan, changed, resolved)));
  if (print) {
    std::ostringstream source;
    test::Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(draft.tree, source)));
    std::cout << source.str() << "\n";
  }
}
enum class GuardedSnapshotCase { kOriginal, kCopy, kSplit, kLateInput };
void GuardedSnapshot(GuardedSnapshotCase variant) {
  std::vector<std::uint8_t> bytes;
  const auto op = [&](abc::Opcode opcode, std::initializer_list<std::uint8_t> operands = {}) {
    const auto wire = static_cast<std::uint16_t>(opcode);
    bytes.push_back(static_cast<std::uint8_t>(wire));
    if (wire > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(wire >> 8));
    bytes.insert(bytes.end(), operands);
  };
  constexpr std::uint8_t observed = 0, value = 1;
  // The conditional establishes one language-value phi before the protected
  // region. The handler later observes the transport, not the lexical value.
  op(abc::Opcode::kLDFALSE); op(abc::Opcode::kSTA_V8, {value});
  op(abc::Opcode::kLDGLOBAL);
  const auto branch = bytes.size(); op(abc::Opcode::kJEQZ_IMM8, {0});
  op(abc::Opcode::kLDTRUE); op(abc::Opcode::kSTA_V8, {value});
  bytes[branch + 1] = static_cast<std::uint8_t>(bytes.size() - branch);
  op(abc::Opcode::kMOV_V8_V8, {observed, value});
  const auto from = static_cast<std::uint32_t>(bytes.size());
  op(abc::Opcode::kLDLEXVAR_IMM4_IMM4, {0});
  if (variant == GuardedSnapshotCase::kSplit) op(abc::Opcode::kJMP_IMM8, {2});
  if (variant == GuardedSnapshotCase::kLateInput) {
    // The guard still consumes the same lexical load. The handler's new
    // value is created after that load, so reading the earlier phi is wrong.
    op(abc::Opcode::kSTA_V8, {2});
    op(abc::Opcode::kLDTRUE);
    op(abc::Opcode::kSTA_V8, {value});
    op(abc::Opcode::kLDA_V8, {2});
  }
  if (variant != GuardedSnapshotCase::kOriginal)
    op(abc::Opcode::kMOV_V8_V8, {observed, value});
  op(abc::Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16, {0,0});
  op(abc::Opcode::kLDFALSE); op(abc::Opcode::kSTA_V8, {observed});
  op(abc::Opcode::kLDGLOBAL);
  op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16, {0,0,0});
  op(abc::Opcode::kRETURN);
  const auto handler = static_cast<std::uint32_t>(bytes.size());
  op(abc::Opcode::kLDA_V8, {observed}); op(abc::Opcode::kRETURN);
  auto body = test::Body(bytes);
  abc::TryRegion region; region.offset = {from}; region.length = handler - from; region.handler_count = 1;
  abc::CatchHandler caught; caught.offset = {handler}; caught.length = 3;
  body.tries.push_back(region); body.handlers.push_back(caught);
  test::WithCapturedExceptionGraph(body, 3, [&](const auto& graph, const auto&, const auto&) {
    const auto checked = std::get<GuardedReads>(ProveGuardedReads(graph));
    test::Check(checked.reads.size() == 1);
    const auto& pair = checked.reads.front();
    auto evaluated = BuildPhasedEvaluationPlan(graph, {}, IncomingCells::kConditional,
        {}, {}, {}, {}, ClosureWrites::kLanguage, {}, checked.reads);
    test::Check(std::holds_alternative<EvaluationPlan>(evaluated));
    auto& plan = std::get<EvaluationPlan>(evaluated);
    plan.phase_prefix_domain = PhasePrefixDomain::kSelection;
    plan.exception_stage_domain = ExceptionStageDomain::kUniform;
    TreeCheckBudget budget({});
    try {
      plan.exception_emission = BuildExceptionCopyEmission(graph, plan, budget);
      test::Check(variant != GuardedSnapshotCase::kLateInput);
    } catch (EvaluationError error) {
      test::Check(variant == GuardedSnapshotCase::kLateInput && error == EvaluationError::kCatchState);
      return;
    }
    const auto& emission = plan.exception_emission;
    test::Check(emission.entries[pair.read.value].has_value());
    const auto& group = emission.groups[*emission.entries[pair.read.value]];
    test::Check(group.root == pair.read && group.count == 1);
    const auto source = std::get<ValueId>(emission.assignments[group.first].source);
    const auto covered = std::find_if(emission.coverage.begin(), emission.coverage.end(),
        [&](const auto& row) { return row.operation == pair.guard; });
    test::Check(covered != emission.coverage.end() && covered->assignment == group.first &&
        graph.edges[covered->edge.value].kind == FlowEdgeKind::kException);
    if (variant != GuardedSnapshotCase::kOriginal) {
      const auto original = std::get<ValueId>(plan.phis->copies[covered->copy].source);
      test::Check(source != original &&
          std::holds_alternative<PhiDefinition>(graph.values[source.value].origin));
    }
    TreeCheckBudget verify({});
    VerifyExceptionCopyEmission(graph, plan, verify);
    if (variant == GuardedSnapshotCase::kCopy) {
      auto forged = plan;
      forged.exception_emission.assignments[group.first].source = SpecialValue::kUndefined;
      try {
        TreeCheckBudget checking({});
        VerifyExceptionCopyEmission(graph, forged, checking);
        test::Check(false);
      } catch (EvaluationError error) {
        test::Check(error == EvaluationError::kCatchState);
      }
    }
  });
}
}
int main(int argc, char**) {
  for (const auto variant : {GuardedSnapshotCase::kOriginal, GuardedSnapshotCase::kCopy,
                            GuardedSnapshotCase::kSplit, GuardedSnapshotCase::kLateInput})
    GuardedSnapshot(variant);
  for (const auto use : {LiteralUse::kProperty, LiteralUse::kElement, LiteralUse::kSpread})
    for (const bool transport : {false,true}) GuardedLiteral(use, transport, argc > 1);
  std::pair<std::uint64_t, std::size_t> previous{};
  for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
    const auto cost = Run(count);
    if (count > 200) test::Check(cost.first <= 3 * previous.first && cost.second <= 3 * previous.second);
    previous = cost;
  }
  Run(1, true); Run(1, true, true); Run(1, false, false, true);
}
