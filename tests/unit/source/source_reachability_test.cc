// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/function_tree.h"
#include "../../../src/source/instruction_sources.h"
#include "../../../src/source/original_flow.h"
#include "../../../src/source/original_inputs.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/family_print.h"
#include "../../../src/source/normal_plan_checks.h"
#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_simplify.h"
#include "analysis/ssa_fixture.h"
#include "instruction_positions.h"

#include <sstream>

using namespace abcd;
using namespace abcd::source;
using abcd::test::Check;
namespace {
constexpr auto Wire(abc::Opcode opcode) { return static_cast<std::uint8_t>(opcode); }
void VerifyOperandIndex(std::uint32_t count) {
  constexpr std::uint32_t expressions = 7;
  OriginalFlow original;
  TreeCheckBudget budget(analysis::SemanticBudget{});
  budget.Array(original.input_ranges, expressions);
  const auto ranges = budget.ActiveBytes();
  OriginalInputBuilder inputs(original, budget);
  const auto owner = [&](std::uint32_t occurrence) {
    return ExprId{expressions - 1 - occurrence % expressions};
  };
  for (std::uint32_t i = 0; i < count; ++i)
    inputs.Record(analysis::SpecialValue::kTrue,
        analysis::SpecialValue::kFalse, owner(i), analysis::UseId{i});
  // Staged rows use the process memory limit. Only the published index
  // enters the tree's checked storage once, regardless of its staging arena.
  Check(original.inputs.empty() && budget.ActiveBytes() == ranges);
  inputs.Finish();
  const auto indexed_bytes = original.inputs.capacity() * sizeof(OriginalInput);
  Check(budget.Bytes() == ranges + indexed_bytes);
  Check(budget.ActiveBytes() == ranges + indexed_bytes);
  std::size_t total = 0;
  for (std::uint32_t expression = 0; expression < expressions; ++expression) {
    const auto range = original.input_ranges[expression];
    Check(range.first == total);
    std::size_t found = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
      if (owner(i).value != expression) continue;
      Check(found < range.count);
      const auto& input = original.inputs[range.first + found++];
      Check(input.expression == owner(i) && input.occurrence == analysis::UseId{i});
      Check(std::get<analysis::SpecialValue>(input.operand) == analysis::SpecialValue::kTrue &&
            std::get<analysis::SpecialValue>(input.resolved) == analysis::SpecialValue::kFalse);
    }
    Check(found == range.count);
    total += found;
  }
  Check(total == count);
}
void VerifyOperandPublicationBudget() {
  const auto run = [](analysis::SemanticBudget limits) {
    OriginalFlow original;
    TreeCheckBudget budget(limits);
    budget.Array(original.input_ranges, 1);
    OriginalInputBuilder inputs(original, budget);
    for (std::uint32_t i = 0; i < 639; ++i) {
      inputs.Record(analysis::SpecialValue::kTrue,
          analysis::SpecialValue::kTrue, {0}, analysis::UseId{i});
    }
    inputs.Finish();
    Check(original.inputs.size() == 639);
    return analysis::SemanticBudget{budget.Bytes(), budget.Work()};
  };
  const auto exact = run({});
  Check(run(exact).bytes == exact.bytes);
  try {
    (void)run({exact.bytes - 1, exact.work});
    Check(false);
  } catch (TreeStructureError error) {
    Check(error == TreeStructureError::kResourceLimit);
  }
}
void Verify(abc::ProfileId profile, bool diamond, unsigned count) {
  std::vector<std::uint8_t> bytes;
  if (diamond) {
    bytes = {Wire(abc::Opcode::kLDA_V8), 0, Wire(abc::Opcode::kJEQZ_IMM8), 12,
        Wire(abc::Opcode::kLDAI_IMM32), 11, 0, 0, 0, Wire(abc::Opcode::kJMP_IMM8), 10,
        Wire(abc::Opcode::kLDUNDEFINED), Wire(abc::Opcode::kJMP_IMM8), 7,
        Wire(abc::Opcode::kLDAI_IMM32), 22, 0, 0, 0, Wire(abc::Opcode::kRETURN)};
  } else {
    bytes = {Wire(abc::Opcode::kLDAI_IMM32), 42, 0, 0, 0, Wire(abc::Opcode::kRETURN)};
    for (unsigned i = 0; i < count; ++i) bytes.push_back(Wire(abc::Opcode::kLDUNDEFINED));
    bytes.push_back(Wire(abc::Opcode::kRETURNUNDEFINED));
  }
  const auto body = test::Body(bytes);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {false, false, false, false}));
  RouteInputIdentity identity{}; identity.profile = profile;
  const auto input = std::get<FunctionInput>(FunctionInput::Build(identity, {7}, {9}, body, frame, InputCaptureMode::kClosed));
  auto graph = std::get<analysis::ValueProgram>(analysis::ImportNormalValues(body, input.Input(), input.Proof(), frame));
  Check(!analysis::VerifyImportedValues(graph, input.Input(), input.Proof(), frame));
  Check(std::holds_alternative<analysis::ValueSimplifyStats>(analysis::SimplifyValues(graph, graph.revision)));
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
  if (diamond) {
    const auto calls = [&] {
      unsigned builds = 0;
      MethodPerformanceSession measure({}, [](void* state, const MethodPerformanceSample& sample) noexcept {
        if (sample.phase == MethodPhase::kControl) ++*static_cast<unsigned*>(state);
      }, &builds);
      MethodPerformanceFrame frame({7});
      const auto candidate = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
      Check(candidate.operations == evaluation.operations);
      Check(candidate.logical_values == evaluation.logical_values);
      return builds;
    };
    const auto fresh = calls();
    Check(fresh > 0);
    const auto checked = std::get<CheckedNormalControl>(CheckedNormalControl::Build(graph));
    {
      ScopedNormalPlans proof(nullptr, &checked);
      Check(ScopedNormalPlans::SelectionControl(graph) == &checked.Plan());
      auto distinct = graph;
      Check(ScopedNormalPlans::SelectionControl(distinct) == nullptr);
      Check(calls() < fresh);
    }
    const std::array demands{ControlScopeDemand{{0}, {0}}};
    const auto scoped = std::get<CheckedNormalControl>(CheckedNormalControl::Build(graph, {}, demands));
    const ScopedNormalPlans proof(nullptr, &scoped);
    Check(ScopedNormalPlans::SelectionControl(graph) == nullptr);
    Check(calls() == fresh);
  }
  FunctionSyntax syntax{}; syntax.identity = identity; syntax.method = {7};
  syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict;
  syntax.names = {u"value"}; syntax.parameters.push_back({NameId{0}, NameEvidence::kDebugRange});
  std::vector<ExpressionConstant> constants(graph.ops.size());
  const ExpressionConstants view{constants, 1, 0, {}};
  const auto tree = std::get<ConstructedFunction>(BuildFunctionTree(graph, control, evaluation, std::move(syntax), view)).tree;
  Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph, control, evaluation, tree, view)));
  const auto sources = std::get<InstructionSources>(BuildInstructionSources(input, graph, tree));
  Check(sources.input_sites == body.instructions.size() && sources.occurrences.size() == body.instructions.size());
  Check(sources.RetainedBytes() == sources.occurrences.capacity() * sizeof(InstructionSource));
  Check(sources.RetainedBytes() < sources.allocated_bytes);
  const analysis::SemanticBudget exact{sources.allocated_bytes, sources.work};
  Check(std::holds_alternative<InstructionSources>(BuildInstructionSources(input, graph, tree, exact)));
  const analysis::SemanticBudget retained_only{sources.RetainedBytes(), sources.work};
  Check(std::get<InstructionSourceError>(BuildInstructionSources(input, graph, tree, retained_only)) ==
        InstructionSourceError::kResourceLimit);
  unsigned unreachable = 0;
  for (const auto& source : sources.occurrences) {
    const bool dead = !input.Proof().environments.before[source.site.value];
    Check(std::holds_alternative<UnreachableInstruction>(source.target) == dead);
    if (!dead) continue;
    ++unreachable;
    const auto& origin = std::get<OriginalSite>(tree.origins[source.origin.value]);
    Check(origin.pc == body.instructions[source.site.value].offset);
  }
  Check(unreachable == (diamond ? 2 : count + 1));
  const auto dead = diamond ? 4U : 2U;
  auto wrong_tree = tree;
  ++std::get<OriginalSite>(wrong_tree.origins[dead]).pc.value;
  Check(std::get<InstructionSourceError>(BuildInstructionSources(input, graph, wrong_tree)) == InstructionSourceError::kOrigin);
  wrong_tree = tree; wrong_tree.operations.push_back({{dead}, tree.operations.front().node});
  Check(std::get<InstructionSourceError>(BuildInstructionSources(input, graph, wrong_tree)) == InstructionSourceError::kPlacement);
  auto wrong_graph = graph; wrong_graph.origins[dead].disposition = analysis::OriginDisposition::kElidedPure;
  Check(std::get<InstructionSourceError>(BuildInstructionSources(input, wrong_graph, tree)) == InstructionSourceError::kPlacement);
  wrong_tree = tree; wrong_tree.operations.erase(wrong_tree.operations.begin());
  Check(std::get<InstructionSourceError>(BuildInstructionSources(input, graph, wrong_tree)) == InstructionSourceError::kCoverage);
  auto family = std::get<ConstructedFamily>(BuildFunctionFamily({{tree, {}, {}}}, tree.owner));
  std::ostringstream output;
  const auto printed = std::get<PrintedFamilyDraft>(PrintFamilyDraft(family, output));
  test::CheckInstructionPositions(tree, sources, printed.members.front(), printed.functions.front());
  Check(!output.str().empty() && output.str().find("INCOMPLETE") == std::string::npos);
}
}
int main() {
  for (const auto count : {0U, 1U, 200U, 201U, 400U, 800U}) VerifyOperandIndex(count);
  VerifyOperandPublicationBudget();
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
    Verify(profile, true, 0);
    for (const auto count : {1U, 200U, 201U, 400U}) Verify(profile, false, count);
  }
}
