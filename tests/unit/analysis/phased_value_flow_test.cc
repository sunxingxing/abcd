// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/analysis/value_flow.h"
#include "../../../src/analysis/method_analysis_context.h"
#include "../../../src/analysis/phased_availability_scope.h"
#include "../../../src/analysis/value_edits.h"
#include "../../../src/analysis/value_rewrite.h"
#include "abcd/analysis/value_simplify.h"

#include "analysis/ssa_fixture.h"

namespace {
using namespace abcd::analysis;
void Append(ValueProgram& graph, OperandUse use) {
  const UseId id{static_cast<std::uint32_t>(graph.uses.size())};
  auto& value = graph.values[std::get<ValueId>(use.operand).value];
  use.next = value.first_use;
  if (use.next) graph.uses[use.next->value].previous = id;
  value.first_use = id;
  graph.uses.push_back(use);
}
ValueProgram ReadAndCatch() {
  ValueProgram graph;
  // Before/Commit pairs for property read, normal return, handler return;
  // then the independent Catch definition. PCs are original instructions.
  graph.blocks = {{{0}, 1, {0}, 2}, {{1}, 0, {2}, 1},
      {{1}, 1, {3}, 1}, {{2}, 0, {4}, 0},
      {{2}, 1, {4}, 1}, {{3}, 0, {5}, 0}, {{3}, 0, {5}, 1}};
  graph.phases = {{{0}, {0}, ExceptionPhase::kBefore, OpId{0}},
      {{1}, {0}, ExceptionPhase::kCommit, OpId{0}},
      {{2}, {1}, ExceptionPhase::kBefore, OpId{1}},
      {{3}, {1}, ExceptionPhase::kCommit, OpId{1}},
      {{4}, {2}, ExceptionPhase::kBefore, OpId{2}},
      {{5}, {2}, ExceptionPhase::kCommit, OpId{2}},
      {{6}, {2}, ExceptionPhase::kCatch, {}}};
  graph.edges = {{{0}, {1}, FlowEdgeKind::kFallthrough, 0},
      {{0}, {6}, FlowEdgeKind::kException, 1},
      {{1}, {2}, FlowEdgeKind::kFallthrough, 0},
      {{2}, {3}, FlowEdgeKind::kFallthrough, 0},
      {{4}, {5}, FlowEdgeKind::kFallthrough, 0},
      {{6}, {4}, FlowEdgeKind::kFallthrough, 0}};
  graph.origins = {{{0}, {0}, {}}, {{1}, {3}, {}}, {{2}, {4}, {}}};
  graph.values = {{EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}},
      {OpResult{{0}, WorkBlockId{1}}, ValueKinds::Language(), {}},
      {CatchDefinition{{6}}, ValueKinds::Language(), {}}};
  constexpr auto kReadEffects = LanguageEffect::kHeapRead | LanguageEffect::kUserCode;
  graph.ops = {{ValueNamedRead{{0}}, {0}, 0, {0}, 1, ValueId{1},
      kReadEffects, kReadEffects, ExceptionalCompletion::kMayThrow, {0}},
      {ValueReturn{}, {2}, 0, {1}, 1, {}, LanguageEffect::kNone,
      LanguageEffect::kNone, ExceptionalCompletion::kImpossible, {1}},
      {ValueReturn{}, {4}, 0, {2}, 1, {}, LanguageEffect::kNone,
      LanguageEffect::kNone, ExceptionalCompletion::kImpossible, {2}}};
  Append(graph, {OpId{0}, OperandRole::kBase, ReadPurpose::kOperand,
      ValueId{0}, {}, {}, {}, {}});
  Append(graph, {OpId{1}, OperandRole::kReturnValue, ReadPurpose::kOperand,
      ValueId{1}, {}, {}, {}, {}});
  Append(graph, {OpId{2}, OperandRole::kReturnValue, ReadPurpose::kOperand,
      ValueId{2}, {}, {}, {}, {}});
  return graph;
}
ValueProgram LinearPhases(std::uint32_t count) {
  ValueProgram graph;
  for (std::uint32_t i = 0; i < count; ++i) {
    const WorkBlockId before{2 * i}, commit{before.value + 1};
    const OpId op{i};
    const bool returns = i + 1 == count;
    graph.phases.push_back({{before.value}, {i}, ExceptionPhase::kBefore, op});
    graph.phases.push_back({{commit.value}, {i}, ExceptionPhase::kCommit, op});
    graph.blocks.push_back({op, 1, {static_cast<std::uint32_t>(graph.edges.size())}, 1});
    graph.edges.push_back({before, commit, FlowEdgeKind::kFallthrough, 0});
    graph.blocks.push_back({{i + 1}, 0, {static_cast<std::uint32_t>(graph.edges.size())},
        static_cast<std::uint8_t>(returns ? 0 : 1)});
    if (!returns) graph.edges.push_back({commit, {commit.value + 1}, FlowEdgeKind::kFallthrough, 0});
    graph.origins.push_back({{i}, {i}, {}});
    graph.ops.push_back({returns ? ValueOperation{ValueReturn{}} : ValueOperation{ValueNop{}},
        before, 0, {0}, 0, {}, LanguageEffect::kNone, LanguageEffect::kNone,
        ExceptionalCompletion::kImpossible, {i}});
  }
  return graph;
}
ValueProgram HandlerJoin() {
  auto graph = ReadAndCatch();
  graph.blocks = {{{0}, 1, {0}, 2}, {{1}, 0, {2}, 1},
      {{1}, 1, {3}, 1}, {{2}, 0, {4}, 0}, {{2}, 0, {4}, 1}};
  graph.phases.resize(5);
  graph.phases[4] = {{4}, {1}, ExceptionPhase::kCatch, {}};
  graph.edges = {{{0}, {1}, FlowEdgeKind::kFallthrough, 0},
      {{0}, {4}, FlowEdgeKind::kException, 1},
      {{1}, {2}, FlowEdgeKind::kFallthrough, 0},
      {{2}, {3}, FlowEdgeKind::kFallthrough, 0},
      {{4}, {2}, FlowEdgeKind::kFallthrough, 0}};
  graph.ops.pop_back();
  graph.origins.pop_back();
  graph.values[2].origin = CatchDefinition{{4}};
  graph.values.push_back({PhiDefinition{{2}}, ValueKinds::Language(), {}});
  graph.uses.clear();
  for (auto& value : graph.values) value.first_use.reset();
  Append(graph, {OpId{0}, OperandRole::kBase, ReadPurpose::kOperand,
      ValueId{0}, {}, {}, {}, {}});
  Append(graph, {OpId{1}, OperandRole::kReturnValue, ReadPurpose::kOperand,
      ValueId{3}, {}, {}, {}, {}});
  Append(graph, {ValueId{3}, OperandRole::kPhiInput, ReadPurpose::kOperand,
      ValueId{1}, IncomingKey{EdgeId{2}}, {}, {}, {}});
  Append(graph, {ValueId{3}, OperandRole::kPhiInput, ReadPurpose::kOperand,
      ValueId{2}, IncomingKey{EdgeId{4}}, {}, {}, {}});
  return graph;
}
}  // namespace

