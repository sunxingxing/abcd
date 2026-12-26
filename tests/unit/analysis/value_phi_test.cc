// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/analysis/value_phi.h"
#include "../../../src/analysis/value_phi_equations.h"
#include <algorithm>
#include "../../../src/analysis/value_operand_correspondence.h"
#include "../../../src/analysis/value_edits.h"
#include "../../../src/analysis/value_flow.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <source_location>

namespace {
using namespace abcd::analysis;
void Check(bool condition, std::source_location at = std::source_location::current()) {
  if (!condition) {
    std::fprintf(stderr, "%s:%u\n", at.file_name(), at.line());
    std::abort();
  }
}
void Append(ValueProgram& graph, OperandUse use) {
  const UseId id{static_cast<std::uint32_t>(graph.uses.size())};
  auto& value = graph.values[std::get<ValueId>(use.operand).value];
  use.next = value.first_use;
  if (use.next) graph.uses[use.next->value].previous = id;
  value.first_use = id;
  graph.uses.push_back(use);
}
enum class PhiShape { kChain, kRing };
constexpr std::uint32_t kFirstPhi = 2;
ValueProgram LoopPhis(std::uint32_t count, PhiShape shape, bool mixed = false) {
  ValueProgram graph;
  graph.blocks = {{{0}, 1, {0}, 2}, {{1}, 1, {2}, 0}};
  graph.edges = {{{0}, {0}, FlowEdgeKind::kTaken, 0},
                 {{0}, {1}, FlowEdgeKind::kFallthrough, 1}};
  graph.origins = {{{0}, {0}, {}}, {{1}, {1}, {}}};
  graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
  graph.values.push_back({EntryDefinition{ParameterEntry{1}}, ValueKinds::Language(), {}});
  for (std::uint32_t i = 0; i < count; ++i)
    graph.values.push_back({PhiDefinition{{0}}, ValueKinds::Language(), {}});
  graph.ops.push_back({ValueBranch{UnaryOperator::kToBoolean}, {0}, 0, {0}, 1, {},
      LanguageEffect::kNone, LanguageEffect::kNone,
      ExceptionalCompletion::kImpossible, {0}});
  graph.ops.push_back({ValueReturn{}, {1}, 0, {1}, 1, {},
      LanguageEffect::kNone, LanguageEffect::kNone,
      ExceptionalCompletion::kImpossible, {1}});
  Append(graph, {OpId{0}, OperandRole::kCondition, ReadPurpose::kOperand,
      ValueId{0}, {}, {}, {}, {}});
  Append(graph, {OpId{1}, OperandRole::kReturnValue, ReadPurpose::kOperand,
      ValueId{kFirstPhi}, {}, {}, {}, {}});
  for (std::uint32_t i = 0; i < count; ++i) {
    const ValueId phi{kFirstPhi + i};
    const auto next = i + 1 == count ? (shape == PhiShape::kRing ? 0 : i) : i + 1;
    const ValueId entry{mixed && i + 1 == count ? 1U : 0U};
    Append(graph, {phi, OperandRole::kPhiInput, ReadPurpose::kOperand,
        entry, MethodEntryKey{}, {}, {}, {}});
    Append(graph, {phi, OperandRole::kPhiInput, ReadPurpose::kOperand,
        ValueId{kFirstPhi + next}, EdgeId{0}, {}, {}, {}});
  }
  return graph;
}
ValueProgram CopyRing(std::uint32_t count, bool mixed) {
  ValueProgram graph;
  graph.blocks = {{{0},count+1,{0},2},{{count+1},1,{2},0}};
  graph.edges = {{{0},{0},FlowEdgeKind::kTaken,0},{{0},{1},FlowEdgeKind::kFallthrough,1}};
  graph.values = {{EntryDefinition{ParameterEntry{0}},ValueKinds::Language(),{}},
                  {EntryDefinition{ParameterEntry{1}},ValueKinds::Language(),{}}};
  for(std::uint32_t i=0;i<count;++i) graph.values.push_back({PhiDefinition{{0}},ValueKinds::Language(),{}});
  for(std::uint32_t i=0;i<count;++i) graph.values.push_back({OpResult{OpId{i},{}},ValueKinds::Language(),{}});
  for(std::uint32_t i=0;i<count;++i) {
    graph.ops.push_back({ValueCopy{},{0},i,{i},1,ValueId{2+count+i},LanguageEffect::kNone,LanguageEffect::kNone,ExceptionalCompletion::kImpossible,{i}});
    Append(graph,{OpId{i},OperandRole::kInput,ReadPurpose::kOperand,ValueId{2+(i+1)%count},{},{},{},{}});
  }
  graph.ops.push_back({ValueBranch{UnaryOperator::kToBoolean},{0},count,{count},1,{},LanguageEffect::kNone,LanguageEffect::kNone,ExceptionalCompletion::kImpossible,{count}});
  graph.ops.push_back({ValueReturn{},{1},0,{count+1},1,{},LanguageEffect::kNone,LanguageEffect::kNone,ExceptionalCompletion::kImpossible,{count+1}});
  Append(graph,{OpId{count},OperandRole::kCondition,ReadPurpose::kOperand,ValueId{0},{},{},{},{}});
  Append(graph,{OpId{count+1},OperandRole::kReturnValue,ReadPurpose::kOperand,ValueId{2},{},{},{},{}});
  for(std::uint32_t i=0;i<count;++i) {
    Append(graph,{ValueId{2+i},OperandRole::kPhiInput,ReadPurpose::kOperand,ValueId{mixed && i+1==count ? 1U : 0U},MethodEntryKey{},{},{},{}});
    Append(graph,{ValueId{2+i},OperandRole::kPhiInput,ReadPurpose::kOperand,ValueId{2+count+i},EdgeId{0},{},{},{}});
  }
  return graph;
}
void ReadOnlyIdentities() {
  std::uint64_t previous_work=0;
  for(const std::uint32_t count : {1U,200U,201U,402U}) {
    for(const bool mixed : {false,true}) {
      const auto graph=CopyRing(count,mixed);
      Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(graph)));
      const auto indexed=AnalyzeValueIdentities(graph);
      Check(std::holds_alternative<ValueIdentities>(indexed));
      const auto& identities=std::get<ValueIdentities>(indexed);
      for(std::uint32_t i=2;i<graph.values.size();++i)
        Check(identities.canonical[i] == ValueId{mixed ? (count == 1 ? 1U : i) : 0U});
      // A read-only projection leaves every original occurrence and equation.
      Check(std::get<ValueId>(graph.uses[count+1].operand) == ValueId{2});
      Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(graph)));
    }
  }
}
void TrivialPhiInsideVaryingCycle() {
  // The header really varies. Both paths through the join merely carry its
  // current value, even though the join also feeds the next loop iteration.
  std::uint64_t work_at_201 = 0, work_at_402 = 0;
  for (const auto copies : {1U, 200U, 201U, 402U, 4096U}) {
    for (const bool different : {false, true}) {
      ValueProgram graph;
      graph.edges = {{{0},{1},FlowEdgeKind::kTaken,0}, {{0},{2},FlowEdgeKind::kFallthrough,1},
                     {{1},{3},FlowEdgeKind::kTaken,0}, {{2},{3},FlowEdgeKind::kTaken,0},
                     {{3},{0},FlowEdgeKind::kTaken,0}, {{3},{4},FlowEdgeKind::kFallthrough,1},
                     {{4},{0},FlowEdgeKind::kTaken,0}, {{4},{5},FlowEdgeKind::kFallthrough,1}};
      const ValueId first{0}, second{1}, header{2}, join{3};
      graph.values = {{EntryDefinition{ParameterEntry{0}},ValueKinds::Language(),{}},
                      {EntryDefinition{ParameterEntry{1}},ValueKinds::Language(),{}},
                      {PhiDefinition{{0}},ValueKinds::Language(),{}},
                      {PhiDefinition{{3}},ValueKinds::Language(),{}}};
      const auto operation = [&](ValueOperation kind, WorkBlockId block,
                                 std::optional<ValueId> operand, OperandRole role,
                                 std::optional<ValueId> result = {}) {
        const OpId op{static_cast<std::uint32_t>(graph.ops.size())};
        const UseId use{static_cast<std::uint32_t>(graph.uses.size())};
        graph.ops.push_back({kind,block,op.value-graph.blocks[block.value].first_op.value,use,
            operand ? 1U : 0U,result,LanguageEffect::kNone,LanguageEffect::kNone,
            ExceptionalCompletion::kImpossible,{op.value}});
        graph.origins.push_back({{op.value},{op.value},{}});
        if (operand) Append(graph,{op,role,ReadPurpose::kOperand,*operand,{},{},{},{}});
      };
      graph.blocks = {{{0},1,{0},2}, {{1},copies + 1,{2},1}, {{copies + 2},1,{3},1},
                      {{copies + 3},1,{4},2}, {{copies + 4},1,{6},2}, {{copies + 5},1,{8},0}};
      operation(ValueBranch{UnaryOperator::kToBoolean},{0},first,OperandRole::kCondition);
      auto input = header;
      for (std::uint32_t i = 0; i < copies; ++i) {
        const ValueId result{static_cast<std::uint32_t>(graph.values.size())};
        graph.values.push_back({OpResult{{i + 1},{}},ValueKinds::Language(),{}});
        operation(ValueCopy{},{1},input,OperandRole::kInput,result);
        input = result;
      }
      operation(ValueJump{},{1},{},OperandRole::kInput);
      operation(ValueJump{},{2},{},OperandRole::kInput);
      operation(ValueBranch{UnaryOperator::kToBoolean},{3},first,OperandRole::kCondition);
      operation(ValueBranch{UnaryOperator::kToBoolean},{4},second,OperandRole::kCondition);
      operation(ValueReturn{},{5},join,OperandRole::kReturnValue);
      const auto phi_input = [&](ValueId owner, ValueId value, IncomingKey edge) {
        Append(graph,{owner,OperandRole::kPhiInput,ReadPurpose::kOperand,value,edge,{},{},{}});
      };
      phi_input(header,first,MethodEntryKey{});
      phi_input(header,join,EdgeId{4});
      phi_input(header,second,EdgeId{6});
      phi_input(join,input,EdgeId{2});
      phi_input(join,different ? second : header,EdgeId{3});
      Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(graph)));
      const auto identities = std::get<ValueIdentities>(
          AnalyzeValueIdentities(graph, ValueIdentityMode::kTrivialEquations));
      Check(identities.canonical[header.value] == header);
      Check(identities.canonical[input.value] == header);
      Check(identities.canonical[join.value] == (different ? join : header));
      const auto components = std::get<ValueIdentities>(AnalyzeValueIdentities(graph));
      const auto borrowed = std::get<ValueIdentities>(RefineValueIdentities(graph, components.canonical));
      Check(borrowed.canonical == identities.canonical);
      if (!different) {
        Check(components.canonical[join.value] == join);
        Check(components.canonical[input.value] == input);
      }

      if (different) continue;
      if (copies == 201) work_at_201 = identities.work;
      if (copies == 402) work_at_402 = identities.work;
      if (copies == 4096) {
        Check(work_at_402 <= 3 * work_at_201);
        const auto limited = AnalyzeValueIdentities(graph, ValueIdentityMode::kTrivialEquations);
      }
      if (copies == 1) {
        graph.values[join.value].domain = ValueKinds::Defined();
        const auto refined = std::get<ValueIdentities>(
            AnalyzeValueIdentities(graph, ValueIdentityMode::kTrivialEquations));
        Check(refined.canonical[join.value] == join);
        const auto components = std::get<ValueIdentities>(AnalyzeValueIdentities(graph));
        const auto reused = std::get<ValueIdentities>(RefineValueIdentities(graph, components.canonical));
        Check(reused.canonical == refined.canonical);

      }
    }
  }
}
ValueProgram ScalarEquations(std::uint32_t count, bool copy, IntegerLiteral literal) {
  ValueProgram graph;
  graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
  ValueId current{0};
  const auto op = [&](ValueOperation kind, OperandRole role, bool result,
                      std::optional<IntegerLiteral> right = {}) {
    const OpId id{static_cast<std::uint32_t>(graph.ops.size())};
    const ValueId output{static_cast<std::uint32_t>(graph.values.size())};
    graph.origins.push_back({{id.value}, {id.value}, {}});
    graph.ops.push_back({std::move(kind), {0}, id.value, {static_cast<std::uint32_t>(graph.uses.size())},
        right ? 2U : 1U, result ? std::optional{output} : std::nullopt, LanguageEffect::kNone,
        LanguageEffect::kNone, ExceptionalCompletion::kImpossible, {id.value}});
    Append(graph, {id, role, ReadPurpose::kOperand, current});
    if (right) graph.uses.push_back({id, OperandRole::kRight, ReadPurpose::kOperand, *right});
    if (result) {
      graph.values.push_back({OpResult{id, {}}, ValueKinds::Language(), {}});
      current = output;
    }
  };
  if (copy) op(ValueCopy{}, OperandRole::kInput, true);
  for (std::uint32_t i = 0; i < count; ++i) {
    op(ValueBinary{BinaryOperator::kStrictEqual}, OperandRole::kLeft, true, literal);
    if (copy) op(ValueCopy{}, OperandRole::kInput, true);
  }
  op(ValueReturn{}, OperandRole::kReturnValue, false);
  graph.blocks.push_back({{0}, static_cast<std::uint32_t>(graph.ops.size()), {0}, 0});
  return graph;
}

