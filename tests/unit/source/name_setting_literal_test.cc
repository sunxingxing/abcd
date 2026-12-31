// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/function_values.h"
#include "../../support/analysis/ssa_fixture.h"
#include "../../../src/source/literal_plan.h"
#include "../../../src/source/function_tree.h"
#include "../../../src/source/tree_semantics.h"
#include <cstdlib>
#include <iostream>
#include <source_location>
namespace {
using namespace abcd::analysis;
using namespace abcd::source;
void Check(bool ok, std::source_location at = std::source_location::current()) {
  if (!ok) { std::cerr << "name-setting literal check at " << at.line() << '\n'; std::abort(); }
}
void StagedComputedProof(bool escape) {
  // The last selected field forces a native reconstruction of the whole
  // object, including the anonymous function stored under the dynamic key.
  using abcd::abc::Opcode;
  std::vector<std::uint8_t> bytes;
  const auto emit = [&](Opcode code, std::initializer_list<std::uint8_t> args = {}) {
    bytes.push_back(static_cast<std::uint8_t>(code));
    bytes.insert(bytes.end(), args);
  };
  constexpr std::uint8_t object = 0, key = 1, copy = 2, input = 3;
  emit(Opcode::kCREATEEMPTYOBJECT);
  emit(Opcode::kSTA_V8, {object});
  emit(Opcode::kLDA_V8, {input});
  emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {0, 0, 0});
  emit(Opcode::kSTA_V8, {key});
  emit(Opcode::kDEFINEFUNC_IMM8_ID16_IMM8, {1, 1, 0, 0});
  if (escape) emit(Opcode::kSTA_V8, {copy});
  emit(Opcode::kSTOWNBYVALUEWITHNAMESET_IMM8_V8_V8, {2, object, key});
  emit(Opcode::kLDA_V8, {input});
  emit(Opcode::kISTRUE);
  emit(Opcode::kJEQZ_IMM8, {5});
  emit(Opcode::kLDTRUE);
  emit(Opcode::kJMP_IMM8, {3});
  emit(Opcode::kLDFALSE);
  emit(Opcode::kSTOWNBYNAME_IMM8_ID16_V8, {3, 1, 0, object});
  emit(Opcode::kLDA_V8, {escape ? copy : object});
  emit(Opcode::kRETURN);
  const auto body = abcd::test::Body(bytes);
  const auto frame = std::get<abcd::abc::FrameLayout>(abcd::abc::BuildFrameLayout(3, 1, {}));
  RouteInputIdentity identity;
  identity.profile = abcd::abc::ProfileId::kDynamic1206;
  identity.contract = SourceContract::kLanguageSourceV10;
  const auto signature = std::get<FunctionInput>(FunctionInput::Build(
      identity, {200}, {100}, body, frame, InputCaptureMode::kClosed));
  const auto values = std::get<FunctionValues>(BuildFunctionValues(signature, body, frame));
  const auto& graph = values.graph;
  const std::vector<FunctionBinding> functions{{OpId{5}, {1}}};
  ArraySourceInput source;
  source.contract = identity.contract;
  const auto built = BuildEvaluationPlan(graph, IncomingCells::kReject, functions,
      {}, {}, {}, ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, source);
  if (escape) {
    Check(std::holds_alternative<EvaluationFailure>(built));
    return;
  }
  Check(std::holds_alternative<EvaluationPlan>(built));
  const auto& plan = std::get<EvaluationPlan>(built);
  Check(plan.literals && IsStagedLiteral(&*plan.literals, {6}) &&
      plan.operations[6].kind == EvaluationKind::kInitializer);
  const auto reject = [&](const ValueProgram& changed) {
    Check(std::holds_alternative<LiteralError>(VerifyLiteralPlan(
        changed, *plan.literals, {}, {}, {}, nullptr, nullptr, source.contract)));
  };
  auto wrong = graph;
  wrong.values[wrong.ops[5].result->value].first_use.reset();
  reject(wrong);
  wrong = graph;
  std::get<ValueFunctionCreation>(wrong.ops[5].operation).home_object = HomeObjectInput::kAccumulator;
  reject(wrong);
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  FunctionSyntax syntax{};
  syntax.identity = identity;
  syntax.callable = CallableKind::kFunction;
  syntax.strictness = Strictness::kStrict;
  syntax.names = {u"input", u"key", u"enabled"};
  syntax.parameters = {{NameId{0}, NameEvidence::kDebugRange}};
  std::vector<ExpressionConstant> constants(graph.ops.size());
  constants[3] = NameId{1};
  constants[13] = NameId{2};
  const ExpressionConstants resolved{constants, syntax.names.size()};
  auto constructed = BuildFunctionTree(graph, control, plan, syntax, resolved);
  Check(std::holds_alternative<ConstructedFunction>(constructed));
  auto& tree = std::get<ConstructedFunction>(constructed).tree;
  Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph, control, plan, tree, resolved)));
  Check(tree.properties.size() == 2 && tree.properties[0].name_setting == PropertyNameSetting::kPropertyKey);
  tree.properties[0].name_setting = PropertyNameSetting::kNone;
  Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, plan, tree, resolved)));
}
class Fixture {
 public:
  void Add(ValueOperation operation, bool result, std::initializer_list<std::pair<OperandRole, ValueOperand>> inputs) {
    const OpId id{static_cast<std::uint32_t>(graph.ops.size())};
    std::optional<ValueId> output;
    if (result) {
      output = ValueId{static_cast<std::uint32_t>(graph.values.size())};
      graph.values.push_back({OpResult{id}, ValueKinds::Language(), {}});
    }
    graph.origins.push_back({{id.value}, {id.value}, {}});
    graph.ops.push_back({operation, {0}, id.value, {static_cast<std::uint32_t>(graph.uses.size())},
        static_cast<std::uint32_t>(inputs.size()), output, LanguageEffect::kNone,
        LanguageEffect::kNone, ExceptionalCompletion::kImpossible, {id.value}});
    for (const auto& [role, operand] : inputs) {
      const UseId use{static_cast<std::uint32_t>(graph.uses.size())};
      OperandUse occurrence{id, role, ReadPurpose::kOperand, operand, {}, {}, {}, {}};
      if (const auto* value = std::get_if<ValueId>(&operand)) {
        auto& definition = graph.values[value->value];
        occurrence.next = definition.first_use;
        if (occurrence.next) graph.uses[occurrence.next->value].previous = use;
        definition.first_use = use;
      }
      graph.uses.push_back(occurrence);
    }
  }
  ValueProgram graph;
};
enum class ClosureHazard { kNone, kShared, kEnvironment, kHomeObject, kEscape };
ValueProgram ClosureLiteral(std::uint32_t fields, ClosureHazard hazard = ClosureHazard::kNone, bool computed = false, bool copies = false) {
  Fixture fixture;
  fixture.Add(ValueObjectAllocation{}, true, {});
  fixture.graph.ops.back().normal = fixture.graph.ops.back().before_throw = LanguageEffect::kAllocation;
  fixture.graph.ops.back().exceptional = ExceptionalCompletion::kMayThrow;
  std::optional<ValueId> first;
  for (std::uint32_t i = 0; i < fields; ++i) {
    fixture.Add(ValueFunctionCreation{CreationKind::kFunction, {1}, 0,
        hazard == ClosureHazard::kHomeObject ? HomeObjectInput::kAccumulator : HomeObjectInput::kCurrentFunction, 0}, true, {});
    auto& creation = fixture.graph.ops.back();
    creation.normal = creation.before_throw = LanguageEffect::kAllocation | LanguageEffect::kEnvironmentRead |
        LanguageEffect::kHeapRead | LanguageEffect::kModuleRead;
    creation.exceptional = ExceptionalCompletion::kMayThrow;
    auto callback = *creation.result;
    if (copies) {
      fixture.Add(ValueCopy{}, true, {{OperandRole::kInput, callback}});
      callback = *fixture.graph.ops.back().result;
    }
    if (!first) first = callback;
    if (hazard == ClosureHazard::kEscape) {
      fixture.Add(ValueNamedRead{{0}}, true, {{OperandRole::kBase, ValueId{0}}});
      fixture.graph.ops.back().normal = fixture.graph.ops.back().before_throw = LanguageEffect::kHeapRead | LanguageEffect::kUserCode;
      fixture.graph.ops.back().exceptional = ExceptionalCompletion::kMayThrow;
    }
    if (hazard == ClosureHazard::kEnvironment) {
      fixture.Add(ValueEnvironmentPop{}, false, {});
      fixture.graph.ops.back().normal = fixture.graph.ops.back().before_throw = LanguageEffect::kEnvironmentWrite;
    }
    if (computed) fixture.Add(ValueComputedOwnWrite{PropertyNameSetting::kPropertyKey}, false,
        {{OperandRole::kBase, ValueId{0}}, {OperandRole::kKey, abcd::analysis::IntegerLiteral{static_cast<std::int32_t>(i)}},
         {OperandRole::kStoredValue, hazard == ClosureHazard::kShared ? *first : callback}});
    else fixture.Add(ValueOwnWrite{OwnWriteKind::kStore, {i}, 0, PropertyNameSetting::kPropertyKey}, false,
        {{OperandRole::kBase, ValueId{0}}, {OperandRole::kStoredValue,
          hazard == ClosureHazard::kShared ? *first : callback}});
    fixture.graph.ops.back().normal = fixture.graph.ops.back().before_throw = LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite | LanguageEffect::kUserCode | LanguageEffect::kAllocation;
    fixture.graph.ops.back().exceptional = ExceptionalCompletion::kMayThrow;
  }
  fixture.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{0}}});
  fixture.graph.blocks = {{{0}, static_cast<std::uint32_t>(fixture.graph.ops.size()), {0}, 0}};
  return std::move(fixture.graph);
}
void Proof() {
  for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
    const auto graph = ClosureLiteral(count);
    const auto built = BuildLiteralPlan(graph);
    Check(std::holds_alternative<LiteralPlan>(built));
    const auto& plan = std::get<LiteralPlan>(built);
    Check(std::holds_alternative<std::uint64_t>(VerifyLiteralPlan(graph, plan)));
    auto missing = plan; missing.nested[1].reset();
    Check(std::holds_alternative<LiteralError>(VerifyLiteralPlan(graph, missing)));
    auto wrong = graph;
    std::get<ValueFunctionCreation>(wrong.ops[1].operation).home_object = HomeObjectInput::kAccumulator;
    Check(std::holds_alternative<LiteralError>(VerifyLiteralPlan(wrong, plan)));
    wrong = graph; wrong.ops[2].operation = ValueNamedWrite{{0}};
    Check(std::holds_alternative<LiteralError>(VerifyLiteralPlan(wrong, plan)));
    wrong = graph; wrong.ops[1].operation = ValueGlobalRead{GlobalLookup::kName, {0}};
    Check(std::holds_alternative<LiteralError>(VerifyLiteralPlan(wrong, plan)));
  }
  for (const auto hazard : {ClosureHazard::kShared, ClosureHazard::kEnvironment, ClosureHazard::kHomeObject, ClosureHazard::kEscape})
    Check(std::holds_alternative<LiteralError>(BuildLiteralPlan(ClosureLiteral(2, hazard))));

}
void ComputedDerivedClass() {
  constexpr auto contract = SourceContract::kLanguageSourceV10;
  for (const bool dynamic : {false, true}) {
    Fixture fixture;
    auto& graph = fixture.graph;
    graph.values.push_back({EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
    graph.values.push_back({EntryDefinition{ParameterEntry{1}}, ValueKinds::Language(), {}});
    fixture.Add(ValueObjectAllocation{}, true, {});
    graph.ops.back().normal = LanguageEffect::kAllocation;
    fixture.Add(ValueClassCreation{{0}, {1}, 0, 0}, true, {{OperandRole::kHeritage, ValueId{1}}});
    graph.uses.front().purpose = ReadPurpose::kProtocol;
    graph.ops.back().normal = graph.ops.back().before_throw =
        LanguageEffect::kHeapRead | LanguageEffect::kUserCode | LanguageEffect::kAllocation;
    graph.ops.back().exceptional = ExceptionalCompletion::kMayThrow;
    const auto key = dynamic ? ValueOperand{ValueId{0}} : ValueOperand{abcd::analysis::IntegerLiteral{7}};
    fixture.Add(ValueComputedOwnWrite{PropertyNameSetting::kPropertyKey}, false,
        {{OperandRole::kBase, ValueId{2}}, {OperandRole::kKey, key}, {OperandRole::kStoredValue, ValueId{3}}});
    graph.ops.back().normal = graph.ops.back().before_throw =
        LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite | LanguageEffect::kUserCode;
    graph.ops.back().exceptional = ExceptionalCompletion::kMayThrow;
    fixture.Add(ValueReturn{}, false, {{OperandRole::kReturnValue, ValueId{2}}});
    graph.blocks = {{{0}, 4, {0}, 0}};
    auto built = BuildLiteralPlan(graph, {}, {}, {}, nullptr, nullptr, contract);
    Check(std::holds_alternative<LiteralPlan>(built));
    auto& plan = std::get<LiteralPlan>(built);
    Check(HasLateComputedKey(&plan, {2}) == dynamic);
    const auto verify = [&] { return VerifyLiteralPlan(graph, plan, {}, {}, {}, nullptr, nullptr, contract); };
    Check(std::holds_alternative<std::uint64_t>(verify()));
    Check(std::holds_alternative<LiteralError>(
        BuildLiteralPlan(graph, {}, {}, {}, nullptr, nullptr, SourceContract::kLanguageSourceV9)));
    plan.late_computed_keys.resize(graph.ops.size());
    plan.late_computed_keys[2] = !dynamic;
    Check(std::holds_alternative<LiteralError>(verify()));
  }
}
void ComputedProof() {
  constexpr auto contract = SourceContract::kLanguageSourceV10;
  for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
    auto graph = ClosureLiteral(count, ClosureHazard::kNone, true);
    auto split = ClosureLiteral(count, ClosureHazard::kNone, true, true);
    split.blocks.clear();
    for (std::uint32_t i=0; i<split.ops.size(); ++i) {
      const auto last=i+1==split.ops.size();split.ops[i].block={i};split.ops[i].order=0;
      split.blocks.push_back({{i},1,{i},static_cast<std::uint8_t>(last?0:1)});
      if(!last)split.edges.push_back({{i},{i+1},FlowEdgeKind::kFallthrough,0});
    }
    Check(std::holds_alternative<LiteralPlan>(BuildLiteralPlan(split, {}, {}, {}, nullptr, nullptr, contract)));
    const auto build = [&]() {
      return BuildLiteralPlan(graph, {}, {}, {}, nullptr, nullptr, contract);
    };
    const auto built = build(); Check(std::holds_alternative<LiteralPlan>(built));
    const auto& plan = std::get<LiteralPlan>(built);
    const auto verify = [&](const ValueProgram& g, const LiteralPlan& p) {
      return VerifyLiteralPlan(g, p, {}, {}, {}, nullptr, nullptr, contract);
    };
    Check(std::holds_alternative<std::uint64_t>(verify(graph, plan)));
    Check(std::holds_alternative<LiteralError>(BuildLiteralPlan(graph, {}, {}, {}, nullptr, nullptr, SourceContract::kLanguageSourceV9)));
    auto wrong = graph;
    std::get<ValueComputedOwnWrite>(wrong.ops[2].operation).name_setting = PropertyNameSetting::kNone;
    Check(std::holds_alternative<LiteralError>(verify(wrong, plan)));
    wrong = graph; wrong.uses[wrong.ops[2].first_use.value+1].role = OperandRole::kStoredValue;
    Check(std::holds_alternative<LiteralError>(verify(wrong, plan)));
    wrong = graph; wrong.ops[2].operation = ValuePropertyWrite{};
    Check(std::holds_alternative<LiteralError>(verify(wrong, plan)));
    auto missing = plan; missing.nested[1].reset();
    Check(std::holds_alternative<LiteralError>(verify(graph, missing)));
  }
}
void TreeProof() {
  const auto graph = ClosureLiteral(2);
  const std::vector<FunctionBinding> functions{{OpId{1}, {1}}, {OpId{3}, {2}}};
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph, IncomingCells::kReject, functions));
  FunctionSyntax syntax{}; syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict;
  syntax.names = {u"first", u"second"};
  std::vector<ExpressionConstant> constants(graph.ops.size());
  constants[2] = NameId{0}; constants[4] = NameId{1};
  const ExpressionConstants resolved{constants, syntax.names.size()};
  const auto constructed = BuildFunctionTree(graph, control, evaluation, syntax, resolved);
  Check(std::holds_alternative<ConstructedFunction>(constructed));
  const auto& tree = std::get<ConstructedFunction>(constructed).tree;
  Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph, control, evaluation, tree, resolved)));
  auto wrong = tree; wrong.properties[0].name_setting = PropertyNameSetting::kNone;
  Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong, resolved)));
  wrong = tree; wrong.properties[0].key = {1};
  Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong, resolved)));
  wrong = tree; std::swap(wrong.properties[0].value, wrong.properties[1].value);
  Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong, resolved)));
  const auto computed_graph = ClosureLiteral(2, ClosureHazard::kNone, true);
  ArraySourceInput source; source.contract=SourceContract::kLanguageSourceV10;
  const auto computed_evaluation = BuildEvaluationPlan(computed_graph, IncomingCells::kReject, functions,
      {}, {}, {}, ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, source);
  Check(std::holds_alternative<EvaluationPlan>(computed_evaluation));
  syntax.identity.contract=source.contract;
  const auto computed_tree=BuildFunctionTree(computed_graph,control,std::get<EvaluationPlan>(computed_evaluation),syntax,resolved);
  Check(std::holds_alternative<ConstructedFunction>(computed_tree));
  const auto& actual=std::get<ConstructedFunction>(computed_tree).tree;
  const auto verify_tree=[&](const FunctionTree& t) {return VerifyTreeSemantics(computed_graph,control,std::get<EvaluationPlan>(computed_evaluation),t,resolved);};
  Check(std::holds_alternative<TreeSemantics>(verify_tree(actual)));
  wrong=actual; wrong.properties[0].computed_key.reset();
  Check(std::holds_alternative<TreeSemanticError>(verify_tree(wrong)));
  wrong=actual; std::swap(wrong.properties[0].computed_key,wrong.properties[1].computed_key);
  Check(std::holds_alternative<TreeSemanticError>(verify_tree(wrong)));
  wrong=actual; wrong.properties[0].name_setting=PropertyNameSetting::kNone;
  Check(std::holds_alternative<TreeSemanticError>(verify_tree(wrong)));

}

}
int main() { ComputedDerivedClass(); StagedComputedProof(false); StagedComputedProof(true); Proof(); ComputedProof(); TreeProof(); }
