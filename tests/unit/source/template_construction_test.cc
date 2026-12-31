// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/template_construction.h"

#include <cstdlib>
#include <iostream>
#include <source_location>

#include "../../../src/source/evaluation_plan.h"
#include "../../../src/source/expression_constants.h"
#include "../../../src/source/original_flow.h"
#include "../../../src/source/template_literal.h"
#include "../../../src/source/template_tree.h"
#include "abcd/analysis/semantic_ir.h"
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
namespace {
void Check(bool value, std::source_location where = std::source_location::current()) {
  if (!value) {
    std::cerr << where.file_name() << ':' << where.line() << '\n';
    std::abort();
  }
}
struct Fixture {
  ValueProgram g;
  std::vector<ValueId> aliases;
};
Fixture Make(std::uint32_t count, bool spread = false) {
  Fixture f;
  auto& g = f.g;
  g.blocks.resize(1);
  g.values.push_back(
      {EntryDefinition{ParameterEntry{0}}, ValueKinds::Language(), {}});
  auto add = [&](ValueOperation operation,
                 std::vector<std::pair<OperandRole, ValueOperand>> inputs,
                 bool result, LanguageEffect effects = LanguageEffect::kNone,
                 bool throws = false) {
    OpId id{static_cast<std::uint32_t>(g.ops.size())};
    UseId first{static_cast<std::uint32_t>(g.uses.size())};
    std::optional<ValueId> value;
    if (result) {
      value = ValueId{static_cast<std::uint32_t>(g.values.size())};
      g.values.push_back({OpResult{id, {}},
                          std::holds_alternative<ValueString>(operation)
                              ? ValueKinds::String()
                              : ValueKinds::Language(),
                          {}});
    }
    for (const auto& [role, input] : inputs) {
      UseId use{static_cast<std::uint32_t>(g.uses.size())};
      g.uses.push_back({id, role, ReadPurpose::kOperand, input});
      if (const auto* v = std::get_if<ValueId>(&input)) {
        auto old = g.values[v->value].first_use;
        g.uses.back().next = old;
        if (old) g.uses[old->value].previous = use;
        g.values[v->value].first_use = use;
      }
    }
    g.origins.push_back({{id.value}, {id.value}, {}});
    g.ops.push_back({operation,
                     {0},
                     g.blocks[0].op_count++,
                     first,
                     static_cast<std::uint32_t>(inputs.size()),
                     value,
                     effects,
                     effects,
                     throws ? ExceptionalCompletion::kMayThrow
                            : ExceptionalCompletion::kImpossible,
                     {id.value}});
    if (throws) g.exceptional_exits.push_back({id, {id.value}, effects, {}});
    return value;
  };
  const auto effects = LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite |
                       LanguageEffect::kUserCode | LanguageEffect::kAllocation;
  std::optional<ValueId> outer;
  if (spread) outer = add(ValueArrayAllocation{}, {}, true, LanguageEffect::kAllocation);
  const auto raw = *add(ValueArrayAllocation{}, {}, true,
                        LanguageEffect::kAllocation),
             cooked = *add(ValueArrayAllocation{}, {}, true,
                           LanguageEffect::kAllocation);
  const auto define = [&](ValueId array, std::uint32_t index,
                          ValueOperand value) {
    add(ValueComputedOwnWrite{PropertyNameSetting::kNone,
                              OwnWriteKind::kDefineField},
        {{OperandRole::kBase, array},
         {OperandRole::kKey,
          analysis::IntegerLiteral{static_cast<std::int32_t>(index)}},
         {OperandRole::kStoredValue, value}},
        false, effects, true);
  };
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto r = *add(ValueString{abc::PoolIndex{i * 2}}, {}, true);
    define(raw, i, r);
    const auto c = *add(ValueString{abc::PoolIndex{i * 2 + 1}}, {}, true);
    define(cooked, i, c);
  }
  const auto carrier =
      *add(ValueArrayAllocation{}, {}, true, LanguageEffect::kAllocation);
  define(carrier, 0, raw);
  define(carrier, 1, cooked);
  const auto object =
      *add(ValueUnary{UnaryOperator::kTemplateObject},
           {{OperandRole::kInput, carrier}}, true, effects, true);
  std::vector<std::pair<OperandRole, ValueOperand>> args{
      {OperandRole::kCallee, ValueId{0}}, {OperandRole::kArgument, object}};
  for (std::uint32_t i = 1; i < count; ++i)
    args.push_back({OperandRole::kArgument,
                    analysis::IntegerLiteral{static_cast<std::int32_t>(i)}});
  const auto value =
      *add(ValueInvoke{InvokeReceiver::kUndefined, count}, args, true,
           LanguageEffect::kHeapRead | LanguageEffect::kHeapWrite |
               LanguageEffect::kUserCode,
           true);
  if (outer) {
    add(ValueArraySpread{}, {{OperandRole::kDestination, *outer},
        {OperandRole::kIndex, analysis::IntegerLiteral{0}}, {OperandRole::kSource, value}}, true, effects, true);
  }
  add(ValueReturn{}, {{OperandRole::kReturnValue, outer.value_or(value)}}, false);
  f.aliases.resize(g.values.size());
  for (std::uint32_t i = 0; i < f.aliases.size(); ++i) f.aliases[i] = {i};
  return f;
}
bool Proves(const Fixture& f) {
  try {
    return BuildTemplateConstructions(f.g, f.aliases,
                                      SourceContract::kLanguageSourceV7)
               .sites.size() == 1;
  } catch (TreeStructureError) {
    return false;
  }
}
Fixture Phased(Fixture f) {
  auto& g = f.g;
  const auto count = g.ops.size();
  g.blocks.clear();
  g.edges.clear();
  for (std::uint32_t i = 0; i < count; ++i) {
    auto& op = g.ops[i];
    op.block = {2 * i};
    op.order = 0;
    if (op.result)
      std::get<OpResult>(g.values[op.result->value].origin).commit =
          WorkBlockId{2 * i + 1};
    auto e = static_cast<std::uint32_t>(g.edges.size());
    g.edges.push_back({{2 * i}, {2 * i + 1}, FlowEdgeKind::kFallthrough, 0});
    g.blocks.push_back({{i}, 1, {e}, 1});
    g.phases.push_back({{2 * i}, {i}, ExceptionPhase::kBefore, OpId{i}});
    e = g.edges.size();
    if (i + 1 < count)
      g.edges.push_back(
          {{2 * i + 1}, {2 * (i + 1)}, FlowEdgeKind::kFallthrough, 0});
    g.blocks.push_back(
        {{i + 1}, 0, {e}, static_cast<std::uint8_t>(i + 1 < count)});
    g.phases.push_back({{2 * i + 1}, {i}, ExceptionPhase::kCommit, OpId{i}});
  }
  return f;
}
void SpreadTag() {
  constexpr auto contract = SourceContract::kLanguageSourceV7;
  for (const bool phased : {false, true}) {
    auto fixture = Make(1, true);
    if (phased) fixture = Phased(std::move(fixture));
    const auto& graph = fixture.g;
    EvaluationPlan plan;
    plan.aliases = fixture.aliases;
    plan.operations.resize(graph.ops.size());
    plan.flow = phased ? EvaluationFlow::kPhased : EvaluationFlow::kNormal;
    auto proof = std::make_shared<TemplateConstructions>(
        BuildTemplateConstructions(graph, fixture.aliases, contract));
    plan.templates = proof;
    std::vector<ExpressionConstant> constants(graph.ops.size());
    const ExpressionConstants view{constants};
    auto result = BuildArrayInitializations(graph, contract, view, {}, &plan);
    Check(std::holds_alternative<ArrayInitializationPlan>(result));
    const auto& arrays = std::get<ArrayInitializationPlan>(result);
    Check(arrays.arrays.size() == 1);
    const auto& site = proof->sites.front();
    Check(arrays.nested[site.operation.value] == site.argument);
    Check(std::holds_alternative<std::uint64_t>(VerifyArrayInitializationStructure(graph, arrays, &plan)));
    auto& events = proof->sites.front().events;
    std::swap(events[0], events[1]);
    Check(std::get<ArrayInitializationError>(VerifyArrayInitializationStructure(graph, arrays, &plan)) ==
          ArrayInitializationError::kOrder);
    events[0] = OpId{static_cast<std::uint32_t>(graph.ops.size())};
    Check(std::get<ArrayInitializationError>(VerifyArrayInitializationStructure(graph, arrays, &plan)) ==
          ArrayInitializationError::kCorrespondence);
  }
}
}  // namespace
int main() {
  SpreadTag();
  for (bool wide : {false, true}) {
    const auto op = wide ? abc::Opcode::kGETTEMPLATEOBJECT_IMM16
                         : abc::Opcode::kGETTEMPLATEOBJECT_IMM8;
    std::vector<std::uint8_t> bytes{static_cast<std::uint8_t>(op), 44};
    if (wide) bytes.push_back(1);
    auto decoded = std::get<abc::DecodedInstruction>(
        abc::DecodeInstruction(bytes, abc::ProfileId::kDynamic2400));
    const auto semantic = std::get<SemanticInstruction>(LiftSemanticInstruction(
        {{0}, decoded}, abc::ProfileId::kDynamic2400, 3));
    const auto& unary = std::get<UnaryExpression>(
        std::get<ScalarAssignment>(semantic.operation).expression);
    Check(unary.op == UnaryOperator::kTemplateObject);
    Check(semantic.effects.exceptional == ExceptionalCompletion::kMayThrow);
    decoded.operands[0].kind = abc::OperandKind::kRegister;
    Check(std::holds_alternative<SemanticFailure>(LiftSemanticInstruction(
        {{0}, decoded}, abc::ProfileId::kDynamic2400, 3)));
  }
  {
    FunctionTree tree;
    tree.identity.contract = SourceContract::kLanguageSourceV7;
    tree.texts = {u"a", u"b"};
    auto quasis = std::make_shared<std::vector<TemplateQuasi>>(
        std::initializer_list<TemplateQuasi>{{{0}, TextId{0}},
                                             {{1}, TextId{1}}});
    tree.expressions.push_back({GlobalNameExpr{{0}}, {0}});
    tree.expressions.push_back({TemplateObjectExpr{quasis}, {0}});
    tree.expressions.push_back({TreeLiteral{source::IntegerLiteral{3}}, {0}});
    tree.arguments = {{1}, {2}};
    tree.expressions.push_back(
        {CallExpr{{0}, {0, 2}, CallReference::kValue, {}}, {0}});
    const auto valid = [&]() {
      try {
        VerifyTemplateCalls(tree);
        return true;
      } catch (TreeStructureError) {
        return false;
      }
    };
    Check(valid());
    (*quasis)[0].cooked = TextId{1};
    Check(!valid());
    (*quasis)[0].cooked = TextId{0};
    std::swap(tree.arguments[0], tree.arguments[1]);
    Check(!valid());
    std::swap(tree.arguments[0], tree.arguments[1]);
    tree.expressions.push_back(tree.expressions.back());
    Check(!valid());
    tree.expressions.pop_back();
    std::get<CallExpr>(tree.expressions.back().expression).arguments.count = 1;
    Check(!valid());
  }

  {
    auto f = Make(1);
    f.g.input.sites.push_back(OpId{0});
    f.g.input.values.push_back(ValueId{0});
    EvaluationPlan plan;
    plan.aliases = f.aliases;
    plan.templates = std::make_shared<TemplateConstructions>(BuildTemplateConstructions(
        f.g, f.aliases, SourceContract::kLanguageSourceV7));
    FunctionTree tree;
    tree.identity.contract = SourceContract::kLanguageSourceV7;
    tree.texts = {u"a"};
    tree.expressions = {
        {GlobalNameExpr{{0}}, {0}},
        {TemplateObjectExpr{std::make_shared<const std::vector<TemplateQuasi>>(
             std::initializer_list<TemplateQuasi>{{{0}, TextId{0}}})},
         {0}},
        {CallExpr{{0}, {0, 1}, CallReference::kValue, {}}, {0}}};
    tree.arguments = {{1}};
    OriginalFlow original;
    std::vector<ExpressionConstant> constants(f.g.ops.size(), TextId{0});
    RetainTemplateInputs(f.g, plan, tree, ExpressionConstants{constants}, original);
    Check(original.templates && original.templates->input.input.sites.empty() &&
          original.templates->input.input.values.empty() &&
          original.templates->input.origins.size() == f.g.origins.size());
    original.value_revision = f.g.revision;
    original.cfg_revision = f.g.cfg_revision;
    original.blocks.assign(f.g.blocks.begin(), f.g.blocks.end());
    original.edges.assign(f.g.edges.begin(), f.g.edges.end());
    for (const auto& use : f.g.uses) original.uses.emplace_back(use);
    original.exceptional_exits.assign(f.g.exceptional_exits.begin(), f.g.exceptional_exits.end());
    for (const auto& op : f.g.ops)
      original.operations.push_back({op.block, op.first_use, op.use_count,
                                     op.result, op.normal, op.before_throw,
                                     op.exceptional, op.life, op.origin});
    const auto& site = original.templates->proof.sites.front();
    original.operations[site.operation.value].intrinsic_expression = ExprId{1};
    original.operations[site.call.value].intrinsic_expression = ExprId{2};
    const auto valid = [&]() {
      try {
        VerifyOriginalTemplates(tree, original);
        return true;
      } catch (TreeStructureError) {
        return false;
      }
    };
    Check(valid());
    tree.texts[0] = u"z";
    Check(!valid());
    tree.texts[0] = u"a";
    original.exceptional_exits.pop_back();
    Check(!valid());
    original.exceptional_exits.assign(f.g.exceptional_exits.begin(), f.g.exceptional_exits.end());
    original.uses[0].role = OperandRole::kCallee;
    Check(!valid());
    original.uses.clear();
    for (const auto& use : f.g.uses) original.uses.emplace_back(use);
    Check(valid());
    auto retained = std::make_shared<OriginalTemplates>(*original.templates);
    retained->proof.sites[0].exceptions.pop_back();
    original.templates = std::move(retained);
    Check(!valid());
  }
  // Template recovery identifies the tag's first argument before the
  // independent evaluation walk. Both proofs must use the same occurrence.
  for (bool phased : {false, true}) {
    auto f = phased ? Phased(Make(2)) : Make(2);
    const auto proof = BuildTemplateConstructions(
        f.g, f.aliases, SourceContract::kLanguageSourceV7);
    const auto& site = proof.sites.front();
    auto& op = f.g.ops[site.call.value];
    op.operand_provenance = OperandProvenance::kImported;
    const auto origin = f.g.origins[op.origin.value].site;
    for (std::uint32_t i = 0; i < op.use_count; ++i)
      f.g.uses[op.first_use.value + i].input = InputRead{origin, i};
    auto& argument = f.g.uses[site.argument.value];
    Check(!proof.hidden[site.argument.value] && Proves(f));
    argument.input.reset();
    Check(!Proves(f));
    argument.input = InputRead{origin, 2};
    Check(!Proves(f));
    argument.input = InputRead{origin, 1};
    argument.role = OperandRole::kReceiver;
    Check(!Proves(f));
    argument.role = OperandRole::kArgument;
    Check(Proves(f));
  }
  // Check both quasi counts and the requested substitution counts (Q = S + 1).
  for (auto count : {1U, 200U, 201U, 202U, 400U, 401U, 800U, 801U}) {
    const auto f = Make(count);
    Check(Proves(f));
    Check(Proves(Phased(f)));
    const auto proof = BuildTemplateConstructions(
        f.g, f.aliases, SourceContract::kLanguageSourceV7);
    Check(proof.sites[0].quasis.size() == count);
    Check(VerifyTemplateConstructions(
        f.g, f.aliases, SourceContract::kLanguageSourceV7, proof));
    auto broken = proof;
    broken.sites[0].quasis[0].raw.value++;
    Check(!VerifyTemplateConstructions(
        f.g, f.aliases, SourceContract::kLanguageSourceV7, broken));
    broken = proof;
    broken.sites[0].events.pop_back();
    Check(!VerifyTemplateConstructions(
        f.g, f.aliases, SourceContract::kLanguageSourceV7, broken));
    broken = proof;
    broken.sites[0].exceptions[0].handler =
        ValueHandler{{{0}, {0}, {123}}, {0}};
    Check(!VerifyTemplateConstructions(
        f.g, f.aliases, SourceContract::kLanguageSourceV7, broken));
    auto wrong = f;
    wrong.g.exceptional_exits.erase(wrong.g.exceptional_exits.begin());
    Check(!Proves(wrong));
    wrong = f;
    wrong.g.uses[wrong.g.ops[3].first_use.value + 1].operand =
        analysis::IntegerLiteral{10};
    Check(!Proves(wrong));
    wrong = f;
    wrong.g.uses[wrong.g.ops.back().first_use.value].operand =
        *wrong.g.ops[0].result;
    Check(!Proves(wrong));
    wrong = f;
    wrong.g.ops[3].operation = ValuePropertyWrite{};
    Check(!Proves(wrong));
  }
  for (auto length : {200U, 201U, 400U, 800U}) {
    std::u16string raw(length, u'a');
    Check(CookTemplateRaw(raw) == raw);
  }
  const auto cook = [](std::u16string_view raw) {
    return CookTemplateRaw(raw);
  };
  Check(cook(u"a\\n\\u0062\\x63\\u{1f600}") == u"a\nbc\U0001f600");
  Check(cook(u"\\`\\${\\\\") == u"`${\\");
  Check(cook(u"a\\\nb") == u"ab");
  Check(cook(u"a\n") == u"a\n");
  for (auto raw :
       {u"\\xG", u"\\u{}", u"\\u{110000}", u"\\8", u"\\01", u"\\u00q0"})
    Check(!cook(raw));
  for (auto raw : {u"`", u"${x}", u"\\", u"\r"}) {
    try {
      (void)cook(raw);
      Check(false);
    } catch (TreeStructureError e) {
      Check(e == TreeStructureError::kUnsupportedSyntax);
    }
  }
  std::cout << "template construction, exception ports, mutations, cooked/raw "
               "passed\n";
}