void CheckOperandCorrespondence() {
  using Error = ValueOperandCorrespondenceError;
  const auto check = [](const ValueProgram& original, const ValueProgram& lowered,
                       std::span<const ValueSourcePair> sources) {
    Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(original)));
    Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(lowered)));
    const auto left = std::get<ValueIdentities>(AnalyzeValueIdentities(original));
    const auto right = std::get<ValueIdentities>(AnalyzeValueIdentities(lowered));
    const ValueOperandPair operands[]{{original.uses.back().operand, lowered.uses.back().operand}};
    return VerifyValueOperandCorrespondence({original, left.canonical}, {lowered, right.canonical}, operands, sources);
  };
  const ValueSourcePair parameters[]{{{0}, {0}}};
  std::uint64_t work_at_201 = 0;
  for (const auto count : {1U, 200U, 201U, 402U}) {
    const auto original = ScalarEquations(count, false, {1});
    const auto lowered = ScalarEquations(count, true, {1});
    const auto identity = std::get<ValueIdentities>(AnalyzeValueIdentities(original));
    Check(identity.collapsed_values == 0 && identity.canonical.size() == original.values.size());
    const auto exact = AnalyzeValueIdentities(original);
    Check(std::get<ValueIdentities>(exact).canonical == identity.canonical);
    const auto work = std::get<std::uint64_t>(check(original, lowered, parameters));
    if (count == 201) work_at_201 = work;
    if (count == 402) Check(work <= 3 * work_at_201);
    const auto unknown = std::get<ValueOperandCorrespondenceFailure>(check(original, lowered, {}));
    Check(unknown.kind == Error::kUnpairedSource && unknown.at.has_value());
    const auto changed = std::get<ValueOperandCorrespondenceFailure>(check(original,
        ScalarEquations(count, true, {2}), parameters));
    Check(changed.kind == Error::kValue && changed.at.has_value());
  }
  const auto empty = ScalarEquations(0, false, {0});
  const auto identity = std::get<ValueIdentities>(AnalyzeValueIdentities(empty));
  const ValueOperandLayout layout{empty, identity.canonical};
  const ValueOperandPair signed_zero[]{{Float64Bits{0}, Float64Bits{UINT64_C(1) << 63}}};
  Check(std::get<ValueOperandCorrespondenceFailure>(VerifyValueOperandCorrespondence(
      layout, layout, signed_zero, {})).kind == Error::kValue);
}