int main() {
  using abcd::test::Check;
  auto graph = ReadAndCatch();
  {
    MethodAnalysisContext method(graph);
    method.EnsurePhased();
    DominatorTree standalone_post;
    Check(std::holds_alternative<DominatorError>(
        MethodAnalysisContext::NormalPostdominators(graph, standalone_post)));
    const auto proof = std::get<MethodOrder>(VerifyMethodOrder(graph));
    Check(proof.shared && &proof.Tree() == PhasedAvailabilityScope::Dominators(graph));
    EdgeDominance local_edges;
    const auto edges = [&](const DominatorTree& tree) {
      return std::get<const EdgeDominance*>(
          MethodAnalysisContext::ExecutionIngress(graph, tree, local_edges));
    };
    const auto* ingress = edges(proof.Tree());
    Check(ingress != &local_edges && edges(proof.Tree()) == ingress);
    const auto independent = proof.Tree();
    Check(edges(independent) == &local_edges &&
          local_edges.entry_edges == ingress->entry_edges);
    const auto* commits = MethodAnalysisContext::Commits(graph);
    Check(commits && commits->size() == 3 && (*commits)[0] == WorkBlockId{1} &&
          (*commits)[1] == WorkBlockId{3} && (*commits)[2] == WorkBlockId{5});
    ValueIdentities local;
    const auto components = [&](const ValueProgram& input) {
      return std::get<const ValueIdentities*>(MethodAnalysisContext::Components(input, local));
    };
    const auto* shared = components(graph);
    Check(shared != &local && components(graph) == shared);
    const auto cold = std::get<ValueIdentities>(AnalyzeValueIdentities(graph));
    Check(shared->canonical == cold.canonical && shared->collapsed_values == cold.collapsed_values);
    auto other = graph;
    Check(components(other) == &local && local.canonical == cold.canonical);
    ++graph.revision.value;
    Check(components(graph) == &local);
    --graph.revision.value;
    ++graph.cfg_revision.value;
    Check(edges(proof.Tree()) == &local_edges);
    Check(components(graph) == &local);
    --graph.cfg_revision.value;
    Check(!proof.Matches(other) && !MethodAnalysisContext::Commits(other));
    other.phases[3].operation = OpId{0};
    {
      const EnsureMethodAnalysis nested(other);
      Check(components(graph) == &local);
      Check(!MethodAnalysisContext::Commits(other));
      Check(!MethodAnalysisContext::Commits(graph));
    }
    Check(MethodAnalysisContext::Commits(graph) == commits);
    Check(components(graph) == shared);
    Check(edges(proof.Tree()) == ingress);
    method.ReleaseFlow();
    Check(edges(proof.Tree()) == &local_edges);
    Check(!PhasedAvailabilityScope::Verified(graph));
    Check(proof.Tree().nodes.size() == graph.blocks.size());
    Check(!MethodAnalysisContext::ShareNormalDominators(graph));
  }
  Check(!MethodAnalysisContext::ActiveFor(graph));
  Check(!VerifyValueUses(graph));
  const auto checked = VerifyPhasedValueFlow(graph);
  Check(std::holds_alternative<PhasedValueFlowProof>(checked));
  {
    const auto& proof = std::get<PhasedValueFlowProof>(checked);
    const PhasedAvailabilityScope shared(graph, {});
    Check(PhasedAvailabilityScope::Verified(graph));
    const auto* order = PhasedAvailabilityScope::Dominators(graph);
    Check(order != nullptr);
    {
      const PhasedAvailabilityScope borrowed(graph, {});
      Check(PhasedAvailabilityScope::Verified(graph));
      Check(PhasedAvailabilityScope::Dominators(graph) == order);
      ++graph.revision.value;
      Check(!PhasedAvailabilityScope::Verified(graph));
      Check(PhasedAvailabilityScope::Dominators(graph) == nullptr);
      Check(!PhasedAvailabilityScope::ShareDominators(graph));
      Check(std::get<ValueAvailabilityError>(VerifyMethodOrder(graph)) ==
            ValueAvailabilityError::kInvalidGraph);
      Check(std::get<ValueAvailabilityError>(VerifyPhasedValueFlow(graph)) ==
            ValueAvailabilityError::kInvalidGraph);
      --graph.revision.value;
    }
    const auto reused = std::get<PhasedValueFlowProof>(
        VerifyPhasedValueFlow(graph));
    for (std::uint32_t block = 0; block < graph.blocks.size(); ++block) {
      const auto& actual = reused.dominators.nodes[block];
      const auto& expected = proof.dominators.nodes[block];
      Check(actual.begin == expected.begin && actual.end == expected.end &&
            actual.parent == expected.parent);
      const auto& shared_node = order->nodes[block];
      Check(shared_node.begin == expected.begin && shared_node.end == expected.end &&
            shared_node.parent == expected.parent);
    }
    auto edited = graph;
    Check(!ReplaceUse(edited, {2}, ValueId{1}));
    Check(!PhasedAvailabilityScope::Verified(edited));
    Check(PhasedAvailabilityScope::Dominators(edited) == nullptr);
    Check(std::get<ValueAvailabilityError>(VerifyPhasedValueFlow(edited)) ==
          ValueAvailabilityError::kUnavailableValue);
  }
  Check(std::holds_alternative<ValueAvailabilityError>(VerifyValueFlow(graph)));
  Check(std::get<ValueSimplifyError>(SimplifyValues(graph, graph.revision)) ==
      ValueSimplifyError::kUnsupportedFlow);
  Check(std::get<ValueRewriteError>(VerifyValueRewrite(graph, graph, {})) ==
      ValueRewriteError::kEffect);
  Check(!ReplaceUse(graph, {2}, ValueId{1}));
  Check(std::get<ValueAvailabilityError>(VerifyPhasedValueFlow(graph)) ==
      ValueAvailabilityError::kUnavailableValue);
  graph = ReadAndCatch();
  Check(!ReplaceUse(graph, {1}, ValueId{2}));
  Check(std::get<ValueAvailabilityError>(VerifyPhasedValueFlow(graph)) ==
      ValueAvailabilityError::kUnavailableValue);
  graph = ReadAndCatch();
  // A handler phi may receive an old value from Before, never the read's
  // normal result. Incoming availability is checked on the actual throw edge.
  graph.values.push_back({PhiDefinition{{6}}, ValueKinds::Language(), {}});
  Append(graph, {ValueId{3}, OperandRole::kPhiInput, ReadPurpose::kOperand,
      ValueId{0}, IncomingKey{EdgeId{1}}, {}, {}, {}});
  Check(!ReplaceUse(graph, {2}, ValueId{3}));
  Check(std::holds_alternative<PhasedValueFlowProof>(VerifyPhasedValueFlow(graph)));
  Check(!ReplaceUse(graph, {3}, ValueId{1}));
  Check(std::get<ValueAvailabilityError>(VerifyPhasedValueFlow(graph)) ==
      ValueAvailabilityError::kUnavailableValue);
  graph = ReadAndCatch();
  std::get<OpResult>(graph.values[1].origin).commit = WorkBlockId{0};
  Check(VerifyValueUses(graph).has_value());
  graph = ReadAndCatch();
  graph.phases.clear();
  Check(VerifyValueUses(graph).has_value());
  graph = ReadAndCatch();
  graph.edges[1].kind = FlowEdgeKind::kFallthrough;
  Check(std::holds_alternative<ValueAvailabilityError>(VerifyPhasedValueFlow(graph)));
  graph = ReadAndCatch();
  graph.phases[6].instruction = {0};
  Check(std::holds_alternative<ValueAvailabilityError>(VerifyPhasedValueFlow(graph)));
  graph = ReadAndCatch();
  graph.edges[0].target = {6};
  Check(std::holds_alternative<ValueAvailabilityError>(VerifyPhasedValueFlow(graph)));
  graph = ReadAndCatch();
  graph.ops[0].exceptional = ExceptionalCompletion::kImpossible;
  Check(std::holds_alternative<ValueAvailabilityError>(VerifyPhasedValueFlow(graph)));
  graph = ReadAndCatch();
  Check(std::holds_alternative<PhasedValueFlowProof>(VerifyPhasedValueFlow(graph)));
  graph = HandlerJoin();
  Check(std::holds_alternative<PhasedValueFlowProof>(VerifyPhasedValueFlow(graph)));
  // Normal entry to handler code bypasses Catch; only the join phi can select
  // between normal and exceptional results without using an unavailable value.
  Check(!ReplaceUse(graph, {1}, ValueId{2}));
  Check(std::get<ValueAvailabilityError>(VerifyPhasedValueFlow(graph)) ==
      ValueAvailabilityError::kUnavailableValue);
  graph = HandlerJoin();
  Check(!ReplaceUse(graph, {3}, ValueId{1}));
  Check(std::get<ValueAvailabilityError>(VerifyPhasedValueFlow(graph)) ==
      ValueAvailabilityError::kUnavailableValue);
  for (const std::uint32_t count : {200U, 201U, 402U}) {
    auto linear = LinearPhases(count);
    const auto result = VerifyPhasedValueFlow(linear);
    Check(std::holds_alternative<PhasedValueFlowProof>(result));
    const auto steps = std::get<PhasedValueFlowProof>(result).work;
    Check(std::holds_alternative<PhasedValueFlowProof>(VerifyPhasedValueFlow(
        linear)));
    linear.ops.back().operation = ValueJump{};
    linear.blocks.back().edge_count = 1;
    linear.edges.push_back({{static_cast<std::uint32_t>(linear.blocks.size() - 1)},
        {0}, FlowEdgeKind::kTaken, 0});
    Check(std::holds_alternative<PhasedValueFlowProof>(VerifyPhasedValueFlow(linear)));
  }
}
