// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../support/source/numbered_name.h"
#include "../../../src/source/logical_regions.h"
#include "../../../src/source/literal_arm_view.h"
#include "../../../src/source/evaluation_liveness.h"
#include "../../../src/source/instruction_sources.h"
#include "../../../src/source/function_tree.h"
#include "../../../src/source/call_plan.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/family_print.h"
#include "../../../src/source/tree_checks.h"
#include <sstream>
#include <nlohmann/json.hpp>
#include "../../support/analysis/ssa_fixture.h"
#include "../../support/instruction_positions.h"
#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_simplify.h"

using namespace abcd;
using namespace abcd::source;
using abcd::test::Check;
namespace {
analysis::ValueProgram Import(const std::vector<std::uint8_t>& bytes, std::uint32_t locals, std::optional<FunctionInput>* input = nullptr,
    abcd::abc::ProfileId profile = abcd::abc::ProfileId::kDynamic1206,
    analysis::CallResultValues calls = analysis::CallResultValues::kUnknown) {
  const auto body = test::Body(bytes);
  using namespace analysis;
  const auto method_result = BuildSemanticMethod(body, profile, locals + 1);
  Check(std::holds_alternative<SemanticMethod>(method_result));
  const auto& method = std::get<SemanticMethod>(method_result);
  const auto proof_result = VerifySemanticSource(body, method, locals, 1, CapturedValues::kReject,
      {}, ClosureWrites::kUnknown, {}, calls);
  Check(std::holds_alternative<SemanticProof>(proof_result));
  const auto& proof = std::get<SemanticProof>(proof_result);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(locals, 1, {false, false, false, false}));
  if (input) {
    RouteInputIdentity identity{}; identity.profile = profile;
    *input = std::get<FunctionInput>(FunctionInput::Build(identity, {}, {}, body, frame, InputCaptureMode::kClosed));
  }
  auto imported = ImportNormalValues(body, method, proof, frame);
  Check(std::holds_alternative<ValueProgram>(imported));
  auto graph = std::get<ValueProgram>(std::move(imported));
  Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph, graph.revision)));
  return graph;
}
analysis::ValueProgram OptionalAccess(bool observable_fallback = false, unsigned count = 1, bool distinct_fallback = false, bool corridor_effect = false, bool header_effect = false, bool discarded = false, bool fallback_parameter = false) {
  // Two strict nullish checks share one undefined-producing arm. This is the
  // real optional-access CFG shape, independent of UI classes/captures.
  std::vector<std::uint8_t> bytes{0x01, 0x27, 0, 1, 0x4f, 0,
      0x00, 0x27, 0, 1, 0x4f, 0, 0x4d, 0};
  const auto fallback = bytes.size();
  if (fallback_parameter) bytes.insert(bytes.end(), {0x60, 1});
  else bytes.push_back(0x00);
  if (observable_fallback) bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kDEBUGGER));
  const auto skip = bytes.size(); bytes.insert(bytes.end(), {0x4d, 0});
  const auto null_fallback = bytes.size();
  if (distinct_fallback) bytes.insert(bytes.end(), {0x01, 0x4d, 0});
  const auto read = bytes.size(); bytes.insert(bytes.end(), {0x60, 1, 0x42, 0, 0, 0});
  const auto join = bytes.size(); if (!discarded) bytes.insert(bytes.end(), {0x61, 1});
  bytes[5] = static_cast<std::uint8_t>((distinct_fallback ? null_fallback : fallback) - 4);
  bytes[11] = static_cast<std::uint8_t>(fallback - 10);
  bytes[13] = static_cast<std::uint8_t>(read - 12);
  bytes[skip + 1] = static_cast<std::uint8_t>(join - skip);
  if (distinct_fallback) bytes[null_fallback + 2] = static_cast<std::uint8_t>(join - null_fallback - 1);
  if (corridor_effect) {
    bytes.insert(bytes.begin() + 12, static_cast<std::uint8_t>(abc::Opcode::kDEBUGGER));
    ++bytes[5]; ++bytes[11];
  }
  if (header_effect) {
    bytes.insert(bytes.begin() + 6, static_cast<std::uint8_t>(abc::Opcode::kDEBUGGER));
    ++bytes[5];
  }
  std::vector<std::uint8_t> chain;
  for (unsigned i = 0; i < count; ++i) chain.insert(chain.end(), bytes.begin(), bytes.end());
  if (discarded) chain.insert(chain.end(), {0x00, 0x64});
  else chain.insert(chain.end(), {0x60, 1, 0x64});
  return Import(chain, 1);
}
analysis::ValueProgram NestedSelections(unsigned count) {
  std::vector<std::uint8_t> bytes;
  std::vector<std::size_t> exits;
  for (unsigned i = 0; i < count; ++i) {
    bytes.insert(bytes.end(), {0x00, 0x27, 0, 1});
    const auto branch = bytes.size(); bytes.insert(bytes.end(), {0x51, 0, 0x00});
    exits.push_back(bytes.size());
    bytes.insert(bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM16), 0, 0});
    bytes[branch + 1] = static_cast<std::uint8_t>(bytes.size() - branch);
  }
  bytes.insert(bytes.end(), {0x60, 1, 0x42, 0, 0, 0});
  const auto join = bytes.size(); bytes.push_back(0x64);
  for (const auto exit : exits) {
    Check(join - exit <= INT16_MAX);
    const auto delta = static_cast<std::uint16_t>(join - exit);
    bytes[exit + 1] = static_cast<std::uint8_t>(delta);
    bytes[exit + 2] = static_cast<std::uint8_t>(delta >> 8);
  }
  return Import(bytes, 1);
}
analysis::ValueProgram ConditionalDiamond(bool negate = false, unsigned count = 1, bool barrier = false, bool raw_predicate = false) {
  // value.probe ? value.items : [], with two independently evaluated arms.
  std::vector<std::uint8_t> bytes{0x60, 1, 0x42, 0, 0, 0, 0xfb, 0x13, 0,
      static_cast<std::uint8_t>(negate ? 0x51 : 0x4f), 10,
      0x60, 1, 0x42, 0, 1, 0, 0x4d, 4, 0x05, 0, 0x64};
  if (barrier) {
    bytes.insert(bytes.begin() + 17, static_cast<std::uint8_t>(abc::Opcode::kDEBUGGER));
    ++bytes[10];
  }
  if (raw_predicate) bytes.erase(bytes.begin() + 6, bytes.begin() + 9);
  if (count == 1) return Import(bytes, 1);
  bytes.pop_back();
  bytes.insert(bytes.end(), {0x61, 0, 0x60, 1, 0x42, 0, 1, 0,
      static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, 1, 0});
  std::vector<std::uint8_t> repeated;
  for (unsigned i = 0; i < count; ++i) repeated.insert(repeated.end(), bytes.begin(), bytes.end());
  repeated.push_back(0x64);
  return Import(repeated, 1);
}
analysis::ValueProgram ForwardedSelection(unsigned count = 1, bool barrier = false,
    abc::ProfileId profile = abc::ProfileId::kDynamic1206,
    std::optional<FunctionInput>* input = nullptr, bool late_method = false) {
  // Separate inner/outer joins: value.items(value.probe
  //     ? (value.other ? value.probe : []) : []). The inner phi crosses
  // only its empty join before becoming one input of the outer phi.
  std::vector<std::uint8_t> bytes;
  const std::vector<std::uint8_t> method{0x60, 3, 0x42, 0, 1, 0, 0x61, 0};
  for (unsigned i = 0; i < count; ++i) {
    if (!late_method) bytes.insert(bytes.end(), method.begin(), method.end());
    bytes.insert(bytes.end(), {0x60, 3, 0x42, 0, 0, 0, 0xfb, 0x13, 0});
    const auto outer = bytes.size(); bytes.insert(bytes.end(), {0x4f, 0});
    bytes.insert(bytes.end(), {0x60, 3, 0x42, 0, 2, 0, 0xfb, 0x13, 0});
    const auto inner = bytes.size(); bytes.insert(bytes.end(), {0x4f, 0});
    bytes.insert(bytes.end(), {0x60, 3, 0x42, 0, 0, 0});
    const auto inner_jump = bytes.size(); bytes.insert(bytes.end(), {0x4d, 0});
    bytes[inner + 1] = static_cast<std::uint8_t>(bytes.size() - inner);
    bytes.insert(bytes.end(), {0x05, 0});
    bytes[inner_jump + 1] = static_cast<std::uint8_t>(bytes.size() - inner_jump);
    if (barrier) bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kDEBUGGER));
    const auto outer_jump = bytes.size(); bytes.insert(bytes.end(), {0x4d, 0});
    bytes[outer + 1] = static_cast<std::uint8_t>(bytes.size() - outer);
    bytes.insert(bytes.end(), {0x05, 0});
    bytes[outer_jump + 1] = static_cast<std::uint8_t>(bytes.size() - outer_jump);
    bytes.insert(bytes.end(), {0x61, 1});
    if (late_method) bytes.insert(bytes.end(), method.begin(), method.end());
    bytes.insert(bytes.end(), {0x60, 0,
        static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, 3, 1});
  }
  bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kRETURN));
  return Import(bytes, 3, input, profile);
}
analysis::ValueProgram ConditionalCall(bool method_first) {
  const std::vector<std::uint8_t> method{0x60, 3, 0x42, 0, 1, 0, 0x61, 0};
  std::vector<std::uint8_t> bytes;
  if (method_first) bytes.insert(bytes.end(), method.begin(), method.end());
  const std::vector<std::uint8_t> select{0x60, 3, 0x42, 0, 0, 0, 0xfb, 0x13, 0,
      0x4f, 10, 0x60, 3, 0x42, 0, 0, 0, 0x4d, 4, 0x05, 0, 0x61, 1};
  bytes.insert(bytes.end(), select.begin(), select.end());
  if (!method_first) bytes.insert(bytes.end(), method.begin(), method.end());
  bytes.insert(bytes.end(), {0x60, 0, static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, 3, 1, 0x64});
  return Import(bytes, 3);
}
analysis::ValueProgram ConditionalLiteralCall(bool getter = false, bool barrier = false,
    unsigned count = 1, abc::ProfileId profile = abc::ProfileId::kDynamic1206,
    std::optional<FunctionInput>* input = nullptr, bool retained = false) {
  // Read the method before the branch, then initialize a fresh buffered object
  // in only the selected arm. Its field RHS may itself be a nested allocation
  // or a getter that replaces the method. Neither reference may be reread.
  std::vector<std::uint8_t> bytes;
  const auto emit = [&](abc::Opcode opcode) {
    const auto wire = static_cast<std::uint16_t>(opcode);
    bytes.push_back(static_cast<std::uint8_t>(wire));
    if (wire > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(wire >> 8));
  };
  for (unsigned i = 0; i < count; ++i) {
    bytes.insert(bytes.end(), {0x60, 3, 0x42, 0, 1, 0, 0x61, 0,
        0x60, 3, 0x42, 0, 0, 0});
    if (retained) bytes.insert(bytes.end(), {0x61, 1});
    bytes.insert(bytes.end(), {0xfb, 0x13, 0});
    const auto branch = bytes.size(); bytes.insert(bytes.end(), {0x4f, 0});
    const auto arm = [&](bool taken) {
      bytes.insert(bytes.end(), {0x07, 0, 0, 0, 0x61, 2});
      if (getter) bytes.insert(bytes.end(), {0x60, 3, 0x42, 0, static_cast<std::uint8_t>(taken ? 2 : 0), 0});
      else bytes.insert(bytes.end(), {0x05, 0});
      emit(abc::Opcode::kDEFINEFIELDBYNAME_IMM8_ID16_V8);
      bytes.insert(bytes.end(), {0, 0, 0, 2});
      if (barrier) emit(abc::Opcode::kDEBUGGER);
      bytes.insert(bytes.end(), {0x60, 2});
    };
    arm(false); const auto jump = bytes.size(); bytes.insert(bytes.end(), {0x4d, 0});
    bytes[branch + 1] = static_cast<std::uint8_t>(bytes.size() - branch);
    if (retained) bytes.insert(bytes.end(), {0x60, 1}); else arm(true); bytes[jump + 1] = static_cast<std::uint8_t>(bytes.size() - jump);
    bytes.insert(bytes.end(), {0x61, 1, 0x60, 0});
    emit(abc::Opcode::kCALLTHIS1_IMM8_V8_V8); bytes.insert(bytes.end(), {0, 3, 1});
  }
  bytes.push_back(0x64);
  return Import(bytes, 3, input, profile);
}
analysis::ValueProgram DecisionCall(unsigned count = 1, bool barrier = false,
    abcd::abc::ProfileId profile = abcd::abc::ProfileId::kDynamic1206,
    std::optional<FunctionInput>* input = nullptr) {
  // The getter precedes a short-circuit predicate and a shared fallback arm:
  // value.items(value.probe && value.other ? value.probe : value.other).
  std::vector<std::uint8_t> code;
  for (unsigned i = 0; i < count; ++i) {
    code.insert(code.end(), {0x60, 3, 0x42, 0, 1, 0, 0x61, 0,
        0x60, 3, 0x42, 0, 0, 0, 0xfb, 0x13, 0});
    const auto first = code.size(); code.insert(code.end(), {0x4f, 0});
    if (barrier) code.push_back(static_cast<std::uint8_t>(abc::Opcode::kDEBUGGER));
    code.insert(code.end(), {0x60, 3, 0x42, 0, 2, 0, 0xfb, 0x13, 0});
    const auto second = code.size(); code.insert(code.end(), {0x4f, 0});
    code.insert(code.end(), {0x60, 3, 0x42, 0, 0, 0, 0x61, 1});
    const auto jump = code.size(); code.insert(code.end(), {0x4d, 0});
    const auto fallback = code.size();
    code.insert(code.end(), {0x60, 3, 0x42, 0, 2, 0, 0x61, 1});
    code[first + 1] = static_cast<std::uint8_t>(fallback - first);
    code[second + 1] = static_cast<std::uint8_t>(fallback - second);
    code[jump + 1] = static_cast<std::uint8_t>(code.size() - jump);
    code.insert(code.end(), {0x60, 0, static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, 3, 1});
  }
  code.push_back(0x64);
  return Import(code, 3, input, profile);
}
std::string ArrayDecision(bool split, bool renamed, bool barrier) {
  using namespace analysis;
  // The private spread destination and its cursor exist before both tests.
  // Only the second test evaluates the discarded property read. Both false
  // paths select the same empty iterable, before the one original spread.
  constexpr std::uint8_t locals = 3, parameter = locals, selected = 2;
  const std::uint8_t array = renamed ? 1 : 0, cursor = 1 - array;
  std::vector<std::uint8_t> code;
  const auto emit = [&](abc::Opcode opcode, std::initializer_list<std::uint8_t> args = {}) {
    const auto wire = static_cast<std::uint16_t>(opcode);
    code.push_back(static_cast<std::uint8_t>(wire));
    if (wire > UINT8_MAX) code.push_back(static_cast<std::uint8_t>(wire >> 8));
    code.insert(code.end(), args);
  };
  const auto read = [&](std::uint8_t field) {
    emit(abc::Opcode::kLDA_V8, {parameter});
    emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16, {0, field, 0});
  };
  const auto test = [&](std::uint8_t field) {
    read(field);
    emit(abc::Opcode::kCALLRUNTIME_ISFALSE_PREF_IMM8, {0});
    const auto branch = code.size();
    emit(abc::Opcode::kJNEZ_IMM8, {0});
    return branch;
  };
  emit(abc::Opcode::kLDAI_IMM32, {0, 0, 0, 0});
  emit(abc::Opcode::kSTA_V8, {cursor});
  emit(abc::Opcode::kCREATEEMPTYARRAY_IMM8, {0});
  emit(abc::Opcode::kSTA_V8, {array});
  const auto first = test(0);
  if (barrier) emit(abc::Opcode::kDEBUGGER);
  read(1);
  if (split) emit(abc::Opcode::kJMP_IMM8, {2});
  const auto second = test(2);
  read(3);
  emit(abc::Opcode::kSTA_V8, {selected});
  const auto skip = code.size();
  emit(abc::Opcode::kJMP_IMM8, {0});
  for (const auto branch : {first, second})
    code[branch + 1] = static_cast<std::uint8_t>(code.size() - branch);
  emit(abc::Opcode::kCREATEEMPTYARRAY_IMM8, {0});
  emit(abc::Opcode::kSTA_V8, {selected});
  code[skip + 1] = static_cast<std::uint8_t>(code.size() - skip);
  emit(abc::Opcode::kLDA_V8, {selected});
  emit(abc::Opcode::kSTARRAYSPREAD_V8_V8, {array, cursor});
  emit(abc::Opcode::kLDA_V8, {array});
  emit(abc::Opcode::kRETURN);

  const auto graph = Import(code, locals);
  FunctionSyntax syntax{};
  syntax.callable = CallableKind::kFunction;
  syntax.strictness = Strictness::kStrict;
  syntax.names = {u"ports", u"first", u"observe", u"second", u"items"};
  syntax.parameters = {{NameId{0}, NameEvidence::kDebugRange}};
  std::vector<ExpressionConstant> constants(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i)
    if (const auto* field = std::get_if<ValueNamedRead>(&graph.ops[i].operation))
      constants[i] = NameId{field->name.value + 1};
  const ExpressionConstants view{constants, syntax.names.size()};
  const auto planned = BuildEvaluationPlan(graph, IncomingCells::kReject, {}, {}, {}, {},
      ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {syntax.identity.contract, view, syntax.names});
  if (barrier && std::holds_alternative<EvaluationFailure>(planned)) return {};
  Check(std::holds_alternative<EvaluationPlan>(planned));
  const auto& plan = std::get<EvaluationPlan>(planned);
  Check(HasArraySelections(plan) == !barrier);
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto built = BuildFunctionTree(graph, control, plan, syntax, view);
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph, control, plan, tree, view)));
  auto family = std::get<ConstructedFamily>(BuildFunctionFamily({{tree, {}, {}}}, tree.owner));
  std::ostringstream output;
  Check(std::holds_alternative<PrintedFamilyDraft>(PrintFamilyDraft(family, output)));
  return output.str();
}
struct DecisionBytes {
  void Emit(abc::Opcode opcode, std::initializer_list<std::uint8_t> operands = {}) {
    const auto wire = static_cast<std::uint16_t>(opcode);
    bytes.push_back(static_cast<std::uint8_t>(wire));
    if (wire > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(wire >> 8));
    bytes.insert(bytes.end(), operands);
  }
  void Read(std::uint8_t object, std::uint8_t property) {
    Emit(abc::Opcode::kLDA_V8, {object});
    Emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16, {0, property, 0});
  }
  std::size_t Jump(abc::Opcode opcode = abc::Opcode::kJMP_IMM8) {
    const auto site = bytes.size();
    Emit(opcode, {0});
    return site;
  }
  void Bind(std::size_t site) {
    Check(bytes.size() - site <= INT8_MAX);
    bytes[site + 1] = static_cast<std::uint8_t>(bytes.size() - site);
  }
  std::size_t Test() {
    Emit(abc::Opcode::kCALLRUNTIME_ISFALSE_PREF_IMM8, {0});
    return Jump(abc::Opcode::kJNEZ_IMM8);
  }
  std::vector<std::uint8_t> bytes;
};
void ClosedSelectionPrefix(bool member) {
  // "prefix" + source.pick(source.ready ? "yes" : "no"). The prefix
  // belongs to the addition outside the selected argument's call.
  using namespace analysis;
  using abc::Opcode;
  DecisionBytes code;
  constexpr std::uint8_t prefix = 0, method = 1, argument = 2, source = 3;
  code.Emit(Opcode::kLDA_STR_ID16, {0, 0});
  code.Emit(Opcode::kSTA_V8, {prefix});
  if (member) {
    code.Read(source, 0);
    code.Emit(Opcode::kSTA_V8, {method});
  }
  code.Read(source, 1);
  const auto fallback = code.Test();
  code.Emit(Opcode::kLDA_STR_ID16, {1, 0});
  const auto selected = code.Jump();
  code.Bind(fallback);
  code.Emit(Opcode::kLDA_STR_ID16, {2, 0});
  code.Bind(selected);
  code.Emit(Opcode::kSTA_V8, {argument});
  code.Emit(Opcode::kLDA_V8, {member ? method : source});
  if (member) code.Emit(Opcode::kCALLTHIS1_IMM8_V8_V8, {0, source, argument});
  else code.Emit(Opcode::kCALLARG1_IMM8_V8, {0, argument});
  code.Emit(Opcode::kADD2_IMM8_V8, {0, prefix});
  code.Emit(Opcode::kRETURN);
  const auto graph = Import(code.bytes, source, nullptr, abc::ProfileId::kDynamic1206, CallResultValues::kLanguage);
  auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(graph, IncomingCells::kReject));
  Check(!plan.closed_expressions.empty() && plan.closed_expressions.front() &&
      plan.closed_expressions.front() == plan.operations.front().consumer);
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, plan)));
  FunctionSyntax syntax{};
  syntax.callable = CallableKind::kFunction;
  syntax.strictness = Strictness::kStrict;
  syntax.names = {u"source", u"pick", u"ready"};
  syntax.texts = {u"prefix", u"yes", u"no"};
  syntax.parameters = {{NameId{0}, NameEvidence::kDebugRange}};
  std::vector<ExpressionConstant> constants(graph.ops.size());
  std::optional<std::size_t> getter;
  std::uint32_t text = 0;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (std::holds_alternative<ValueString>(graph.ops[i].operation)) constants[i] = TextId{text++};
    if (const auto* field = std::get_if<ValueNamedRead>(&graph.ops[i].operation)) {
      constants[i] = NameId{field->name.value + 1};
      getter = i;
    }
  }
  const ExpressionConstants view{constants, syntax.names.size(), syntax.texts.size()};
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto built = BuildFunctionTree(graph, control, plan, syntax, view);
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph, control, plan, tree, view)));
  // The property read has a single consumer too, but can throw or run a getter.
  Check(getter && plan.operations[*getter].consumer && !plan.closed_expressions[*getter]);
  plan.closed_expressions[*getter] = plan.operations[*getter].consumer;
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, plan)));
}
void SavedSpreadPredicate(bool copy) {
  // The member lookup precedes the selection in its argument. The same
  // call supplies the saved value tested by the final logical expression.
  using namespace analysis;
  using abc::Opcode;
  DecisionBytes code;
  constexpr std::uint8_t method = 0, items = 1, array = 2, cursor = 3, saved = 4, source = 5;
  code.Emit(Opcode::kLDAI_IMM32, {0, 0, 0, 0});
  code.Emit(Opcode::kSTA_V8, {cursor});
  code.Read(source, 0);
  code.Emit(Opcode::kSTA_V8, {method});
  code.Read(source, 1);
  const auto fallback = code.Test();
  code.Read(source, 2);
  const auto selected = code.Jump();
  code.Bind(fallback);
  code.Emit(Opcode::kCREATEEMPTYARRAY_IMM8, {0});
  code.Bind(selected);
  code.Emit(Opcode::kSTA_V8, {items});
  code.Read(items, 3);
  code.Emit(Opcode::kCALLTHIS0_IMM8_V8, {0, items});
  code.Emit(Opcode::kSTA_V8, {items});
  code.Emit(Opcode::kCREATEEMPTYARRAY_IMM8, {1});
  code.Emit(Opcode::kSTA_V8, {array});
  code.Emit(Opcode::kLDA_V8, {items});
  code.Emit(Opcode::kSTARRAYSPREAD_V8_V8, {array, cursor});
  code.Emit(Opcode::kLDA_V8, {method});
  code.Emit(Opcode::kCALLTHIS1_IMM8_V8_V8, {0, source, array});
  code.Emit(Opcode::kSTA_V8, {saved});
  if (copy) code.Emit(Opcode::kLDA_V8, {saved});
  const auto missing = code.Test();
  code.Emit(Opcode::kLDA_V8, {saved});
  const auto end = code.Jump();
  code.Bind(missing);
  code.Read(source, 4);
  code.Bind(end);
  code.Emit(Opcode::kRETURN);
  const auto graph = Import(code.bytes, source, nullptr, abc::ProfileId::kDynamic1206, CallResultValues::kLanguage);
  std::vector<ExpressionConstant> constants(graph.ops.size());
  FunctionSyntax syntax{};
  syntax.callable = CallableKind::kFunction;
  syntax.strictness = Strictness::kStrict;
  syntax.names = {u"source", u"pick", u"ready", u"items", u"values", u"other"};
  syntax.parameters = {{NameId{0}, NameEvidence::kDebugRange}};
  for (std::size_t i = 0; i < graph.ops.size(); ++i)
    if (const auto* field = std::get_if<ValueNamedRead>(&graph.ops[i].operation))
      constants[i] = NameId{field->name.value + 1};
  const ExpressionConstants view{constants, syntax.names.size()};
  const auto result = BuildEvaluationPlan(graph, IncomingCells::kReject, {}, {}, {}, {},
      ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {syntax.identity.contract, view, syntax.names});
  Check(std::holds_alternative<EvaluationPlan>(result));
  const auto& plan = std::get<EvaluationPlan>(result);
  Check(plan.logical_reference_routes.size() == 1);
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, plan)));
  const auto call = plan.logical_reference_routes.front().call;
  Check(plan.operations[call.value].kind == EvaluationKind::kPredicateSnapshot);
  auto stale = plan;
  for (std::size_t i = 0; i < graph.ops.size(); ++i)
    if (std::holds_alternative<ValueArrayAllocation>(graph.ops[i].operation) &&
        plan.operations[i].kind == EvaluationKind::kInline)
      stale.operations[i].consumer = graph.ops[call.value].first_use;
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, stale)));
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto built = BuildFunctionTree(graph, control, plan, syntax, view);
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph, control, plan, tree, view)));
}
void NestedSpreadSelection(bool barrier, unsigned spread_depth) {
  using namespace analysis;
  using abc::Opcode;
  DecisionBytes code;
  constexpr std::uint8_t outer = 0, child = 1, index = 2, choice = 3, first_object = 4;
  const std::uint8_t argument = first_object + spread_depth;
  const auto condition = [&] {
    code.Emit(Opcode::kLDA_V8, {argument});
    return code.Test();
  };
  for (std::uint8_t object = first_object; object < argument; ++object) {
    // The spread snapshots the target before its next field. Restoring
    // that allocation must leave normal array selections in their own domain.
    code.Emit(Opcode::kCREATEEMPTYOBJECT);
    code.Emit(Opcode::kSTA_V8, {object});
    code.Emit(Opcode::kLDA_V8, {argument});
    code.Emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {0, 0, 0});
    code.Emit(Opcode::kCOPYDATAPROPERTIES_V8, {object});
    code.Emit(Opcode::kSTA_V8, {object});
  }
  code.Emit(Opcode::kLDAI_IMM32, {0, 0, 0, 0});
  code.Emit(Opcode::kSTA_V8, {index});
  code.Emit(Opcode::kCREATEEMPTYARRAY_IMM8, {0});
  code.Emit(Opcode::kSTA_V8, {outer});
  const auto nested = condition();
  code.Emit(Opcode::kCREATEEMPTYARRAY_IMM8, {0});
  const auto done = code.Jump();
  code.Bind(nested);
  const auto other = condition();
  code.Emit(Opcode::kCREATEEMPTYARRAY_IMM8, {0});
  const auto join = code.Jump();
  code.Bind(other);
  code.Emit(Opcode::kCREATEEMPTYARRAY_IMM8, {0});
  code.Bind(join);
  code.Emit(Opcode::kSTA_V8, {choice});
  if (barrier) code.Emit(Opcode::kDEBUGGER);
  code.Emit(Opcode::kCREATEEMPTYARRAY_IMM8, {0});
  code.Emit(Opcode::kSTA_V8, {child});
  code.Emit(Opcode::kLDA_V8, {choice});
  code.Emit(Opcode::kSTARRAYSPREAD_V8_V8, {child, index});
  code.Emit(Opcode::kLDA_V8, {child});
  code.Bind(done);
  code.Emit(Opcode::kSTARRAYSPREAD_V8_V8, {outer, index});
  code.Emit(Opcode::kLDA_V8, {outer});
  for (auto object = argument; object > first_object;) {
    --object;
    code.Emit(Opcode::kDEFINEFIELDBYNAME_IMM8_ID16_V8, {0, 0, 0, object});
    code.Emit(Opcode::kLDA_V8, {object});
  }
  code.Emit(Opcode::kRETURN);
  const auto graph = Import(code.bytes, argument);
  const std::vector<std::u16string> names{u"condition"};
  std::vector<ExpressionConstant> constants(graph.ops.size());
  const ExpressionConstants view{constants, names.size()};
  auto built = BuildEvaluationPlan(graph, IncomingCells::kReject, {}, {}, {}, {},
      ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {FunctionSyntax{}.identity.contract, view, names});
  if (barrier) {
    Check(std::holds_alternative<EvaluationFailure>(built));
    return;
  }
  Check(std::holds_alternative<EvaluationPlan>(built));
  const auto& plan = std::get<EvaluationPlan>(built);
  Check(HasArraySelections(plan));
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, plan)));
}
void ArraySelectionPrefix() {
  using namespace analysis;
  using abc::Opcode;
  // The second element has an inner selection in its condition. The array
  // route starts at the first element and needs that later prefix up front.
  DecisionBytes code;
  constexpr std::uint8_t array = 0, cursor = 1, input = 2;
  code.Emit(Opcode::kLDAI_IMM32, {1, 0, 0, 0});
  code.Emit(Opcode::kSTA_V8, {cursor});
  code.Emit(Opcode::kCREATEEMPTYARRAY_IMM8, {0});
  code.Emit(Opcode::kSTA_V8, {array});
  const auto element = [&](std::optional<std::size_t> prior = {}) {
    const auto other = code.Test();
    code.Read(input, 0);
    const auto end = code.Jump();
    code.Bind(other);
    if (prior) code.Bind(*prior);
    code.Read(input, 2);
    code.Bind(end);
    if (prior) code.Emit(Opcode::kSTARRAYSPREAD_V8_V8, {array, cursor});
    else code.Emit(Opcode::kSTOWNBYINDEX_IMM8_V8_IMM16, {0, array, 0, 0});
  };
  code.Read(input, 0);
  element();
  code.Read(input, 1);
  const auto outer = code.Test();
  code.Read(input, 2);
  const auto inner = code.Test();
  code.Emit(Opcode::kLDTRUE);
  const auto done = code.Jump();
  code.Bind(inner);
  code.Emit(Opcode::kLDFALSE);
  code.Bind(done);
  element(outer);
  code.Emit(Opcode::kLDA_V8, {array});
  code.Emit(Opcode::kRETURN);
  const auto graph = Import(code.bytes, input);
  const std::vector<std::u16string> names{u"first", u"second", u"third"};
  std::vector<ExpressionConstant> constants(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i)
    if (const auto* field = std::get_if<ValueNamedRead>(&graph.ops[i].operation))
      constants[i] = NameId{field->name.value};
  const ExpressionConstants view{constants, names.size()};
  auto built = BuildEvaluationPlan(graph, IncomingCells::kReject, {}, {}, {}, {},
      ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {FunctionSyntax{}.identity.contract, view, names});
  Check(std::holds_alternative<EvaluationPlan>(built));
  auto& plan = std::get<EvaluationPlan>(built);
  Check(HasArraySelections(plan));
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, plan)));
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto regions = FindSelectionExpressions(graph, control, plan);
  for (const auto& region : regions) {
    if (!region.prefix_parent) continue;
    Check(plan.logical_values[region.merged.value] == region.branch);
    plan.logical_values[region.merged.value].reset();
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, plan)));
    return;
  }
  Check(false);
}
std::string ReplayDecision(bool split, bool arm_effects) {
  using namespace analysis;
  // The first selection feeds a local predicate. The next selected value
  // stays materialized, with a test and a separate member read in an argument.
  enum : std::uint8_t {
    kFirst, kObserve, kSecond, kMark, kLeft, kRight, kGood, kBad,
    kOuter, kInner, kMissing, kKey,
  };
  constexpr std::uint8_t selected = 0, outer = 1, inner = 2, argument = 3, ports = 4;
  DecisionBytes code;
  const auto read = [&](std::uint8_t property, std::uint8_t object = ports) { code.Read(object, property); };
  read(kFirst);
  const auto first = code.Test();
  read(kObserve);
  if (split) code.Emit(abc::Opcode::kJMP_IMM8, {2});
  read(kSecond);
  const auto second = code.Test();
  if (arm_effects) read(kMark);
  read(kLeft);
  const auto selected_join = code.Jump();
  code.Bind(first); code.Bind(second);
  if (arm_effects) read(kMark);
  read(kRight);
  code.Bind(selected_join);
  const auto false_value = code.Test();
  read(kGood);
  const auto value_join = code.Jump();
  code.Bind(false_value);
  read(kBad);
  code.Bind(value_join);
  code.Emit(abc::Opcode::kSTA_V8, {selected});
  read(kOuter);
  code.Emit(abc::Opcode::kSTA_V8, {outer});
  read(kInner);
  code.Emit(abc::Opcode::kSTA_V8, {inner});
  code.Emit(abc::Opcode::kLDUNDEFINED);
  code.Emit(abc::Opcode::kSTRICTEQ_IMM8_V8, {0, selected});
  const auto has_value = code.Jump(abc::Opcode::kJEQZ_IMM8);
  read(kMissing);
  code.Emit(abc::Opcode::kCALLTHIS0_IMM8_V8, {0, ports});
  const auto argument_join = code.Jump();
  code.Bind(has_value);
  read(kKey, selected);
  code.Bind(argument_join);
  code.Emit(abc::Opcode::kSTA_V8, {argument});
  code.Emit(abc::Opcode::kLDA_V8, {inner});
  code.Emit(abc::Opcode::kCALLTHIS1_IMM8_V8_V8, {0, ports, argument});
  code.Emit(abc::Opcode::kSTA_V8, {argument});
  code.Emit(abc::Opcode::kLDA_V8, {outer});
  code.Emit(abc::Opcode::kCALLTHIS1_IMM8_V8_V8, {0, ports, argument});
  code.Emit(abc::Opcode::kRETURN);

  const auto graph = Import(code.bytes, ports);
  FunctionSyntax syntax{};
  syntax.callable = CallableKind::kFunction;
  syntax.strictness = Strictness::kStrict;
  syntax.names = {u"ports", u"first", u"observe", u"second", u"mark", u"left", u"right",
      u"good", u"bad", u"outer", u"inner", u"missing", u"key"};
  syntax.parameters = {{NameId{0}, NameEvidence::kDebugRange}};
  std::vector<ExpressionConstant> constants(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i)
    if (const auto* field = std::get_if<ValueNamedRead>(&graph.ops[i].operation))
      constants[i] = NameId{field->name.value + 1};
  const ExpressionConstants view{constants, syntax.names.size()};
  const auto evaluation = BuildEvaluationPlan(graph, IncomingCells::kReject, {}, {}, {}, {},
      ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {syntax.identity.contract, view, syntax.names});
  Check(std::holds_alternative<EvaluationPlan>(evaluation));
  const auto& plan = std::get<EvaluationPlan>(evaluation);
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));

  const auto regions = FindSelectionExpressions(graph, control, plan, nullptr, {}, true,
      ConstructionArmDiscovery::kPublished);
  const auto region = std::ranges::find_if(regions, [](const auto& row) {
    return !row.original_condition_prefixes.empty();
  });
  Check(region != regions.end() && plan.logical_values[region->merged.value] == region->branch);
  Check(region->arm_effects.empty() != arm_effects);
  auto forged = plan;
  forged.operations[region->branch.value].consumer.reset();
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, forged)));
  const auto built = BuildFunctionTree(graph, control, plan, syntax, view);
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph, control, plan, tree, view)));
  auto family = std::get<ConstructedFamily>(BuildFunctionFamily({{tree, {}, {}}}, tree.owner));
  std::ostringstream output;
  Check(std::holds_alternative<PrintedFamilyDraft>(PrintFamilyDraft(family, output)));
  return output.str();
}
std::string RetainedJointDecision(bool split, bool late) {
  using namespace analysis;
  // Once saved at the first nullish test, the selected value is read by
  // the second test and the keep edge. A distinct conditional statement
  // still separates the receiving phi from its call argument.
  enum : std::uint8_t {
    kFirst, kObserve, kSecond, kMark, kValue, kEnabled, kAccept, kTest, kYes, kNo,
  };
  constexpr std::uint8_t value = 0, callee = 1, alternative = 2, ports = 3;
  DecisionBytes code;
  const auto read = [&](std::uint8_t property) { code.Read(ports, property); };
  const auto call = [&](std::uint8_t property) {
    read(property);
    code.Emit(abc::Opcode::kCALLTHIS0_IMM8_V8, {0, ports});
  };
  read(kFirst);
  code.Emit(abc::Opcode::kCALLRUNTIME_ISTRUE_PREF_IMM8, {0});
  const auto first = code.Jump(abc::Opcode::kJNEZ_IMM8);
  read(kObserve);
  read(kSecond);
  const auto actual = code.Test();
  code.Bind(first);
  read(kMark);
  code.Emit(abc::Opcode::kLDUNDEFINED);
  const auto value_join = code.Jump();
  code.Bind(actual);
  call(kValue);
  code.Bind(value_join);
  code.Emit(abc::Opcode::kSTA_V8, {value});
  code.Emit(abc::Opcode::kLDNULL);
  code.Emit(abc::Opcode::kSTRICTNOTEQ_IMM8_V8, {0, value});
  const auto null = code.Test();
  read(kObserve);
  if (split) code.Emit(abc::Opcode::kJMP_IMM8, {2});
  code.Emit(abc::Opcode::kLDUNDEFINED);
  code.Emit(abc::Opcode::kSTRICTNOTEQ_IMM8_V8, {0, value});
  const auto undefined = code.Test();
  code.Emit(abc::Opcode::kLDA_V8, {value});
  const auto keep_join = code.Jump();
  code.Bind(null); code.Bind(undefined);
  read(kMark);
  code.Emit(abc::Opcode::kLDUNDEFINED);
  code.Bind(keep_join);
  code.Emit(abc::Opcode::kSTA_V8, {value});
  read(kEnabled);
  const auto disabled = code.Test();
  read(kAccept);
  code.Emit(abc::Opcode::kSTA_V8, {callee});
  call(kTest);
  const auto rejected = code.Test();
  call(kYes);
  const auto argument_join = code.Jump();
  code.Bind(rejected);
  call(kNo);
  code.Bind(argument_join);
  code.Emit(abc::Opcode::kSTA_V8, {alternative});
  code.Emit(abc::Opcode::kLDA_V8, {callee});
  const auto left = late ? alternative : value;
  const auto right = late ? value : alternative;
  code.Emit(abc::Opcode::kCALLTHIS2_IMM8_V8_V8_V8, {0, ports, left, right});
  code.Emit(abc::Opcode::kRETURN);
  code.Bind(disabled);
  code.Emit(abc::Opcode::kRETURNUNDEFINED);
  const auto graph = Import(code.bytes, ports);

  FunctionSyntax syntax{};
  syntax.callable = CallableKind::kFunction;
  syntax.strictness = Strictness::kStrict;
  syntax.names = {u"ports", u"first", u"observe", u"second", u"mark", u"value",
      u"enabled", u"accept", u"test", u"yes", u"no"};
  syntax.parameters = {{NameId{0}, NameEvidence::kDebugRange}};
  std::vector<ExpressionConstant> constants(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i)
    if (const auto* field = std::get_if<ValueNamedRead>(&graph.ops[i].operation))
      constants[i] = NameId{field->name.value + 1};
  const ExpressionConstants view{constants, syntax.names.size()};
  const auto evaluation = BuildEvaluationPlan(graph, IncomingCells::kReject, {}, {}, {}, {},
      ClosureWrites::kUnknown, {}, {}, {}, nullptr, {}, {syntax.identity.contract, view, syntax.names});
  Check(std::holds_alternative<EvaluationPlan>(evaluation));
  const auto& plan = std::get<EvaluationPlan>(evaluation);
  const auto joint = std::ranges::find_if(plan.joint_selection_uses, [&](const auto& proof) {
    return !proof.snapshot && proof.predicates.size() == 2 &&
        !plan.logical_values[std::get<ValueId>(graph.uses[proof.keep.value].owner).value];
  });
  Check(joint != plan.joint_selection_uses.end());
  auto forged = plan;
  forged.joint_selection_uses[static_cast<std::size_t>(joint - plan.joint_selection_uses.begin())].keep =
      joint->predicates.front();
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, forged)));
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto built = BuildFunctionTree(graph, control, plan, syntax, view);
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph, control, plan, tree, view)));
  auto family = std::get<ConstructedFamily>(BuildFunctionFamily({{tree, {}, {}}}, tree.owner));
  std::ostringstream output;
  Check(std::holds_alternative<PrintedFamilyDraft>(PrintFamilyDraft(family, output)));
  return output.str();
}
analysis::ValueProgram MemberChain(unsigned count, abc::ProfileId profile,
    std::optional<FunctionInput>* input = nullptr, bool shared = false, bool barrier = false,
    bool wrong_receiver = false) {
  // The returned object supplies both property base and VM receiver; native
  // member syntax must evaluate that object once, including nested calls.
  const auto op = [](abc::Opcode value) { return static_cast<std::uint8_t>(value); };
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kLDA_V8), 3,
      op(abc::Opcode::kCALLARG0_IMM8), 0};
  for (unsigned i = 0; i < count; ++i) {
    bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), 0, op(abc::Opcode::kLDA_V8), 0,
        op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0, op(abc::Opcode::kSTA_V8), 1});
    if (barrier) bytes.push_back(op(abc::Opcode::kDEBUGGER));
    bytes.insert(bytes.end(), {op(abc::Opcode::kLDA_V8), 1, op(abc::Opcode::kCALLTHIS0_IMM8_V8), 0,
        static_cast<std::uint8_t>(wrong_receiver ? 3 : 0)});
    if (shared) {
      bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8), 2, op(abc::Opcode::kLDA_V8), 0,
          op(abc::Opcode::kRETURN)});
      break;
    }
  }
  if (!shared) bytes.push_back(op(abc::Opcode::kRETURN));
  return Import(bytes, 3, input, profile, analysis::CallResultValues::kLanguage);
}
analysis::ValueProgram OptionalCall(bool method_first) {
  const std::vector<std::uint8_t> method{0x60, 3, 0x42, 0, 1, 0, 0x61, 0};
  std::vector<std::uint8_t> bytes;
  if (method_first) bytes.insert(bytes.end(), method.begin(), method.end());
  const std::vector<std::uint8_t> select{0x01, 0x27, 0, 3, 0x4f, 10,
      0x00, 0x27, 0, 3, 0x4f, 4, 0x4d, 5, 0x00, 0x4d, 8, 0x60, 3, 0x42, 0, 0, 0, 0x61, 1};
  bytes.insert(bytes.end(), select.begin(), select.end());
  if (!method_first) bytes.insert(bytes.end(), method.begin(), method.end());
  bytes.insert(bytes.end(), {0x60, 0, static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, 3, 1, 0x64});
  return Import(bytes, 3);
}
analysis::ValueProgram GuardedMemberCall() {
  // The member is read once, then its saved value is tested for nullishness.
  // Its successful invocation still uses the original parameter as receiver.
  const std::vector<std::uint8_t> bytes{
      0x60, 1, 0x42, 0, 0, 0, 0x61, 0,
      0x01, 0x27, 0, 0, 0x4f, 10,
      0x00, 0x27, 0, 0, 0x4f, 4, 0x4d, 5,
      0x00, 0x4d, 7, 0x60, 0,
      static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS0_IMM8_V8), 0, 1, 0x64};
  return Import(bytes, 1);
}
enum class BufferedBarrier { kNone, kBeforeAllocation, kAfterAllocation, kBeforeCall };
analysis::ValueProgram BufferedOptionalAccess(bool call = false, bool method_first = false,
    BufferedBarrier barrier = BufferedBarrier::kNone, bool shared = false) {
  // Buffered {probe: null} is allocated before the optional RHS, then the
  // existing own field is initialized after its branch/phi join.
  std::vector<std::uint8_t> bytes{0x07, 0, 0, 0, 0x61, 0,
      0x01, 0x27, 0, 2, 0x4f, 10, 0x00, 0x27, 0, 2, 0x4f, 4, 0x4d, 5,
      0x00, 0x4d, 8, 0x60, 2, 0x42, 0, 0, 0};
  const auto wire = static_cast<std::uint16_t>(abc::Opcode::kDEFINEFIELDBYNAME_IMM8_ID16_V8);
  bytes.push_back(static_cast<std::uint8_t>(wire));
  if (wire > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(wire >> 8));
  bytes.insert(bytes.end(), {0, 0, 0, 0, 0x60, 0, 0x64});
  if (!call) return Import(bytes, 2);
  // Change the original parameter slot to r3, retaining r0 for the object and
  // r1 for the callee. These are decoded instructions, not a handcrafted tree.
  bytes[9] = 3; bytes[15] = 3; bytes[24] = 3;
  bytes.resize(bytes.size() - 3); // Replace the object-return suffix with a call.
  const std::vector<std::uint8_t> method{0x60, 3, 0x42, 0, 1, 0, 0x61, 1};
  if (method_first) bytes.insert(bytes.begin(), method.begin(), method.end());
  else bytes.insert(bytes.end(), method.begin(), method.end());
  const auto debugger = static_cast<std::uint8_t>(abc::Opcode::kDEBUGGER);
  if (barrier == BufferedBarrier::kBeforeCall) bytes.push_back(debugger);
  const auto allocation = method_first ? method.size() : 0;
  if (barrier == BufferedBarrier::kBeforeAllocation) bytes.insert(bytes.begin() + allocation, debugger);
  if (barrier == BufferedBarrier::kAfterAllocation) bytes.insert(bytes.begin() + allocation + 6, debugger);
  bytes.insert(bytes.end(), {0x60, 1});
  if (shared) bytes.insert(bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS2_IMM8_V8_V8_V8), 0, 3, 0, 0});
  else bytes.insert(bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, 3, 0});
  bytes.push_back(0x64);
  return Import(bytes, 3);
}
analysis::ValueProgram BufferedSelections(unsigned count = 2, bool barrier = false, bool distinct = true, unsigned suffix = 0, bool suffix_barrier = false) {
  // Both distinct keys and repeated own definitions must retain every RHS.
  std::vector<std::uint8_t> bytes{0x60, 3, 0x42, 0, 1, 0, 0x61, 1,
      0x07, 0, 0, 0, 0x61, 0};
  const auto wire = static_cast<std::uint16_t>(abc::Opcode::kDEFINEFIELDBYNAME_IMM8_ID16_V8);
  for (unsigned i = 0; i < count; ++i) {
    if (barrier && i) bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kDEBUGGER));
    bytes.insert(bytes.end(), {0x01, 0x27, 0, 3, 0x4f, 10, 0x00, 0x27, 0, 3, 0x4f, 4, 0x4d, 5,
        0x00, 0x4d, 8, 0x60, 3, 0x42, 0, 0, 0});
    const std::uint8_t name = distinct && i % 2 ? 2 : 0;
    bytes[bytes.size() - 2] = name;
    for (unsigned depth = 0; depth < suffix; ++depth) {
      bytes.insert(bytes.end(), {0x61, 2, static_cast<std::uint8_t>(abc::Opcode::kLDA_STR_ID16), 0, 0,
          static_cast<std::uint8_t>(abc::Opcode::kADD2_IMM8_V8), 0, 2});
    }
    if (suffix_barrier) bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kDEBUGGER));
    bytes.push_back(static_cast<std::uint8_t>(wire));
    if (wire > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(wire >> 8));
    bytes.insert(bytes.end(), {0, name, 0, 0});
  }
  bytes.insert(bytes.end(), {0x60, 1, static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, 3, 0, 0x64});
  return Import(bytes, 3);
}
analysis::ValueProgram GetterSelections(unsigned count = 2, bool barrier = false, bool call = true, bool trailing_literal = false, std::optional<FunctionInput>* input = nullptr, bool leading_literal = false, bool invoked = false) {
  std::vector<std::uint8_t> bytes{0x60, 3, 0x42, 0, 1, 0, 0x61, 1,
      0x07, 0, 0, 0, 0x61, 0, 0x60, 3, 0x42, 0, 0, 0, 0x61, 2};
  if (!call) bytes.erase(bytes.begin(), bytes.begin() + 14);
  if (invoked) {
    // A call-result snapshot participates through the common expression shape.
    // Getter/call order and receiver remain separate original uses.
    bytes.insert(bytes.end() - 2, {static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS0_IMM8_V8), 0, 3});
  }
  if (leading_literal) {
    const std::vector<std::uint8_t> prefix{0x60, 3, 0x42, 0, 1, 0, 0x61, 1,
        0x07, 0, 0, 0, 0x61, 0, 0x60, 3, 0x42, 0, 0, 0,
        static_cast<std::uint8_t>(abc::Opcode::kDEFINEFIELDBYNAME_IMM8_ID16_V8), 0, 0, 0, 0,
        0x60, 1, static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, 3, 0};
    bytes.insert(bytes.begin(), prefix.begin(), prefix.end());
  }
  std::vector<std::pair<std::size_t, std::size_t>> branches;
  const auto emit = [&](abc::Opcode opcode) {
    const auto wire = static_cast<std::uint16_t>(opcode);
    bytes.push_back(static_cast<std::uint8_t>(wire));
    if (wire > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(wire >> 8));
  };
  const auto jump = [&](abc::Opcode opcode) {
    const auto pc = bytes.size(); emit(opcode); const auto operand = bytes.size();
    bytes.insert(bytes.end(), sizeof(std::int32_t), 0);
    return std::pair{pc, operand};
  };
  const auto patch = [&](auto branch, std::size_t target) {
    const auto delta = static_cast<std::uint32_t>(target - branch.first);
    for (unsigned i = 0; i < sizeof(delta); ++i) bytes[branch.second + i] = static_cast<std::uint8_t>(delta >> (i * 8));
  };
  for (unsigned i = 0; i < count; ++i) {
    if (barrier) emit(abc::Opcode::kDEBUGGER);
    bytes.insert(bytes.end(), {0x01, 0x27, 0, 2}); branches.push_back(jump(abc::Opcode::kJEQZ_IMM32));
    bytes.insert(bytes.end(), {0x00, 0x27, 0, 2}); branches.push_back(jump(abc::Opcode::kJEQZ_IMM32));
    bytes.insert(bytes.end(), {0x60, 2, 0x42, 0, 0, 0});
    if (invoked) bytes.insert(bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS0_IMM8_V8), 0, 2});
    bytes.insert(bytes.end(), {0x61, 2});
  }
  bytes.insert(bytes.end(), {0x60, 2});
  const auto end = jump(abc::Opcode::kJMP_IMM32);
  const auto fallback = bytes.size(); bytes.push_back(0x00);
  const auto fallback_end = jump(abc::Opcode::kJMP_IMM32);
  for (const auto branch : branches) patch(branch, fallback);
  patch(end, bytes.size()); patch(fallback_end, bytes.size());
  if (!call) { bytes.push_back(0x64); return Import(bytes, 3, input, abc::ProfileId::kDynamic1206,
      invoked ? analysis::CallResultValues::kLanguage : analysis::CallResultValues::kUnknown); }
  emit(abc::Opcode::kDEFINEFIELDBYNAME_IMM8_ID16_V8); bytes.insert(bytes.end(), {0, 0, 0, 0});
  bytes.insert(bytes.end(), {0x60, 1, static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, 3, 0});
  if (trailing_literal) {
    bytes.insert(bytes.end(), {0x61, 2, 0x60, 3, 0x42, 0, 1, 0, 0x61, 1,
        0x07, 0, 0, 0, 0x61, 0, 0x60, 3, 0x42, 0, 0, 0});
    emit(abc::Opcode::kDEFINEFIELDBYNAME_IMM8_ID16_V8); bytes.insert(bytes.end(), {0, 0, 0, 0});
    bytes.insert(bytes.end(), {0x60, 1, static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, 3, 0, 0x60, 2});
  }
  bytes.push_back(0x64);
  return Import(bytes, 3, input, abc::ProfileId::kDynamic1206,
      invoked ? analysis::CallResultValues::kLanguage : analysis::CallResultValues::kUnknown);
}
analysis::ValueProgram RetainedSelection() {
  using abc::Opcode;
  const auto op = [](Opcode code) {return static_cast<std::uint8_t>(code);};
  std::vector<std::uint8_t> code{0x60,4,0x42,0,0,0};
  const auto branch = [&](Opcode opcode) {
    const auto pc = code.size(); code.insert(code.end(), {op(opcode),0}); return pc;
  };
  const auto patch = [&](std::size_t pc, std::size_t target) {code[pc + 1] = static_cast<std::uint8_t>(target - pc);};
  const auto first = branch(Opcode::kJEQZ_IMM8);
  code.insert(code.end(), {0x60,4,0x42,0,2,0,0x61,0});
  const auto first_join = branch(Opcode::kJMP_IMM8); patch(first,code.size());
  code.insert(code.end(), {0x00,0x61,0}); patch(first_join,code.size());
  // An observable boundary keeps this first phi in its real private storage.
  code.push_back(op(Opcode::kDEBUGGER));
  code.insert(code.end(), {0x60,4,0x42,0,1,0,0x61,1,0x01,0x27,0,0});
  const auto null = branch(Opcode::kJEQZ_IMM8);
  code.insert(code.end(), {0x00,0x27,0,0}); const auto undefined = branch(Opcode::kJEQZ_IMM8);
  code.insert(code.end(), {0x60,0}); const auto join = branch(Opcode::kJMP_IMM8);
  patch(null,code.size()); patch(undefined,code.size()); code.insert(code.end(), {0x62,7,0,0,0});
  patch(join,code.size()); code.insert(code.end(), {0x61,2,0x60,1,op(Opcode::kCALLTHIS1_IMM8_V8_V8),0,4,2,0x64});
  return Import(code,4,nullptr,abc::ProfileId::kDynamic1206,analysis::CallResultValues::kLanguage);
}
analysis::ValueProgram GuardedCopy() {
  // The empty taken control arm still writes the joined SSA value. An effect
  // in the other arm prevents expression fusion; neither edge copy may vanish.
  return Import({0x60, 1, 0x42, 0, 0, 0, 0x61, 0,
      static_cast<std::uint8_t>(abc::Opcode::kJEQZ_IMM8), 11,
      static_cast<std::uint8_t>(abc::Opcode::kDEBUGGER),
      0x60, 1, 0x42, 0, 1, 0, 0x61, 0,
      0x60, 0, 0x64}, 1);
}
analysis::ValueProgram GuardedRead(bool boolean, bool positive, unsigned count = 1) {
  std::vector<std::uint8_t> bytes;
  for (unsigned i = 0; i < count; ++i) {
    bytes.insert(bytes.end(), {0x60, 1, 0x42, 0, 0, 0});
    if (boolean) bytes.insert(bytes.end(), {0x61, 0, 0x00, 0x27, 0, 0});
    const auto branch = bytes.size();
    bytes.push_back(static_cast<std::uint8_t>(positive ? abc::Opcode::kJNEZ_IMM8 : abc::Opcode::kJEQZ_IMM8));
    bytes.push_back(0);
    bytes.insert(bytes.end(), {0x60, 1, 0x42, 0, 1, 0});
    bytes[branch + 1] = static_cast<std::uint8_t>(bytes.size() - branch);
  }
  bytes.insert(bytes.end(), {0x00, 0x64});
  return Import(bytes, 1);
}
analysis::ValueProgram Diamond(bool negate, unsigned count = 1, bool direct = false, bool getter = false, bool barrier = false, bool invoke = false, bool left_getter = false) {
  // return arg || [] (or arg && []), retaining the compiler's empty keep arm.
  std::vector<std::uint8_t> bytes;
  for (unsigned i = 0; i < count; ++i) {
    std::vector<std::uint8_t> diamond{0x60, 2};
    if (left_getter) diamond.insert(diamond.end(), {0x42, 0, 1, 0});
    diamond.insert(diamond.end(), {0x61, 1, 0xfb, 0x13, 0});
    const auto branch_pc = diamond.size(), delta_operand = branch_pc + 1;
    diamond.insert(diamond.end(), {static_cast<std::uint8_t>(negate ? 0x4f : 0x51), 0});
    if (getter) {
      diamond.insert(diamond.end(), {0x60, 2, 0x42, 0, 0, 0});
      if (invoke) diamond.insert(diamond.end(), {0x2d, 0, 2});
    }
    else diamond.insert(diamond.end(), {0x05, 0});
    if (barrier) diamond.push_back(static_cast<std::uint8_t>(abc::Opcode::kDEBUGGER));
    diamond.insert(diamond.end(), {static_cast<std::uint8_t>(direct ? 0x61 : 0x4d),
        static_cast<std::uint8_t>(direct ? 1 : 4)});
    // Branch offsets target the preserved-value load, or the shared reload.
    diamond[delta_operand] = static_cast<std::uint8_t>(diamond.size() - branch_pc);
    diamond.insert(diamond.end(), {0x60, 1, 0x61, 2});
    bytes.insert(bytes.end(), diamond.begin(), diamond.end());
  }
  bytes.insert(bytes.end(), {0x60, 2, 0x64});
  return Import(bytes, 2);
}
analysis::ValueProgram CallDiamond(bool negate, bool method_first, bool barrier = false, bool shared = false) {
  // The same member read on opposite sides of argument selection is observably
  // different. Keep both bytecode forms as the cross-region integration gate.
  const std::vector<std::uint8_t> method{0x60, 3, 0x42, 0, 0, 0, 0x61, 0};
  std::vector<std::uint8_t> bytes;
  if (method_first) bytes.insert(bytes.end(), method.begin(), method.end());
  bytes.insert(bytes.end(), {0x60, 3, 0x42, 0, 1, 0, 0x61, 1});
  if (shared) bytes.insert(bytes.end(), {0x61, 2});
  if (barrier) bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kDEBUGGER));
  bytes.insert(bytes.end(), {0xfb, 0x13, 0});
  const auto branch_pc = bytes.size();
  bytes.insert(bytes.end(), {static_cast<std::uint8_t>(negate ? 0x4f : 0x51), 0, 0x05, 0, 0x61, 1});
  bytes[branch_pc + 1] = static_cast<std::uint8_t>(bytes.size() - branch_pc);
  if (!method_first) bytes.insert(bytes.end(), method.begin(), method.end());
  bytes.insert(bytes.end(), {0x60, 0});
  if (shared) bytes.insert(bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS2_IMM8_V8_V8_V8), 0, 3, 1, 2});
  else bytes.insert(bytes.end(), {static_cast<std::uint8_t>(abc::Opcode::kCALLTHIS1_IMM8_V8_V8), 0, 3, 1});
  bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kRETURN));
  return Import(bytes, 3);
}

}
std::string Source(const analysis::ValueProgram& graph, bool compose = true, const FunctionInput* input = nullptr, bool cloned_sources = true, bool combined_conditional = false, bool decision_context = false) {
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
  const auto regions = FindLogicalRegions(graph, control);
  if (compose) for (const auto& region : regions) {
    const auto value = std::get<analysis::ValueId>(region.right);
    const auto producer = std::get<analysis::OpResult>(graph.values[value.value].origin).op;
    Check(evaluation.operations[producer.value].kind == EvaluationKind::kPhiInput);
    Check(!evaluation.operations[producer.value].temporary);
  }
  FunctionSyntax syntax{};
  if (input) syntax.identity = input->Identity();
  syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict;
  syntax.names = {u"value", u"probe", u"items", u"other"}; syntax.parameters.push_back({NameId{0}, NameEvidence::kDebugRange});
  syntax.texts = {u"px", u"number"};
  std::vector<ConstantProperty> properties{{NameId{1}, NullLiteral{}}};
  for (const auto& op : graph.ops) {
    const auto* field = std::get_if<analysis::ValueOwnWrite>(&op.operation);
    if (field && field->name.value == 2) { properties.push_back({NameId{3}, NullLiteral{}}); break; }
  }
  std::vector<ExpressionConstant> constants(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i)
    if (const auto* read = std::get_if<analysis::ValueNamedRead>(&graph.ops[i].operation))
      constants[i] = NameId{read->name.value + 1};
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (const auto* allocation = std::get_if<analysis::ValueObjectAllocation>(&graph.ops[i].operation))
      if (allocation->literal) constants[i] = AggregateConstant{0, static_cast<std::uint32_t>(properties.size())};
    if (const auto* write = std::get_if<analysis::ValueOwnWrite>(&graph.ops[i].operation)) constants[i] = NameId{write->name.value + 1};
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i)
    if (std::holds_alternative<analysis::ValueString>(graph.ops[i].operation)) constants[i] = TextId{0};
  const ExpressionConstants view{constants, 4, 2, TextId{1}, properties};
  const auto built = BuildFunctionTree(graph, control, evaluation, std::move(syntax), view);
  Check(std::holds_alternative<ConstructedFunction>(built));
  const auto& tree = std::get<ConstructedFunction>(built).tree;
  Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph, control, evaluation, tree, view)));
  // Keep ownership and origin unchanged while corrupting only the native
  // reference's base. A printable optional call must still reject this tree.
  for (const auto& node : tree.expressions) {
    const auto* call = std::get_if<CallExpr>(&node.expression);
    if (!call || call->reference != CallReference::kGuardedMember) continue;
    const auto callee = std::get<SymbolExpr>(tree.expressions[call->callee.value].expression).symbol;
    bool checked = false;
    for (const auto& candidate : tree.expressions) {
      const auto* store = std::get_if<AssignmentExpr>(&candidate.expression);
      const auto* target = store ? std::get_if<SymbolTarget>(&store->target) : nullptr;
      if (!target || target->symbol != callee) continue;
      const auto* member = std::get_if<MemberExpr>(&tree.expressions[store->value.value].expression);
      if (!member || !std::holds_alternative<SymbolExpr>(tree.expressions[member->base.value].expression)) continue;
      auto wrong = tree;
      wrong.expressions[member->base.value].expression = TreeLiteral{UndefinedLiteral{}};
      Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong, view)));
      checked = true; break;
    }
    Check(checked);
  }
  bool combined_checked = false;
  for (const auto& node : tree.expressions) {
    if (!std::holds_alternative<ConditionalExpr>(node.expression)) continue;
    const auto* origin = std::get_if<CombinedOrigin>(&tree.origins[node.origin.value]);
    if (!origin) continue;
    auto wrong = tree;
    Check(wrong.origin_parts[origin->first_part].value != graph.ops.front().origin.value);
    wrong.origin_parts[origin->first_part] = TreeOriginId{graph.ops.front().origin.value};
    Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong, view)));
    combined_checked = true; break;
  }
  if (combined_conditional) Check(combined_checked);
  if (decision_context) {
    const auto flow = std::get<TreeFlow>(VerifyTreeFlow(graph,control,evaluation,tree));
    bool checked = false;
    for (std::size_t i = 0; i < flow.branch_predicates.size(); ++i) {
      if (!flow.branch_predicates[i] || flow.branch_predicates[i] == flow.expressions[i]) continue;
      auto wrong = tree;
      // Keeping the contextual selection label cannot cover a missing scalar
      // predicate site; only its independently mapped execution counts.
      wrong.expressions[flow.branch_predicates[i]->value].origin = TreeOriginId{graph.ops.front().origin.value};
      Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph,control,evaluation,wrong,view)));
      checked = true; break;
    }
    Check(checked);
  }
  bool forwarded_checked = false;
  for (const auto& region : FindSelectionExpressions(graph, control, evaluation)) {
    if (region.forwarded && !forwarded_checked) {
      for (std::size_t i = 0; i < tree.expressions.size(); ++i) {
        if (!std::holds_alternative<ConditionalExpr>(tree.expressions[i].expression) ||
            tree.expressions[i].origin.value != graph.ops[region.branch.value].origin.value) continue;
        auto wrong = tree;
        auto& conditional = std::get<ConditionalExpr>(wrong.expressions[i].expression);
        std::swap(conditional.consequent, conditional.alternate);
        Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong, view)));
        forwarded_checked = true; break;
      }
      Check(forwarded_checked);
    }
    if (region.conditions.empty()) continue;
    for (std::size_t i = 0; i < tree.expressions.size(); ++i) {
      if (!std::holds_alternative<ConditionalExpr>(tree.expressions[i].expression)) continue;
      auto wrong = tree;
      const auto condition = std::get<ConditionalExpr>(wrong.expressions[i].expression).condition;
      const auto* logical = std::get_if<LogicalExpr>(&wrong.expressions[condition.value].expression);
      if (!logical) continue;
      std::get<LogicalExpr>(wrong.expressions[condition.value].expression).operation = TreeLogical::kAnd;
      Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong, view)));
      wrong = tree;
      auto& changed = std::get<LogicalExpr>(wrong.expressions[condition.value].expression);
      std::swap(changed.left, changed.right);
      Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong, view)));
      break;
    }
    break;
  }
  for (const auto& placement : tree.operations) {
    if (evaluation.operations[placement.operation.value].kind != EvaluationKind::kPredicateSnapshot) continue;
    const auto raw = std::get<ExprId>(placement.node);
    for (std::size_t i = 0; i < tree.expressions.size(); ++i) {
      const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[i].expression);
      if (!assignment || assignment->value != raw) continue;
      auto wrong = tree;
      std::get<AssignmentExpr>(wrong.expressions[i].expression).target = SymbolTarget{tree.parameters.front().symbol};
      Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong, view)));
      break;
    }
    break;
  }
  for (std::size_t i = 0; i < evaluation.logical_objects.size(); ++i) {
    if (!evaluation.logical_objects[i]) continue;
    for (const auto& placement : tree.operations) {
      if (placement.operation != *evaluation.logical_objects[i]) continue;
      auto wrong = tree;
      const auto property = std::get<PropertyId>(placement.node);
      wrong.properties[property.value].origin = TreeOriginId{graph.ops[i].origin.value};
      Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong, view)));
    }
  }
  for (std::size_t i = 0; i < tree.expressions.size(); ++i) {
    if (!std::holds_alternative<ConditionalExpr>(tree.expressions[i].expression)) continue;
    auto wrong = tree;
    auto& conditional = std::get<ConditionalExpr>(wrong.expressions[i].expression);
    std::swap(conditional.consequent, conditional.alternate);
    Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong, view)));
    wrong = tree;
    Check(wrong.expressions[i].origin.value != graph.ops.front().origin.value);
    wrong.expressions[i].origin = TreeOriginId{graph.ops.front().origin.value};
    Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong, view)));
    break;
  }
  if (!regions.empty()) {
    auto wrong_operator = tree;
    bool composed = false;
    for (auto& node : wrong_operator.expressions) if (auto* logical = std::get_if<LogicalExpr>(&node.expression)) {
      logical->operation = logical->operation == TreeLogical::kOr ? TreeLogical::kAnd : TreeLogical::kOr;
      composed = true; break;
    }
    Check(composed == compose);
    if (compose) Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong_operator, view)));
    auto wrong = tree;
    const auto value = std::get<analysis::ValueId>(regions.front().right);
    const auto producer = std::get<analysis::OpResult>(graph.values[value.value].origin).op;
    for (const auto& placement : wrong.operations) if (placement.operation == producer) {
      const auto expression = std::get<ExprId>(placement.node);
      wrong.expressions[expression.value].expression = TreeLiteral{UndefinedLiteral{}};
    }
    Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, evaluation, wrong, view)));
  }
  std::optional<InstructionSources> sources;
  if (input) {
    const auto result = BuildInstructionSources(*input, graph, tree);
    Check(std::holds_alternative<InstructionSources>(result));
    sources = std::get<InstructionSources>(result);
    Check(sources->input_sites == input->Input().instructions.size() && sources->occurrences.size() == graph.ops.size());
    std::vector<std::size_t> counts(sources->input_sites);
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& source = sources->occurrences[i];
      Check(source.origin.value == graph.ops[i].origin.value && source.site == graph.origins[source.origin.value].site);
      ++counts[source.site.value];
    }
    Check(std::all_of(counts.begin(), counts.end(), [](auto n) { return n != 0; }));
    Check(std::any_of(counts.begin(), counts.end(), [](auto n) { return n > 1; }) == cloned_sources);
    auto missing = tree;
    const auto clone = analysis::OpId{static_cast<std::uint32_t>(graph.ops.size() - 1)};
    Check(std::erase_if(missing.operations, [&](const auto& placement) { return placement.operation == clone; }) == 1);
    Check(std::get<InstructionSourceError>(BuildInstructionSources(*input, graph, missing)) == InstructionSourceError::kCoverage);
    auto wrong = graph;
    ++wrong.origins[wrong.ops.back().origin.value].pc.value;
    Check(std::get<InstructionSourceError>(BuildInstructionSources(*input, wrong, tree)) == InstructionSourceError::kOrigin);
    wrong = graph; wrong.ops.back().origin = wrong.ops.front().origin;
    Check(std::get<InstructionSourceError>(BuildInstructionSources(*input, wrong, tree)) == InstructionSourceError::kOrigin);
    auto duplicate = tree; duplicate.operations.push_back(duplicate.operations.back());
    Check(std::get<InstructionSourceError>(BuildInstructionSources(*input, graph, duplicate)) == InstructionSourceError::kPlacement);
    Check(std::holds_alternative<InstructionSources>(BuildInstructionSources(*input, graph, tree)));

  }
  auto family = std::get<ConstructedFamily>(BuildFunctionFamily({{tree, {}, {}}}, tree.owner));
  std::ostringstream output;
  const auto printed = PrintFamilyDraft(family, output);
  Check(std::holds_alternative<PrintedFamilyDraft>(printed));
  if (sources) {
    const auto& positions = std::get<PrintedFamilyDraft>(printed);
    test::CheckInstructionPositions(tree, *sources, positions.members.front(), positions.functions.front());
  }
  return output.str();
}
void CallArguments() {
  using namespace analysis;
  for (const bool negate : {false, true}) {
    auto graph = CallDiamond(negate, true);
    const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
    auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
    const auto logicals = FindSelectionExpressions(graph, control, evaluation);
    Check(logicals.size() == 1);
    // A retained-value truth proof may supply the native logical projection
    // over an underlying conditional region. Check the emitted operation.
    const auto operation = logicals.front().logical ? logicals.front().logical->operation : logicals.front().operation;
    Check(operation == (negate ? TreeLogical::kAnd : TreeLogical::kOr));
    // The native argument and the earlier callee now share a verified effect
    // interval; moving the callee alone remains an invalid plan.
    Check(std::holds_alternative<CallPlan>(BuildCallPlan(graph, evaluation)));
    Check(!abcd::test::HasNumberedName(Source(graph), "result"));
    for (const auto& op : graph.ops) if (std::holds_alternative<ValueInvoke>(op.operation)) {
      const auto callee = std::get<ValueId>(graph.uses[op.first_use.value].operand);
      const auto producer = std::get<OpResult>(graph.values[callee.value].origin).op;
      Check(graph.ops[producer.value].block == logicals.front().header);
      Check(op.block == logicals.front().join);
      Check(evaluation.operations[producer.value].kind == EvaluationKind::kInline);
      auto forged = evaluation;
      forged.operations[producer.value].consumer = graph.ops[logicals.front().boolean.value].first_use;
      Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, forged)));
    }

    Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(graph)));
    auto wrong_value = evaluation;
    wrong_value.logical_values[logicals.front().left.value] = logicals.front().branch;
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, wrong_value)));
    auto missing = evaluation; missing.logical_values.clear();
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, missing)));
    const auto late_graph = CallDiamond(negate, false);
    const auto late_control = std::get<ControlPlan>(BuildControlPlan(late_graph));
    const auto late_region = FindLogicalRegions(late_graph, late_control).front();
    auto late = std::get<EvaluationPlan>(BuildEvaluationPlan(late_graph));
    Check(late.logical_values.empty());
    late.logical_values.resize(late_graph.values.size());
    late.logical_values[late_region.merged.value] = late_region.branch;
    late.operations[late_region.branch.value] = {EvaluationKind::kLogicalValue,
        late_graph.values[late_region.merged.value].first_use, {}};
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(late_graph, late)));
    // The later member getter already has a legal same-block reference; retain
    // the logical argument snapshot so its effects still precede that getter.
    Check(!abcd::test::HasNumberedName(Source(CallDiamond(negate, false)), "value"));
  }
}
constexpr unsigned kGetterChainLengths[]{1, 2, 200, 201, 402};
void LogicalLefts() {
  using namespace analysis;
  for (const bool negate : {false, true}) {
    const auto graph = CallDiamond(negate, false);
    const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
    const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
    const auto region = FindLogicalRegions(graph, control).front();
    const auto left = std::get<OpResult>(graph.values[region.left.value].origin).op;
    Check(evaluation.operations[left.value].kind == EvaluationKind::kLogicalLeft);
    Check(!evaluation.operations[left.value].temporary);
    auto forged = evaluation;
    forged.operations[left.value].consumer = graph.ops[region.branch.value].first_use;
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, forged)));
    forged = evaluation;
    forged.operations[left.value].kind = EvaluationKind::kInline;
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, forged)));
    for (const bool shared : {false, true}) {
      const auto excluded = CallDiamond(negate, false, !shared, shared);
      const auto excluded_control = std::get<ControlPlan>(BuildControlPlan(excluded));
      const auto excluded_region = FindLogicalRegions(excluded, excluded_control).front();
      const auto producer = std::get<OpResult>(excluded.values[excluded_region.left.value].origin).op;
      auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(excluded));
      Check(plan.operations[producer.value].kind ==
          (shared ? EvaluationKind::kPredicateSnapshot : EvaluationKind::kRoot));
      Check(abcd::test::HasNumberedName(Source(excluded), "value"));
      plan.operations[producer.value] = {EvaluationKind::kLogicalLeft,
          excluded.ops[excluded_region.boolean.value].first_use, {}};
      Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(excluded, plan)));
    }
  }
  for (const auto count : kGetterChainLengths) {
    const auto graph = Diamond(false, count, false, false, false, false, true);
    const auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
    unsigned selected = 0;
    for (const auto& op : plan.operations) selected += op.kind == EvaluationKind::kLogicalLeft;
    // The initial getter is a logical left. Later getters consume prior
    // selections within the composed expression.
    Check(selected == 1);
    Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, plan)));
    Check(!abcd::test::HasNumberedName(Source(graph), "value"));
    if (count == 201) {
      const auto inputs = FindLogicalLeftInputs(graph, plan);
      Check(inputs.size() == graph.ops.size());
    }
  }
}
void SelectionLifetime() {
  Check(FindSelectionExpressions(analysis::ValueProgram{}, ControlPlan{}, EvaluationPlan{}).empty());
  // With no separate short-circuit regions, the conditional rows become the
  // final result. Their operands must survive the discovery scratch tables.
  const auto conditional = [] {
    const auto values = ConditionalDiamond(false, 201);
    const auto control = std::get<ControlPlan>(BuildControlPlan(values));
    const auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(values));
    Check(FindLogicalRegions(values, control).empty());
    return FindSelectionExpressions(values, control, plan);
  }();
  Check(conditional.size() == 201);
  for (const auto& region : conditional) {
    Check(region.consequent.has_value());
    Check(region.keep_input && region.evaluate_input && region.keep_input != region.evaluate_input);
  }

  const auto graph = Diamond(false, 201);
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
  const auto regions = FindSelectionExpressions(graph, control, evaluation);
  Check(regions.size() == 201);
  evaluation.operations.clear();
  Check(FindSelectionExpressions(graph, control, evaluation).empty());
}
void PhiInputs() {
  using namespace analysis;
  auto graph = Diamond(false, 1, true);
  auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
  const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto region = FindLogicalRegions(graph, control).front();
  const auto value = std::get<ValueId>(region.right);
  const auto producer = std::get<OpResult>(graph.values[value.value].origin).op;
  auto forged = plan; ++forged.operations[producer.value].consumer->value;
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, forged)));
  // Decode a real intervening debugger event instead of forging graph state.
  graph = Diamond(false, 1, true, false, true);
  plan = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
  const auto with_barrier = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto selected = FindLogicalRegions(graph, with_barrier).front();
  const auto rhs = std::get<ValueId>(selected.right);
  const auto allocation = std::get<OpResult>(graph.values[rhs.value].origin).op;
  Check(plan.operations[allocation.value].kind == EvaluationKind::kRoot);
  forged = plan;
  forged.operations[allocation.value] = {EvaluationKind::kPhiInput, graph.values[rhs.value].first_use, {}};
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, forged)));
}
void Negatives() {
  using namespace analysis;
  auto graph = Diamond(false);
  auto control = std::get<ControlPlan>(BuildControlPlan(graph));
  const auto region = FindLogicalRegions(graph, control).front();
  auto wrong = graph;
  std::get<ValueUnary>(wrong.ops[region.boolean.value].operation).op = UnaryOperator::kTypeOf;
  Check(FindLogicalRegions(wrong, control).empty());
  wrong = graph;
  // A nonempty keep arm must not be discarded just because its phi matches.
  Check(region.keep.has_value());
  auto& keep = wrong.ops[wrong.blocks[region.keep->value].first_op.value];
  keep.operation = ValueDebugger{}; keep.result.reset(); keep.use_count = 0; keep.life = ValueLife::kLive;
  Check(FindLogicalRegions(wrong, control).empty());
  wrong = graph;
  // An available but different value is a conditional, not logical selection.
  const ValueId other{static_cast<std::uint32_t>(wrong.values.size())};
  wrong.values.push_back({EntryDefinition{ParameterEntry{1}}, ValueKinds::Language(), {}});
  for (auto& use : wrong.uses) {
    const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
    if (use.owner == decltype(use.owner){region.merged} && edge && *edge == region.keep_input)
      use.operand = other;
  }
  Check(FindLogicalRegions(wrong, control).empty());
  wrong = graph;
  wrong.values[region.left.value].domain = ValueKinds::Hole();
  Check(FindLogicalRegions(wrong, control).empty());
  wrong = graph;
  // A second observer of the predicate prevents absorbing its evaluation.
  for (auto& op : wrong.ops) if (std::holds_alternative<ValueReturn>(op.operation))
    wrong.uses[op.first_use.value].operand = *wrong.ops[region.boolean.value].result;
  Check(FindLogicalRegions(wrong, control).empty());
  wrong = graph; ++wrong.revision.value;
  Check(FindLogicalRegions(wrong, control).empty());
}
std::string BooleanConversions(unsigned count, bool comparison) {
  std::vector<std::uint8_t> bytes{0x60, 1, 0x42, 0, 0, 0};
  if (comparison) bytes.insert(bytes.end(), {0x61, 0, 0x01,
      static_cast<std::uint8_t>(abc::Opcode::kSTRICTEQ_IMM8_V8), 0, 0});
  for (unsigned i = 0; i < count; ++i) bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kISTRUE));
  bytes.push_back(0x64);
  std::optional<FunctionInput> input;
  const auto graph = Import(bytes, 1, &input);
  return Source(graph, true, &*input, false);
}
std::string BooleanPhi(unsigned count, bool mixed, bool converted, abc::ProfileId profile) {
  const auto op = [](abc::Opcode value) {return static_cast<std::uint8_t>(value);};
  // An arbitrary getter selects two independent values. The join's Boolean
  // fact comes from common value flow, not a branch layout or source spelling.
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kLDA_V8),1,
      op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16),0,0,0};
  if (converted) bytes.push_back(op(abc::Opcode::kISTRUE));
  bytes.insert(bytes.end(),{op(abc::Opcode::kJEQZ_IMM8),7,op(abc::Opcode::kLDTRUE),op(abc::Opcode::kSTA_V8),0,
      op(abc::Opcode::kJMP_IMM8),5,op(mixed ? abc::Opcode::kLDNULL : abc::Opcode::kLDFALSE),
      op(abc::Opcode::kSTA_V8),0,op(abc::Opcode::kLDA_V8),0});
  for (unsigned i = 0; i < count; ++i) bytes.insert(bytes.end(),{
      op(abc::Opcode::kSTA_V8),0,op(abc::Opcode::kJMP_IMM8),2,op(abc::Opcode::kLDA_V8),0});
  bytes.insert(bytes.end(),{op(abc::Opcode::kISTRUE),op(abc::Opcode::kRETURN)});
  std::optional<FunctionInput> input;
  const auto graph = Import(bytes,1,&input,profile);
  bool phi = false;
  for (const auto& value : graph.values) if (value.life == analysis::ValueLife::kLive &&
      std::holds_alternative<analysis::PhiDefinition>(value.origin)) {
    phi = true; Check(value.domain.IsBoolean() == !mixed);
  }
  Check(phi);
  return Source(graph,true,&*input,false,converted && !mixed && count == 0);
}
std::string BooleanDecision(unsigned count, abc::ProfileId profile) {
  const auto op = [](abc::Opcode value) {return static_cast<std::uint8_t>(value);};
  std::vector<std::uint8_t> bytes;
  std::vector<std::size_t> branches;
  for (const auto value : {abc::Opcode::kLDNULL,abc::Opcode::kLDUNDEFINED}) {
    bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),1,
        op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16),0,0,0,op(abc::Opcode::kSTA_V8),0,
        op(value),op(abc::Opcode::kSTRICTEQ_IMM8_V8),0,0});
    branches.push_back(bytes.size()); bytes.insert(bytes.end(),{op(abc::Opcode::kJNEZ_IMM8),0});
  }
  bytes.insert(bytes.end(),{op(abc::Opcode::kLDTRUE),op(abc::Opcode::kSTA_V8),0});
  const auto jump = bytes.size(); bytes.insert(bytes.end(),{op(abc::Opcode::kJMP_IMM8),0});
  for (const auto branch : branches) bytes[branch+1] = static_cast<std::uint8_t>(bytes.size()-branch);
  bytes.insert(bytes.end(),{op(abc::Opcode::kLDFALSE),op(abc::Opcode::kSTA_V8),0});
  bytes[jump+1] = static_cast<std::uint8_t>(bytes.size()-jump);
  bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),0});
  for (unsigned i = 0; i < count; ++i) bytes.insert(bytes.end(),{
      op(abc::Opcode::kSTA_V8),0,op(abc::Opcode::kJMP_IMM8),2,op(abc::Opcode::kLDA_V8),0});
  bytes.insert(bytes.end(),{op(abc::Opcode::kISTRUE),op(abc::Opcode::kRETURN)});
  std::optional<FunctionInput> input;
  const auto graph = Import(bytes,1,&input,profile);
  return Source(graph,true,&*input,false,count == 0,count == 0);
}
int main(int argc, char** argv) {
  if (argc == 1) {
    ClosedSelectionPrefix(false);
    ClosedSelectionPrefix(true);
    SavedSpreadPredicate(false);
    SavedSpreadPredicate(true);
    ArraySelectionPrefix();
    for (const auto spread_depth : {0U, 1U, 2U}) {
      NestedSpreadSelection(false, spread_depth);
      NestedSpreadSelection(true, spread_depth);
    }
    for (const bool split : {false, true}) for (const bool renamed : {false, true})
      ArrayDecision(split, renamed, false);
    ArrayDecision(false, false, true);
  }
  if (argc == 2 && std::string_view(argv[1]) == "--array-decision-sources") {
    std::cout << '[';
    for (const bool split : {false, true}) for (const bool renamed : {false, true}) {
      if (split || renamed) std::cout << ',';
      std::cout << ArrayDecision(split, renamed, false);
    }
    std::cout << "]\n";
    return 0;
  }
  if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--replayed-decision-sources")) {
    const bool emit = argc == 2;
    if (emit) std::cout << '[';
    for (const bool split : {false, true}) for (const bool arm_effects : {false, true}) {
      const auto source = ReplayDecision(split, arm_effects);
      if (emit) {
        if (split || arm_effects) std::cout << ',';
        std::cout << source;
      }
    }
    if (emit) { std::cout << "]\n"; return 0; }
  }
  if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--retained-joint-sources")) {
    const bool emit = argc == 2;
    if (emit) std::cout << '[';
    for (const bool split : {false, true}) for (const bool late : {false, true}) {
      const auto source = RetainedJointDecision(split, late);
      if (emit) {
        if (split || late) std::cout << ',';
        std::cout << source;
      }
    }
    if (emit) { std::cout << "]\n"; return 0; }
  }
  if (argc == 2 && std::string_view(argv[1]) == "--selection-lifetime") {
    SelectionLifetime();
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--literal-arm") {
    using namespace analysis;
    for (const unsigned count : {1U, 200U, 201U, 400U, 800U}) {
      const auto graph = ConditionalLiteralCall(false, false, count,
          abc::ProfileId::kDynamic1206, nullptr, true);
      const auto result = BuildEvaluationPlan(graph);
      Check(std::holds_alternative<EvaluationPlan>(result));
      const auto& plan = std::get<EvaluationPlan>(result);
      Check(std::holds_alternative<CallPlan>(BuildCallPlan(graph, plan)));
      Check(!std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, plan)));
      std::vector<LiteralArmView> proofs;
      LiteralArmIndex index(graph, plan);
      for (const auto& object : plan.literals->objects) {
        const auto block = graph.ops[object.allocation.value].block;
        std::optional<EdgeId> entry; std::optional<UseId> phi;
        for (std::size_t i=0;i<graph.edges.size();++i)
          if (graph.edges[i].target==block) entry=EdgeId{static_cast<std::uint32_t>(i)};
        for (std::size_t i=0;i<graph.uses.size();++i)
          if (graph.uses[i].life==ValueLife::kLive && graph.uses[i].role==OperandRole::kPhiInput &&
              std::get_if<ValueId>(&graph.uses[i].operand) &&
              *std::get_if<ValueId>(&graph.uses[i].operand)==*graph.ops[object.allocation.value].result)
            phi=UseId{static_cast<std::uint32_t>(i)};
        Check(entry && phi);
        const auto proof=index.Prove(*entry,*phi); Check(std::holds_alternative<LiteralArmView>(proof));
        proofs.push_back(std::get<LiteralArmView>(proof));
      }
      Check(proofs.size()==count);

      if(count!=1) continue;
      for(unsigned mutation=0;mutation<5;++mutation) {
        auto wrong=proofs.front();
        if(mutation==0) ++wrong.entry.value;
        if(mutation==1) ++wrong.exit.value;
        if(mutation==2) ++wrong.value.value;
        if(mutation==3) ++wrong.events;
        if(mutation==4) ++wrong.phi.value;
        bool rejected=false;
        try {LiteralArmIndex independent(graph,plan); independent.Verify(wrong);}
        catch(LiteralEventError) {rejected=true;}
        Check(rejected);
      }
      // Mutate the original catch correspondence, not just the emitted view.
      {
        auto caught=graph; bool changed=false;
        for(auto& exit:caught.exceptional_exits) if(exit.op==proofs.front().allocation) {
          exit.handler=ValueHandler{}; changed=true; break;
        }
        Check(changed); bool refused=false;
        try {LiteralArmIndex independent(caught,plan);
          const auto result=independent.Prove(proofs.front().entry,proofs.front().phi);
          refused=std::holds_alternative<LiteralArmError>(result);
        } catch(LiteralEventError) {refused=true;}
        Check(refused);
      }
      for(unsigned mutation=0;mutation<3;++mutation) {
        auto wrong=BuildLiteralEventView(graph,*plan.literals);
        const auto root=proofs.front().allocation.value;
        const auto definition=plan.literals->definitions.front().value;
        if(mutation==0) std::swap(wrong.events[root],wrong.events[definition]);
        if(mutation==1) wrong.events[root]->exception_exit.reset();
        if(mutation==2) wrong.events[definition]=wrong.events[root];
        bool refused=false;
        try {VerifyLiteralEventView(graph,*plan.literals,wrong);}
        catch(LiteralEventError) {refused=true;}
        Check(refused);
      }
      for(const bool missing:{false,true}) {
        auto wrong=plan;
        for(std::size_t i=0;i<graph.ops.size();++i) {
          if(!std::holds_alternative<ValueNamedRead>(graph.ops[i].operation) ||
             wrong.operations[i].kind!=EvaluationKind::kInline) continue;
          if(missing) wrong.operations[i].consumer.reset();
          else wrong.operations[i].consumer=proofs.front().phi;
          break;
        }
        Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,wrong)));
      }
    }
    return 0;
  }

  if (argc == 2 && std::string_view(argv[1]) == "--boolean-phi-sources") {
    for (const auto profile : {abc::ProfileId::kDynamic1202,abc::ProfileId::kDynamic1206,abc::ProfileId::kDynamic1301})
      for (const bool mixed : {false,true}) for (const bool converted : {false,true})
        for (const auto count : {0U,200U,201U,402U}) {
        const auto source = BooleanPhi(count,mixed,converted,profile);
        if (!mixed && !converted) Check(source.find("typeof") == std::string::npos);
        std::cout << nlohmann::json{{"profile",static_cast<unsigned>(profile)},
            {"mixed",mixed},{"converted",converted},{"copies",count},{"source",source}} << '\n';
      }
    for (const auto profile : {abc::ProfileId::kDynamic1202,abc::ProfileId::kDynamic1206,abc::ProfileId::kDynamic1301})
      for (const auto count : {0U,200U,201U,402U})
        std::cout << nlohmann::json{{"profile",static_cast<unsigned>(profile)},
            {"mixed",false},{"converted",false},{"compound",true},{"copies",count},
            {"source",BooleanDecision(count,profile)}} << '\n';
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--retained-selection-source") {
    std::cout << Source(RetainedSelection()) << "\n"; return 0;
  }
  if (argc == 1) {
    const auto graph = RetainedSelection(); const auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
    Check(std::holds_alternative<CallPlan>(BuildCallPlan(graph,plan)));
    Check(!Source(graph).empty());
    unsigned retained = 0;
    for (std::size_t i = 0; i < graph.values.size(); ++i) {
      if (graph.values[i].life != analysis::ValueLife::kLive ||
          !std::holds_alternative<analysis::PhiDefinition>(graph.values[i].origin)) continue;
      const analysis::ValueId value{static_cast<std::uint32_t>(i)};
      Check(HasRetainedEvaluationValue(graph, plan, value)); ++retained;
      auto invalid = plan; invalid.phis.reset();
      Check(!HasRetainedEvaluationValue(graph, invalid, value));
      Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, invalid)));
    }
    Check(retained >= 2);
  }

  if (argc == 2 && std::string_view(argv[1]) == "--call-snapshot-source") {
    std::cout << Source(GetterSelections(2, false, true, false, nullptr, false, true)) << "\n"; return 0;
  }
  if (argc == 1) for (unsigned count : {1U, 2U, 200U, 201U}) {
    const auto graph = GetterSelections(count, false, true, false, nullptr, false, true);
    Check(!Source(graph).empty());
    const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
    Check(std::holds_alternative<CallPlan>(BuildCallPlan(graph, evaluation)));
    for (std::size_t i = 0; i < graph.ops.size(); ++i)
      if (evaluation.operations[i].kind == EvaluationKind::kPredicateSnapshot) {
        auto forged = evaluation; forged.operations[i].consumer.reset();
        Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, forged)));
        break;
      }
  }
  if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--forwarded-selection-sources")) {
    const bool emit = argc == 2;
    if (emit) std::cout << '[';
    bool first = true;
    for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
      for (const auto count : {1U, 2U, 200U, 201U, 402U}) {
        std::optional<FunctionInput> input;
        const auto graph = ForwardedSelection(count, false, profile, &input);
        const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
        const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
        const auto selections = FindSelectionExpressions(graph, control, evaluation);
        unsigned forwarded = 0;
        for (const auto& selection : selections) {
          if (!selection.forwarded) continue;
          ++forwarded;
          if (count != 1) continue;
          auto forged = evaluation;
          forged.logical_values[selection.merged.value].reset();
          Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, forged)));
          forged = evaluation;
          forged.operations[selection.branch.value].consumer = graph.ops[selection.boolean.value].first_use;
          Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, forged)));
        }
        Check(forwarded == count);
        const auto source = Source(graph, true, &*input, false);
        Check(source.find("if (") == std::string::npos && !abcd::test::HasNumberedName(source, "result"));
        if (emit) { if (!first) std::cout << ','; first = false; std::cout << source; }
      }
      const auto blocked = ForwardedSelection(1, true, profile);
      const auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(blocked));
      Check(std::get<CallPlanFailure>(BuildCallPlan(blocked, plan)) == CallPlanError::kReference);
      const auto late = Source(ForwardedSelection(1, false, profile, nullptr, true));
      Check(late.find("if (") == std::string::npos && abcd::test::HasNumberedName(late, "result"));
      if (emit) std::cout << ',' << late;
      const auto retained = Source(ForwardedSelection(1, true, profile, nullptr, true));
      Check(retained.find("debugger;") != std::string::npos && retained.find("if (") != std::string::npos);
    }
    if (emit) { std::cout << "]\n"; return 0; }
  }
  if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--member-chain-sources")) {
    const bool emit = argc == 2;
    if (emit) std::cout << '[';
    bool first = true;
    for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
      for (const auto count : {1U, 200U, 201U, 400U}) {
        std::optional<FunctionInput> input;
        const auto graph = MemberChain(count, profile, &input);
        const auto source = Source(graph, false, &*input, false);
        Check(!abcd::test::HasNumberedName(source, "value"));
        Check(source.find(".call(") == std::string::npos);
        if (emit) { if (!first) std::cout << ','; first = false; std::cout << source; }
      }
      std::optional<FunctionInput> input;
      const auto shared = MemberChain(1, profile, &input, true);
      const auto shared_source = Source(shared, false, &*input, false);
      Check(abcd::test::HasNumberedName(shared_source, "value"));
      Check(shared_source.find(".call(") == std::string::npos);
      if (emit) std::cout << ',' << shared_source;
      const auto interrupted = MemberChain(1, profile, nullptr, false, true);
      const auto interrupted_plan = std::get<EvaluationPlan>(BuildEvaluationPlan(interrupted));
      Check(std::get<CallPlanFailure>(BuildCallPlan(interrupted, interrupted_plan)) == CallPlanError::kReference);
      const auto mismatched = MemberChain(1, profile, nullptr, false, false, true);
      const auto mismatched_plan = std::get<EvaluationPlan>(BuildEvaluationPlan(mismatched));
      Check(std::get<CallPlanFailure>(BuildCallPlan(mismatched, mismatched_plan)) == CallPlanError::kReceiver);
    }
    if (emit) { std::cout << "]\n"; return 0; }
  }
  const auto decision_call = DecisionCall();
  const auto decision_evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(decision_call));
  Check(std::holds_alternative<CallPlan>(BuildCallPlan(decision_call, decision_evaluation)));
  const auto decision_source = Source(decision_call);
  Check(decision_source.find("if (") == std::string::npos && decision_source.find(" ? ") != std::string::npos);
  if (argc == 2 && std::string_view(argv[1]) == "--decision-source") {
    std::cout << decision_source << '\n'; return 0;
  }
  if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--decision-sources")) {
    const bool emit = argc == 2;
    if (emit) std::cout << '[';
    bool first = true;
    for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
      for (const auto count : {1U, 200U, 201U, 400U}) {
        std::optional<FunctionInput> input;
        const auto graph = DecisionCall(count, false, profile, &input);
        const auto source = Source(graph, true, &*input, false);
        Check(source.find("if (") == std::string::npos && !abcd::test::HasNumberedName(source, "result") &&
            source.find(".call(") == std::string::npos);
        if (emit) { if (!first) std::cout << ','; first = false; std::cout << source; }
      }
      const auto interrupted = DecisionCall(1, true, profile);
      const auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(interrupted));
      Check(std::get<CallPlanFailure>(BuildCallPlan(interrupted, plan)) == CallPlanError::kReference);
    }
    if (emit) { std::cout << "]\n"; return 0; }
  }
  for (const auto count : {1U, 2U, 16U, 200U, 201U}) {
    const auto raw = BooleanConversions(count, false);
    const auto compared = BooleanConversions(count, true);
    Check(std::count(raw.begin(), raw.end(), '!') == 2);
    Check(std::count(compared.begin(), compared.end(), '!') == 0);
  }
  if (argc == 2 && std::string_view(argv[1]) == "--boolean-sources") {
    std::cout << '[' << BooleanConversions(201, false) << ',' << BooleanConversions(201, true) << "]\n";
    return 0;
  }
  Check(!Source(GetterSelections(2, false, true, false, nullptr, true)).empty());
  for (const unsigned count : {1U, 2U, 16U, 200U, 201U})
    Check(!Source(OptionalAccess(false, count, false, false, false, true)).empty());
  Check(!Source(OptionalAccess(false, 1, false, false, false, false, true)).empty());
  if (argc == 2 && std::string_view(argv[1]) == "--empty-tail-sources") {
    std::cout << "[" << Source(OptionalAccess(false, 1, false, false, false, true)) << ","
              << Source(OptionalAccess(false, 1, false, false, false, false, true)) << "]\n";
    return 0;
  }
  {
    // The empty arm's copy is the identity on the joined binding; readable
    // slice 3 may drop the empty else, but the effectful arm's copy and the
    // joined result must both survive.
    const auto source = Source(GuardedCopy());
    Check(source.find("debugger;\n    value2 = value.items;") != std::string::npos);
    Check(source.find("return value2;") != std::string::npos);
  }
  if (argc == 2 && std::string_view(argv[1]) == "--polarity-sources") {
    std::cout << "[" << Source(GuardedRead(false, false)) << "," << Source(GuardedRead(false, true))
              << "," << Source(GuardedRead(true, false)) << "," << Source(GuardedRead(true, true)) << "]\n";
    return 0;
  }
  for (const unsigned count : {1U, 2U, 16U, 200U, 201U}) {
    const auto text = Source(GuardedRead(true, false, count));
    Check(text.find("else") == std::string::npos);
  }
  for (const unsigned count : {1U, 2U, 16U, 200U, 201U}) {
    std::optional<FunctionInput> input;
    const auto graph = GetterSelections(count, false, true, false, &input);
    Check(input && graph.ops.size() > input->Input().instructions.size());
    Check(!Source(graph, true, &*input).empty());
  }
  if (argc == 2 && std::string_view(argv[1]) == "--getter-selections-source") {
    std::cout << Source(GetterSelections()) << "\n";
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--buffered-suffix-source") {
    std::cout << Source(BufferedSelections(2, false, true, 2)) << "\n";
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--buffered-selections-source") {
    std::cout << Source(BufferedSelections()) << "\n";
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--buffered-call-source") {
    std::cout << Source(BufferedOptionalAccess(true, true)) << "\n";
    return 0;
  }
  for (unsigned count : {2U, 3U, 16U, 64U, 128U, 200U, 201U, 256U}) {
    const auto text = Source(BufferedSelections(count));
    Check(!abcd::test::HasNumberedName(text, "value") && !abcd::test::HasNumberedName(text, "result"));
    std::size_t found = 0, offset = 0;
    while ((offset = text.find("?.", offset)) != std::string::npos) { ++found; offset += 2; }
    Check(found == count && text.find(" ? ") == std::string::npos);
  }
  Check(!abcd::test::HasNumberedName(Source(BufferedSelections(2, false, false)), "value"));
  const auto interrupted = BufferedSelections(2, true);
  const auto interrupted_plan = std::get<EvaluationPlan>(BuildEvaluationPlan(interrupted));
  Check(interrupted_plan.logical_objects.empty());
  Check(std::get<CallPlanFailure>(BuildCallPlan(interrupted, interrupted_plan)) == CallPlanError::kReference);
  const auto multiple_fields = BufferedSelections();
  const auto multiple_plan = std::get<EvaluationPlan>(BuildEvaluationPlan(multiple_fields));
  for (const auto& object : multiple_plan.literals->objects) {
    if (object.count != 2) continue;
    auto wrong = multiple_plan;
    const auto first = wrong.literals->definitions[object.first];
    wrong.operations[first.value] = {EvaluationKind::kRoot, {}, {}};
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(multiple_fields, wrong)));
    wrong = multiple_plan; wrong.logical_objects[object.allocation.value] = first;
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(multiple_fields, wrong)));
  }
  for (unsigned depth : {1U, 2U, 16U, 64U, 200U, 201U}) {
    const auto text = Source(BufferedSelections(2, false, true, depth));
    Check(!abcd::test::HasNumberedName(text, "value") && !abcd::test::HasNumberedName(text, "result"));
  }
  Check(!abcd::test::HasNumberedName(Source(BufferedSelections(201, false, true, 1)), "value"));
  const auto suffix_gap = BufferedSelections(2, false, true, 2, true);
  const auto suffix_gap_plan = std::get<EvaluationPlan>(BuildEvaluationPlan(suffix_gap));
  Check(suffix_gap_plan.logical_objects.empty());
  Check(std::get<CallPlanFailure>(BuildCallPlan(suffix_gap, suffix_gap_plan)) == CallPlanError::kReference);
  const auto suffix_graph = BufferedSelections(2, false, true, 2);
  const auto suffix_plan = std::get<EvaluationPlan>(BuildEvaluationPlan(suffix_graph));
  for (const auto& object : suffix_plan.literals->objects) for (unsigned i = 0; i < object.count; ++i) {
    const auto field = suffix_plan.literals->definitions[object.first + i];
    const auto value = std::get<analysis::ValueId>(suffix_graph.uses[suffix_graph.ops[field.value].first_use.value + 1].operand);
    const auto producer = std::get<analysis::OpResult>(suffix_graph.values[value.value].origin).op;
    auto wrong = suffix_plan; wrong.operations[producer.value].consumer = suffix_graph.ops[field.value].first_use;
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(suffix_graph, wrong)));
    wrong = suffix_plan; wrong.operations[producer.value] = {EvaluationKind::kRoot, {}, TemporaryReason::kEffectSnapshot};
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(suffix_graph, wrong)));
  }
  for (unsigned count : {2U, 3U, 16U, 64U, 200U, 201U}) {
    const auto getters = GetterSelections(count);
    const auto text = Source(getters);
    Check(text.find("if (") == std::string::npos && !abcd::test::HasNumberedName(text, "result"));
    const auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(getters));
    unsigned snapshots = 0;
    for (std::size_t i = 0; i < plan.operations.size(); ++i) {
      if (plan.operations[i].kind != EvaluationKind::kPredicateSnapshot) continue;
      ++snapshots;
      if (count != 2) continue;
      auto wrong = plan; wrong.operations[i].temporary = TemporaryReason::kEffectSnapshot;
      Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(getters, wrong)));
      wrong = plan; wrong.operations[i].consumer.reset();
      Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(getters, wrong)));
    }
    Check(snapshots == count);
  }
  Check(!Source(GetterSelections(2, false, true, true)).empty());
  const auto getter_gap = GetterSelections(2, true);
  const auto getter_gap_plan = std::get<EvaluationPlan>(BuildEvaluationPlan(getter_gap));
  for (const auto& operation : getter_gap_plan.operations) Check(operation.kind != EvaluationKind::kPredicateSnapshot);
  Check(std::get<CallPlanFailure>(BuildCallPlan(getter_gap, getter_gap_plan)) == CallPlanError::kReference);
  bool forged_gap = false;
  for (std::size_t i = 0; i < getter_gap.ops.size() && !forged_gap; ++i) {
    if (getter_gap_plan.operations[i].temporary != TemporaryReason::kMultipleUses ||
        !std::holds_alternative<analysis::ValueNamedRead>(getter_gap.ops[i].operation)) continue;
    for (std::size_t j = 0; j < getter_gap.uses.size(); ++j) {
      const auto& use = getter_gap.uses[j];
      const auto* owner = std::get_if<analysis::OpId>(&use.owner);
      const auto* value = std::get_if<analysis::ValueId>(&use.operand);
      if (!owner || !value || getter_gap.ops[i].result != *value ||
          getter_gap.ops[owner->value].block != getter_gap.ops[i].block ||
          !std::holds_alternative<analysis::ValueBinary>(getter_gap.ops[owner->value].operation)) continue;
      auto wrong = getter_gap_plan;
      wrong.operations[i] = {EvaluationKind::kPredicateSnapshot,
          analysis::UseId{static_cast<std::uint32_t>(j)}, TemporaryReason::kMultipleUses};
      Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(getter_gap, wrong)));
      forged_gap = true; break;
    }
  }
  Check(forged_gap);
  // Native object arguments must retain the original early member Reference.
  const auto buffered_call = BufferedOptionalAccess(true, true);
  const auto buffered_evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(buffered_call));
  const auto buffered_binding = BuildCallPlan(buffered_call, buffered_evaluation);
  Check(std::holds_alternative<CallPlan>(buffered_binding));
  Check(!abcd::test::HasNumberedName(Source(buffered_call), "value"));
  Check(Source(buffered_call).find("value.items({probe:") != std::string::npos);
  Check(!Source(BufferedOptionalAccess(true, false)).empty());
  Check(!abcd::test::HasNumberedName(Source(BufferedOptionalAccess()), "value"));
  for (const auto barrier : {BufferedBarrier::kBeforeAllocation, BufferedBarrier::kAfterAllocation,
                            BufferedBarrier::kBeforeCall}) {
    const auto blocked = BufferedOptionalAccess(true, true, barrier);
    const auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(blocked));
    Check(std::get<CallPlanFailure>(BuildCallPlan(blocked, plan)) == CallPlanError::kReference);
  }
  const auto shared_object = BufferedOptionalAccess(true, true, BufferedBarrier::kNone, true);
  const auto shared_plan = std::get<EvaluationPlan>(BuildEvaluationPlan(shared_object));
  // Both arguments read one retained allocation. Its field may be
  // composed locally, but neither argument can own the allocation.
  Check(shared_plan.literals && shared_plan.literals->objects.size() == 1);
  const auto& shared_literal = shared_plan.literals->objects.front();
  const auto shared_id = shared_literal.allocation.value;
  Check(shared_plan.operations[shared_id].kind == EvaluationKind::kRoot);
  Check(!shared_plan.operations[shared_id].consumer);
  Check(shared_literal.count == 1 && shared_id < shared_plan.logical_objects.size());
  Check(shared_plan.logical_objects[shared_id] == shared_plan.literals->definitions[shared_literal.first]);
  Check(std::get<CallPlanFailure>(BuildCallPlan(shared_object, shared_plan)) == CallPlanError::kReference);
  Check(!buffered_evaluation.logical_objects.empty());
  for (std::size_t i = 0; i < buffered_evaluation.logical_objects.size(); ++i) {
    if (!buffered_evaluation.logical_objects[i]) continue;
    const auto field = *buffered_evaluation.logical_objects[i];
    auto forged = buffered_evaluation;
    forged.logical_objects.clear();
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(buffered_call, forged)));
    forged = buffered_evaluation; forged.logical_objects.resize(1);
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(buffered_call, forged)));
    forged = buffered_evaluation; forged.logical_objects[i] = analysis::OpId{static_cast<std::uint32_t>(i)};
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(buffered_call, forged)));
    forged = buffered_evaluation; forged.operations[i].consumer = buffered_call.ops[field.value].first_use;
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(buffered_call, forged)));
    forged = buffered_evaluation; forged.operations[field.value] = {EvaluationKind::kRoot, {}, {}};
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(buffered_call, forged)));
  }
  for (unsigned count : {2U, 3U, 200U, 201U}) {
    const auto text = Source(ConditionalDiamond(false, count));
    std::size_t found = 0, offset = 0;
    while ((offset = text.find(" ? ", offset)) != std::string::npos) { ++found; offset += 3; }
    Check(found == count);
  }
  const auto uncontracted = Source(ConditionalDiamond(false, 1, true));
  Check(uncontracted.find("debugger;") != std::string::npos && uncontracted.find(" ? ") == std::string::npos);
  const auto raw_predicate = ConditionalDiamond(false, 1, false, true);
  const auto raw_control = std::get<ControlPlan>(BuildControlPlan(raw_predicate));
  const auto raw_evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(raw_predicate));
  Check(FindSelectionExpressions(raw_predicate, raw_control, raw_evaluation).empty());
  Check(!Source(ConditionalCall(true)).empty());
  Check(!Source(ConditionalCall(false)).empty());
  Check(Source(ConditionalLiteralCall()).find(" ? ") != std::string::npos);
  Check(Source(ConditionalLiteralCall(true)).find(" ? ") != std::string::npos);
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301})
    for (const bool getter : {false, true}) {
      std::optional<FunctionInput> input;
      const auto graph = ConditionalLiteralCall(getter, false, 1, profile, &input);
      Check(Source(graph, true, &*input, false).find(" ? ") != std::string::npos);
      const auto blocked = ConditionalLiteralCall(getter, true, 1, profile);
      auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(blocked));
      Check(std::get<CallPlanFailure>(BuildCallPlan(blocked, plan)) == CallPlanError::kReference);
      for (std::size_t i = 0; i < blocked.ops.size(); ++i) {
        if (!std::holds_alternative<analysis::ValueObjectAllocation>(blocked.ops[i].operation)) continue;
        auto forged = plan;
        const auto value = *blocked.ops[i].result;
        for (auto at = blocked.values[value.value].first_use; at; at = blocked.uses[at->value].next) {
          if (!std::holds_alternative<analysis::ValueId>(blocked.uses[at->value].owner)) continue;
          forged.operations[i] = {EvaluationKind::kPhiInput, *at, {}};
          Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(blocked, forged)));
        }
      }
    }
  for (const unsigned count : {200U, 201U, 402U}) {
    const auto text = Source(ConditionalLiteralCall(true, false, count));
    std::size_t found = 0, offset = 0;
    while ((offset = text.find(" ? ", offset)) != std::string::npos) { ++found; offset += 3; }
    Check(found == count && !abcd::test::HasNumberedName(text, "result"));
  }
  Check(Source(ConditionalDiamond()).find(" ? ") != std::string::npos);
  Check(Source(ConditionalDiamond(true)).find(" ? ") != std::string::npos);
  Check(!Source(BufferedOptionalAccess()).empty());
  const auto optional = OptionalAccess();
  Check(optional.cfg_revision.value == 1);
  Check(Source(optional).find("?.") != std::string::npos);
  Check(Source(optional).find("if (") == std::string::npos);
  Check(!Source(GuardedMemberCall()).empty());
  Check(!abcd::test::HasNumberedName(Source(OptionalCall(true)), "result"));
  Check(!Source(OptionalCall(false)).empty());
  const auto optional_control = std::get<ControlPlan>(BuildControlPlan(optional));
  auto optional_evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(optional));
  const auto selected = FindSelectionExpressions(optional, optional_control, optional_evaluation);
  Check(selected.size() == 2 && selected.front().parent && !selected.front().complete_phi && selected.back().complete_phi);
  const auto& partial = selected.front();
  optional_evaluation.logical_values.resize(optional.values.size());
  optional_evaluation.logical_values[partial.merged.value] = partial.branch;
  optional_evaluation.operations[partial.branch.value] = {EvaluationKind::kLogicalValue,
      optional.values[partial.merged.value].first_use, {}};
  Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(optional, optional_evaluation)));
  Check(Source(OptionalAccess(false, 1, true)).find(" ? ") != std::string::npos);
  const auto corridor = Source(OptionalAccess(false, 1, false, true));
  Check(corridor.find("debugger;") != std::string::npos && corridor.find(" ? ") == std::string::npos);
  const auto guarded = Source(OptionalAccess(false, 1, false, false, true));
  Check(guarded.find("debugger;") != std::string::npos && guarded.find("if (") != std::string::npos &&
      guarded.find(" ? ") != std::string::npos);
  auto repeated = optional;
  const auto revision = repeated.revision;
  const auto again = std::get<analysis::ValueSimplifyStats>(analysis::SimplifyValues(repeated, revision));
  Check(again.specialized_edges == 0 && repeated.revision == revision);
  for (unsigned count : {2U, 3U, 200U, 201U}) {
    const auto text = Source(OptionalAccess(false, count));
    std::size_t found = 0, offset = 0;
    while ((offset = text.find("?.", offset)) != std::string::npos) { ++found; offset += 2; }
    Check(found == count && text.find(" ? ") == std::string::npos);
    Check(text.find("if (") == std::string::npos);
  }
  for (unsigned count : {2U, 3U, 200U, 201U, 402U}) {
    const auto text = Source(NestedSelections(count));
    // Shared defaults can combine two guards into one conditional.
    std::size_t found = 0, offset = 0;
    while ((offset = text.find("value !== void 0", offset)) != std::string::npos) { ++found; ++offset; }
    Check(text.find("value.probe") != std::string::npos);
    Check(found == count && text.find("if (") == std::string::npos);
  }
  const auto observable = OptionalAccess(true);
  Check(observable.cfg_revision.value == 0);
  const auto observable_control = std::get<ControlPlan>(BuildControlPlan(observable));
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(observable, observable_control)));
  const auto observable_source = Source(observable);
  Check(observable_source.find("debugger;") != std::string::npos);
  if (argc == 2 && std::string_view(argv[1]) == "--observable-optional-source") {
    std::cout << observable_source << '\n'; return 0;
  }

  if (argc == 2 && std::string_view(argv[1]) == "--literal-selection-sources") {
    std::cout << '['; bool first = true;
    for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301})
      for (const bool getter : {false, true}) {
        std::optional<FunctionInput> input;
        const auto graph = ConditionalLiteralCall(getter, false, 1, profile, &input);
        if (!first) std::cout << ',';
        first = false; std::cout << Source(graph, true, &*input, false);
      }
    std::cout << "]\n"; return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--getter-chain-sources") {
    const char* separator = "[";
    for (const auto count : kGetterChainLengths) {
      std::cout << separator << Source(Diamond(false, count, false, false, false, false, true));
      separator = ",";
    }
    std::cout << "]\n";
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--sources") {
    std::cout << "[" << Source(Diamond(false)) << "," << Source(Diamond(true)) << "," << Source(Diamond(false, 1, false, true))
              << "," << Source(Diamond(true, 1, false, true))
              << "," << Source(Diamond(false, 1, false, true, false, true))
              << "," << Source(Diamond(true, 1, false, true, false, true))
              << "," << Source(CallDiamond(false, false)) << "," << Source(CallDiamond(true, false))
              << "," << Source(CallDiamond(false, false, false, true))
              << "," << Source(CallDiamond(true, false, false, true))
              << "," << Source(CallDiamond(false, true)) << "," << Source(CallDiamond(true, true)) << "," << Source(optional) << "," << Source(OptionalAccess(false, 2)) << "," << Source(BufferedOptionalAccess()) << "," << Source(BufferedOptionalAccess(true, false)) << "," << Source(ConditionalDiamond()) << "," << Source(ConditionalDiamond(true)) << "," << Source(ConditionalCall(true)) << "," << Source(ConditionalCall(false)) << "," << Source(OptionalAccess(false, 1, true)) << "," << Source(OptionalCall(true)) << "," << Source(OptionalCall(false)) << "," << Source(NestedSelections(3)) << "," << Source(buffered_call) << "," << Source(BufferedSelections()) << "," << Source(BufferedSelections(2, false, false)) << "," << Source(BufferedSelections(2, false, true, 2)) << "," << Source(GetterSelections()) << "," << Source(GetterSelections(2, false, false)) << "," << Source(GetterSelections(2, false, true, true)) << "," << Source(GetterSelections(2, false, true, false, nullptr, true)) << "]\n";
    return 0;
  }
  for (const bool negate : {false, true}) for (const bool direct : {false, true}) {
    for (const unsigned count : {1U, 200U, 201U, 402U}) {
      const auto graph = Diamond(negate, count, direct);
      const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
      const auto regions = FindLogicalRegions(graph, control);
      Check(regions.size() == count);
      for (const auto& region : regions) {
        Check(region.operation == (negate ? TreeLogical::kAnd : TreeLogical::kOr));
        Check(region.keep.has_value() != direct);
        Check(graph.values[region.merged.value].life == analysis::ValueLife::kLive);
      }
    }
  }
  for (const bool negate : {false, true}) for (const bool direct : {false, true})
    Check(!abcd::test::HasNumberedName(Source(Diamond(negate, 1, direct)), "value"));
  for (const unsigned count : {200U, 201U, 402U}) Check(!Source(Diamond(false, count)).empty());
  Check(!Source(Diamond(true, 1, false, true)).empty());
  Check(!Source(Diamond(true, 1, false, true, false, true)).empty());
  Check(Source(Diamond(false)).find(" || ") != std::string::npos);
  Check(Source(Diamond(true)).find(" && ") != std::string::npos);
  const auto uncomposed = Source(Diamond(false, 1, true, false, true), false);
  Check(uncomposed.find("if (") != std::string::npos && uncomposed.find("debugger;") != std::string::npos);
  Check(uncomposed.find(" || ") == std::string::npos);
  CallArguments();
  LogicalLefts();
  SelectionLifetime();
  PhiInputs();
  Negatives();
}