ValueProgram FrameDecisions(std::uint32_t negations, std::uint32_t decisions, UnaryOperator test,
                            ValueKinds parameter = ValueKinds::Language(),
                            std::optional<BinaryOperator> comparison = {}) {
  ValueProgram graph;
  graph.values.push_back({EntryDefinition{ParameterEntry{0}}, parameter, {}});
  ValueId condition{0};
  const auto append = [&](ValueOperation operation, OperandRole role, std::optional<ValueId> result) {
    const OpId op{static_cast<std::uint32_t>(graph.ops.size())};
    graph.ops.push_back({std::move(operation), {0}, op.value, {static_cast<std::uint32_t>(graph.uses.size())},
        1, result, LanguageEffect::kNone, LanguageEffect::kNone, ExceptionalCompletion::kImpossible, {op.value}});
    Append(graph, {op, role, ReadPurpose::kOperand, condition});
    return op;
  };
  if (comparison) {
    const ValueId result{1};
    const auto op = append(ValueBinary{*comparison}, OperandRole::kLeft, result);
    ++graph.ops[op.value].use_count;
    graph.uses.push_back({op, OperandRole::kRight, ReadPurpose::kOperand, SpecialValue::kUndefined});
    graph.values.push_back({OpResult{op, {}}, ValueKinds::Language(), {}});
    condition = result;
  }
  for (std::uint32_t i = 0; i < negations; ++i) {
    const ValueId result{static_cast<std::uint32_t>(graph.values.size())};
    const auto op = append(ValueUnary{UnaryOperator::kLogicalNot}, OperandRole::kInput, result);
    graph.values.push_back({OpResult{op, {}}, ValueKinds::Boolean(), {}});
    condition = result;
  }
  for (std::uint32_t i = 0; i < decisions; ++i) {
    const auto branch = append(ValueBranch{test}, OperandRole::kCondition, {});
    graph.phases.push_back({{i}, {branch.value}, ExceptionPhase::kCommit, branch});
  }
  return graph;
}

void CheckFrameDecisionCorrespondence() {
  using U = UnaryOperator;
  using Error = ValueOperandCorrespondenceError;
  const ValueSourcePair parameters[]{{{0}, {0}}};
  const auto check = [&](const ValueProgram& original, const ValueProgram& lowered, bool inverted) {
    const auto identities = [](const ValueProgram& graph) {
      std::vector<ValueId> result;
      for (std::uint32_t i = 0; i < graph.values.size(); ++i) result.push_back({i});
      return result;
    };
    const auto left = identities(original);
    const auto right = identities(lowered);
    std::vector<EnvironmentFrameRouteAnchor> route;
    for (std::uint32_t i = 0; i < original.phases.size(); ++i) route.push_back({{i}, {i}, inverted});
    return VerifyFrameRouteOperands({original, left}, {lowered, right}, route, parameters);
  };
  std::uint64_t work_at_201 = 0;
  for (const auto count : {1U, 200U, 201U, 402U}) {
    const auto original = FrameDecisions(count, count, U::kTrueOrNonzeroNumber);
    const auto lowered = FrameDecisions(0, count, U::kToBoolean);
    const bool inverted = count % 2 != 0;
    const auto result = check(original, lowered, inverted);
    Check(std::holds_alternative<std::uint64_t>(result));
    const auto work = std::get<std::uint64_t>(result);
    if (count == 201) work_at_201 = work;
    if (count == 402) Check(work <= 3 * work_at_201);
    Check(std::get<ValueOperandCorrespondenceFailure>(check(original, lowered, !inverted)).kind ==
        Error::kValue);
  }
  const auto positive = FrameDecisions(0, 1, U::kTrueOrNonzeroNumber, ValueKinds::Boolean());
  const auto negative = FrameDecisions(0, 1, U::kFalseOrZero, ValueKinds::Boolean());
  Check(std::holds_alternative<std::uint64_t>(check(positive, negative, true)));
  const auto unknown = FrameDecisions(0, 1, U::kFalseOrZero);
  Check(std::get<ValueOperandCorrespondenceFailure>(check(positive, unknown, true)).kind == Error::kValue);
  Check(std::holds_alternative<std::uint64_t>(check(negative, unknown, false)));
  const auto comparison = [](U test, BinaryOperator operation = BinaryOperator::kStrictNotEqual) {
    return FrameDecisions(0, 1, test, ValueKinds::Language(), operation);
  };
  const auto test_false = comparison(U::kFalseOrZero);
  const auto test_true = comparison(U::kTrueOrNonzeroNumber);
  Check(std::holds_alternative<std::uint64_t>(check(test_false, test_true, true)));
  Check(std::get<ValueOperandCorrespondenceFailure>(check(test_false, test_true, false)).kind == Error::kValue);
  const auto addition = comparison(U::kTrueOrNonzeroNumber, BinaryOperator::kAdd);
  Check(std::get<ValueOperandCorrespondenceFailure>(check(test_false, addition, true)).kind == Error::kValue);
  auto equal = comparison(U::kTrueOrNonzeroNumber, BinaryOperator::kStrictEqual);
  Check(std::holds_alternative<std::uint64_t>(check(test_true, equal, true)));
  Check(std::holds_alternative<ValueOperandCorrespondenceFailure>(check(test_true, equal, false)));
  equal.ops.front().normal = LanguageEffect::kUserCode;
  Check(std::holds_alternative<ValueOperandCorrespondenceFailure>(check(test_true, equal, true)));
  equal.ops.front().normal = LanguageEffect::kNone;
  equal.uses[1].operand = SpecialValue::kNull;
  Check(std::get<ValueOperandCorrespondenceFailure>(check(test_true, equal, true)).kind == Error::kValue);
  auto observable = FrameDecisions(1, 1, U::kTrueOrNonzeroNumber);
  observable.ops.front().normal = LanguageEffect::kUserCode;
  const auto plain = FrameDecisions(0, 1, U::kToBoolean);
  Check(std::holds_alternative<ValueOperandCorrespondenceFailure>(check(observable, plain, true)));
}

void CheckBooleanPhiDecision() {
  using U = UnaryOperator;
  const auto original = FrameDecisions(0, 1, U::kToBoolean);
  const ValueId left_ids[]{{0}}, right_ids[]{{0}, {1}};
  const ValueSourcePair source[]{{{0}, {0}}};
  const auto run = [&](std::uint32_t length, std::uint32_t count) {
    ValueProgram graph;
    const WorkBlockId join{length + 2};
    graph.values = {{EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}},
                    {PhiDefinition{join}, ValueKinds::Boolean(), {}}};
    const auto append = [&](ValueOperation operation, ExceptionPhase phase, std::uint8_t successors,
                            std::optional<ValueId> input = {}) {
      const auto index = static_cast<std::uint32_t>(graph.blocks.size());
      graph.blocks.push_back({{index}, 1, {static_cast<std::uint32_t>(graph.edges.size())}, successors});
      graph.phases.push_back({{index}, {index}, phase, OpId{index}});
      graph.ops.push_back({operation, {index}, 0, {static_cast<std::uint32_t>(graph.uses.size())},
          input ? 1U : 0U, {}, LanguageEffect::kNone, LanguageEffect::kNone,
          ExceptionalCompletion::kImpossible, {index}});
      if (input) Append(graph, {OpId{index}, OperandRole::kCondition, ReadPurpose::kOperand, *input});
    };
    append(ValueBranch{U::kToBoolean}, ExceptionPhase::kCommit, 2, ValueId{0});
    graph.edges = {{{0}, {1}, FlowEdgeKind::kTaken, 0}, {{0}, {length + 1}, FlowEdgeKind::kFallthrough, 1}};
    for (std::uint32_t i = 1; i <= length; ++i) {
      append(ValueNop{}, ExceptionPhase::kBefore, 1);
      graph.edges.push_back({{i}, i == length ? join : WorkBlockId{i + 1}, FlowEdgeKind::kFallthrough, 0});
    }
    append(ValueNop{}, ExceptionPhase::kBefore, 1);
    graph.edges.push_back({{length + 1}, join, FlowEdgeKind::kFallthrough, 0});
    const auto phi_uses = graph.uses.size();
    graph.uses.push_back({ValueId{1}, OperandRole::kPhiInput, ReadPurpose::kOperand, SpecialValue::kTrue,
                          EdgeId{length + 1}});
    graph.uses.push_back({ValueId{1}, OperandRole::kPhiInput, ReadPurpose::kOperand, SpecialValue::kFalse,
                          EdgeId{length + 2}});
    std::vector<EnvironmentFrameRouteAnchor> route;
    for (std::uint32_t i = 0; i < count; ++i) {
      append(ValueBranch{U::kTrueOrNonzeroNumber}, ExceptionPhase::kCommit, 0, ValueId{1});
      route.push_back({{0}, {join.value + i}});
    }
    const auto check = [&] {
      return VerifyFrameRouteOperands({original, left_ids}, {graph, right_ids}, route, source);
    };
    const auto result = check();
    Check(std::holds_alternative<std::uint64_t>(result));
    for (auto& anchor : route) anchor.inverted_branch = true;
    Check(std::holds_alternative<ValueOperandCorrespondenceFailure>(check()));
    std::swap(graph.uses[phi_uses].operand, graph.uses[phi_uses + 1].operand);
    Check(std::holds_alternative<std::uint64_t>(check()));
    graph.ops[1].normal = LanguageEffect::kUserCode;
    Check(std::holds_alternative<ValueOperandCorrespondenceFailure>(check()));
    graph.ops[1].normal = LanguageEffect::kNone;
    graph.edges.push_back({{0}, join, FlowEdgeKind::kFallthrough, 2});
    Check(std::holds_alternative<ValueOperandCorrespondenceFailure>(check()));
    graph.edges.pop_back();
    graph.uses[phi_uses + 1].incoming = graph.uses[phi_uses].incoming;
    Check(std::holds_alternative<ValueOperandCorrespondenceFailure>(check()));
    return graph.uses.size();
  };
  Check(run(1, 1) > 0);
  const auto work_200 = run(200, 200), work_201 = run(201, 201);
  Check(work_201 <= 2 * work_200 && run(402, 402) <= 3 * work_201);
}

ValueProgram ReplicatedCase(bool split, bool wrong_input) {
  ValueProgram graph;
  const WorkBlockId join{split ? 3U : 2U};
  graph.edges = {{{0}, {1}, FlowEdgeKind::kTaken, 0}, {{0}, join, FlowEdgeKind::kFallthrough, 1}};
  if (split) {
    graph.edges.push_back({{1}, {2}, FlowEdgeKind::kTaken, 0});
    graph.edges.push_back({{1}, join, FlowEdgeKind::kFallthrough, 1});
    graph.edges.push_back({{2}, join, FlowEdgeKind::kTaken, 0});
  } else graph.edges.push_back({{1}, join, FlowEdgeKind::kTaken, 0});
  graph.values = {{EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}},
                  {EntryDefinition{ParameterEntry{1}}, ValueKinds::Language(), {}},
                  {PhiDefinition{join}, ValueKinds::Language(), {}}};
  const auto block = [&](ValueOperation op, std::optional<OperandRole> role, ValueId input,
                         std::uint8_t count, EdgeId first) {
    const auto id = static_cast<std::uint32_t>(graph.ops.size());
    graph.blocks.push_back({{id}, 1, first, count});
    graph.origins.push_back({{id}, {id}, {}});
    graph.ops.push_back({std::move(op), {id}, 0, {static_cast<std::uint32_t>(graph.uses.size())},
        role ? 1U : 0U, {}, LanguageEffect::kNone, LanguageEffect::kNone,
        ExceptionalCompletion::kImpossible, {id}});
    if (role) Append(graph, {OpId{id}, *role, ReadPurpose::kOperand, input});
  };
  block(ValueBranch{UnaryOperator::kToBoolean}, OperandRole::kCondition, {0}, 2, {0});
  if (split) block(ValueBranch{UnaryOperator::kToBoolean}, OperandRole::kCondition, {1}, 2, {2});
  block(ValueJump{}, {}, {}, 1, {split ? 4U : 2U});
  block(ValueReturn{}, OperandRole::kReturnValue, {2}, 0, {split ? 5U : 3U});
  Append(graph, {ValueId{2}, OperandRole::kPhiInput, ReadPurpose::kOperand, ValueId{0}, EdgeId{1}});
  if (split)
    Append(graph, {ValueId{2}, OperandRole::kPhiInput, ReadPurpose::kOperand, ValueId{1}, EdgeId{3}});
  Append(graph, {ValueId{2}, OperandRole::kPhiInput, ReadPurpose::kOperand, ValueId{wrong_input ? 0U : 1U},
      EdgeId{split ? 4U : 2U}});
  return graph;
}

void CheckJoinOperandCorrespondence() {
  using Error = ValueOperandCorrespondenceError;
  const ValueSourcePair parameters[]{{{0}, {0}}, {{1}, {1}}};
  const auto original = ReplicatedCase(false, false);
  const ValueArrivalCase left[]{{EdgeId{1}, 0}, {EdgeId{2}, 1}};
  // Physical edge order is irrelevant, and both split edges must agree.
  const ValueArrivalCase right[]{{EdgeId{4}, 1}, {EdgeId{1}, 0}, {EdgeId{3}, 1}};
  const ValueJoinPair joins[]{{{2}, {3}, left, right, 2}};
  const ValueOperandPair values[]{{ValueId{2}, ValueId{2}}};
  const auto lhs = std::get<ValueIdentities>(AnalyzeValueIdentities(original));
  Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(original)));
  for (const bool different : {false, true}) {
    const auto lowered = ReplicatedCase(true, different);
    Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(lowered)));
    const auto rhs = std::get<ValueIdentities>(AnalyzeValueIdentities(lowered));
    const auto verify = [&](std::span<const ValueJoinPair> layout) {
      return VerifyValueOperandCorrespondence({original, lhs.canonical}, {lowered, rhs.canonical},
          values, parameters, layout);
    };
    if (different) {
      Check(std::get<ValueOperandCorrespondenceFailure>(verify(joins)).kind == Error::kValue);
      continue;
    }
    Check(std::holds_alternative<std::uint64_t>(verify(joins)));
    const ValueJoinPair incomplete[]{{{2}, {3}, left, std::span(right).first(2), 2}};
    Check(std::get<ValueOperandCorrespondenceFailure>(verify(incomplete)).kind == Error::kUnpairedSource);
    const ValueArrivalCase shifted[]{{EdgeId{4}, 0}, {EdgeId{1}, 1}, {EdgeId{3}, 0}};
    const ValueJoinPair swapped[]{{{2}, {3}, left, shifted, 2}};
    Check(std::get<ValueOperandCorrespondenceFailure>(verify(swapped)).kind == Error::kValue);
  }

  const ValueArrivalCase entry[]{{{}, 0}, {EdgeId{0}, 1}};
  const ValueJoinPair loop[]{{{0}, {0}, entry, entry, 2}};
  for (const auto count : {2U, 200U, 201U, 402U}) {
    const auto graph = LoopPhis(count, PhiShape::kRing, true);
    Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(graph)));
    const auto ids = std::get<ValueIdentities>(AnalyzeValueIdentities(graph));
    const ValueOperandLayout layout{graph, ids.canonical};
    Check(std::holds_alternative<std::uint64_t>(VerifyValueOperandCorrespondence(layout, layout,
        values, parameters, loop)));
  }
}

void ReadOnlyParallelPhis() {
  std::uint64_t work_at_201 = 0;
  for (const auto count : {2U, 200U, 201U, 402U}) {
    for (const bool split : {false, true}) {
      auto graph = ReplicatedCase(split, false);
      const auto join = std::get<PhiDefinition>(graph.values[2].origin).block;
      const auto last = EdgeId{split ? 4U : 2U};
      for (std::uint32_t i = 1; i < count; ++i) {
        const ValueId phi{i + 2};
        const bool swapped = i + 1 == count;
        graph.values.push_back({PhiDefinition{join}, ValueKinds::Language(), {}});
        Append(graph, {phi, OperandRole::kPhiInput, ReadPurpose::kOperand,
            ValueId{swapped ? 0U : 1U}, last});
        if (split)
          Append(graph, {phi, OperandRole::kPhiInput, ReadPurpose::kOperand,
              ValueId{1}, EdgeId{3}});
        Append(graph, {phi, OperandRole::kPhiInput, ReadPurpose::kOperand,
            ValueId{swapped ? 1U : 0U}, EdgeId{1}});
      }
      Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(graph)));
      auto values = std::get<ValueIdentities>(AnalyzeValueIdentities(graph));
      const auto last_phi = ValueId{count + 1};
      Check(values.canonical[last_phi.value] == last_phi);
      std::vector<std::uint8_t> joined(graph.values.size());
      const auto result = CoalesceValuePhis(graph, values.canonical, joined);
      const auto work = std::get<std::uint64_t>(result);
      // The same arrival values in reverse use order are equivalent. At the
      // last phi their edge assignments are swapped, which is observable.
      for (std::uint32_t i = 2; i < last_phi.value; ++i)
        Check(values.canonical[i] == ValueId{2});
      Check(values.canonical[last_phi.value] == last_phi);
      Check(bool(joined[2]) == (count > 2) && !joined[last_phi.value]);
      Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(graph)));
      if (split) continue;
      if (count == 201) work_at_201 = work;
      if (count == 402) Check(work <= 3 * work_at_201);
    }
  }
}

void ForwardedParallelPhis() {
  const auto check = [](bool split, bool swapped, std::uint32_t joins) {
    auto graph = ReplicatedCase(split, false);
    const auto entry = std::get<PhiDefinition>(graph.values[2].origin).block;
    graph.values.push_back({PhiDefinition{entry}, ValueKinds::Language(), {}});
    Append(graph, {ValueId{3}, OperandRole::kPhiInput, ReadPurpose::kOperand,
        ValueId{swapped ? 1U : 0U}, EdgeId{1}});
    if (split) Append(graph, {ValueId{3}, OperandRole::kPhiInput, ReadPurpose::kOperand, ValueId{1}, EdgeId{3}});
    Append(graph, {ValueId{3}, OperandRole::kPhiInput, ReadPurpose::kOperand,
        ValueId{swapped ? 0U : 1U}, EdgeId{split ? 4U : 2U}});
    ValueId forwarded{3};
    for (std::uint32_t i = 0; i < joins; ++i) {
      const auto branch = WorkBlockId{static_cast<std::uint32_t>(graph.blocks.size() - 1)};
      const auto side = WorkBlockId{branch.value + 1}, join = WorkBlockId{side.value + 1};
      const auto direct = EdgeId{static_cast<std::uint32_t>(graph.edges.size())};
      auto& previous = graph.blocks.back();
      auto& terminator = graph.ops[previous.first_op.value];
      terminator.operation = ValueBranch{UnaryOperator::kToBoolean};
      graph.uses[terminator.first_use.value].role = OperandRole::kCondition;
      previous.first_edge = direct;
      previous.edge_count = 2;
      graph.edges.push_back({branch, join, FlowEdgeKind::kTaken, 0});
      graph.edges.push_back({branch, side, FlowEdgeKind::kFallthrough, 1});
      graph.edges.push_back({side, join, FlowEdgeKind::kTaken, 0});
      const auto add_block = [&](WorkBlockId id, ValueOperation operation, EdgeId edge, bool returns) {
        const OpId op{static_cast<std::uint32_t>(graph.ops.size())};
        graph.blocks.push_back({op, 1, edge, static_cast<std::uint8_t>(!returns)});
        graph.origins.push_back({{op.value}, {op.value}, {}});
        graph.ops.push_back({operation, id, 0, {static_cast<std::uint32_t>(graph.uses.size())}, returns ? 1U : 0U,
            {}, LanguageEffect::kNone, LanguageEffect::kNone, ExceptionalCompletion::kImpossible, {op.value}});
        return op;
      };
      add_block(side, ValueJump{}, {direct.value + 2}, false);
      const auto output = add_block(join, ValueReturn{}, {direct.value + 3}, true);
      const ValueId phi{static_cast<std::uint32_t>(graph.values.size())};
      graph.values.push_back({PhiDefinition{join}, ValueKinds::Language(), {}});
      Append(graph, {output, OperandRole::kReturnValue, ReadPurpose::kOperand, phi});
      Append(graph, {phi, OperandRole::kPhiInput, ReadPurpose::kOperand, ValueId{2}, direct});
      Append(graph, {phi, OperandRole::kPhiInput, ReadPurpose::kOperand, forwarded, EdgeId{direct.value + 2}});
      forwarded = phi;
    }
    Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(graph)));
    auto values = std::get<ValueIdentities>(AnalyzeValueIdentities(graph));
    Check(values.canonical[forwarded.value] == forwarded);
    std::vector<std::uint8_t> joined(graph.values.size());
    const auto work = CoalesceValuePhis(graph, values.canonical, joined);
    Check(values.canonical[forwarded.value] == (swapped ? forwarded : ValueId{2}));
    Check(bool(joined[2]) == !swapped);
    return std::get<std::uint64_t>(work);
  };
  for (const bool split : {false, true}) {
    check(split, true, 2);
    check(split, false, 2);
  }
  const auto small = check(false, false, 200), medium = check(false, false, 201);
  Check(check(false, false, 402) <= 3 * std::max(small, medium));
}
}  // namespace

void CheckPhiRows() {
  for (const std::uint32_t count : {2u, 200u, 201u, 402u}) {
    auto graph = LoopPhis(2, PhiShape::kRing);
    // Exercise indexing in isolation: two rows in opposite order. Interleave
    // unrelated targets so that dense edge IDs are not target-local slots.
    graph.edges.clear();
    for (std::uint32_t i = 0; i < count; ++i) {
      graph.edges.push_back({{0}, {0}, FlowEdgeKind::kTaken, 0});
      graph.edges.push_back({{0}, {1}, FlowEdgeKind::kFallthrough, 1});
    }
    for (std::uint32_t i = 1; i < count; ++i) {
      for (auto id : {2u, 3u})
        Append(graph, {ValueId{id}, OperandRole::kPhiInput, ReadPurpose::kOperand,
                       ValueId{0}, EdgeId{i * 2}, {}, {}, {}});
    }
    std::vector<std::uint32_t> reverse;
    for (std::uint32_t i = 2; i < graph.uses.size(); ++i)
      if (std::get<ValueId>(graph.uses[i].owner).value == 3) reverse.push_back(i);
    for (std::size_t i = 0; i < reverse.size() / 2; ++i)
      std::swap(graph.uses[reverse[i]].incoming, graph.uses[reverse[reverse.size() - 1 - i]].incoming);
    const auto indexed = IndexPhiEquationInputs(graph);
    const auto& rows = std::get<PhiEquationInputs>(indexed);
    for (auto id : {2u, 3u}) {
      const auto row = rows.ranges[id];
      Check(row.count == count + 1 && !rows.inputs[row.first].edge);
      for (std::uint32_t i = 0; i < count; ++i) {
        const auto& item = rows.inputs[row.first + i + 1];
        Check(item.phi == ValueId{id} && item.edge == EdgeId{i * 2});
        Check(std::get<EdgeId>(*graph.uses[item.use.value].incoming) == *item.edge);
      }
    }
    for (const auto bad : {0u, 1u, count * 2}) {
      graph.uses[reverse.front()].incoming = EdgeId{bad};
      Check(std::get<ValueSimplifyError>(IndexPhiEquationInputs(graph)) == ValueSimplifyError::kInvalidGraph);
    }
  }
}

int main() {
  CheckPhiRows();
  ReadOnlyIdentities();
  CheckOperandCorrespondence();
  CheckFrameDecisionCorrespondence();
  CheckBooleanPhiDecision();
  CheckJoinOperandCorrespondence();
  ReadOnlyParallelPhis();
  ForwardedParallelPhis();
  TrivialPhiInsideVaryingCycle();
  constexpr std::array<std::uint32_t, 4> kSizes{1, 200, 201, 4096};
  for (const auto count : kSizes) {
    for (const auto shape : {PhiShape::kChain, PhiShape::kRing}) {
      auto graph = LoopPhis(count, shape);
      Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(graph)));
      auto probe = graph;
      const auto collapsed = SimplifyPhis(probe);
      const auto* stats = std::get_if<PhiSimplifyStats>(&collapsed);
      Check(stats && stats->collapsed_values == count);
      constexpr std::uint64_t kWorkPerOccurrenceBound = 128;
      Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(probe)));
      const auto result = SimplifyValues(graph, {});
      const auto* batch = std::get_if<ValueSimplifyStats>(&result);
      Check(batch && batch->removed_phis == count && batch->removed_ops == 0);
      Check(std::get<ValueId>(graph.uses[1].operand) == ValueId{0});
      Check(graph.revision == IrRevision{1});
      Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(graph)));
    }
  }
  auto graph = LoopPhis(3, PhiShape::kRing, true);
  const auto retained = SimplifyValues(graph, {});
  const auto* stats = std::get_if<ValueSimplifyStats>(&retained);
  Check(stats && stats->replaced_uses == 0 && stats->removed_phis == 0);
  Check(graph.revision == IrRevision{0});
  graph = LoopPhis(1, PhiShape::kRing);
  graph.values[0].domain = ValueKinds::Defined();
  const auto refined = SimplifyValues(graph, {});
  Check(std::get<ValueSimplifyStats>(refined).removed_phis == 1);
  graph = LoopPhis(1, PhiShape::kRing);
  graph.values[kFirstPhi].domain = ValueKinds::Defined();
  const auto weaker = SimplifyPhis(graph);
  Check(std::get<PhiSimplifyStats>(weaker).collapsed_values == 0);
  graph = LoopPhis(1, PhiShape::kRing);
  // Deliberately malformed entry tests the SCC algorithm's no-anchor rule;
  // the full batch must reject this graph at its earlier flow boundary.
  Check(!ReplaceUse(graph, UseId{2}, ValueId{kFirstPhi}));
  const auto self = SimplifyPhis(graph);
  Check(std::get<PhiSimplifyStats>(self).collapsed_values == 0);
  Check(std::get<ValueSimplifyError>(SimplifyValues(graph, {})) ==
        ValueSimplifyError::kInvalidGraph);
}
