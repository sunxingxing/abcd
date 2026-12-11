// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <fstream>
#include <sstream>

#include "analysis/ssa_fixture.h"
#include "source/family_print.h"
#include "source/tree_structure.h"

namespace {
using namespace abcd;
using namespace abcd::source;
// Syntax-only fixtures. They deliberately carry no ABC/capture correspondence
// certificate and must never be used as evidence of decompiler acceptance.
FunctionTree Method(FunctionOwnerId owner, std::u16string name, bool setter) {
  FunctionTree tree{};
  tree.owner = owner;
  tree.callable = CallableKind::kMethod;
  tree.strictness = Strictness::kStrict;
  tree.parameter_scope = {0};
  tree.body_scope = {1};
  tree.body = {0};
  tree.scopes = {{ScopeKind::kParameters, {}},
                 {ScopeKind::kFunctionBody, ScopeId{0}}};
  tree.names = {std::move(name), u"value"};
  tree.inferred_name = NameId{0};
  tree.origins.emplace_back(OriginalSite{{0}, {0}});
  if (setter) {
    tree.symbols = {{{0},
                     {1},
                     BindingKind::kParameter,
                     DeclarationKind::kParameter,
                     NameEvidence::kMetadata,
                     {}}};
    tree.parameters = {{{0}, {}, false}};
    tree.expressions = {{SymbolExpr{{0}}, {0}}};
  } else
    tree.expressions = {{TreeLiteral{BooleanLiteral{true}}, {0}}};
  tree.statements = {{BlockStmt{{1}, 0, 1}, {0}}, {ReturnStmt{ExprId{0}}, {0}}};
  tree.children = {{1}};
  return tree;
}
ConstructedFamily Family(std::u16string key) {
  auto outer = Method({0}, u"", false);
  outer.callable = CallableKind::kFunction;
  outer.inferred_name.reset();
  outer.names = {key};
  outer.expressions = {{FunctionExpr{{1}, {}}, {0}},
                       {FunctionExpr{{2}, {}}, {0}},
                       {ObjectExpr{{0, 2}}, {0}}};
  outer.properties = {{NameId{0}, {0}, {0}}, {NameId{0}, {1}, {0}}};
  outer.properties[0].kind = ObjectPropertyKind::kGetter;
  outer.properties[1].kind = ObjectPropertyKind::kSetter;
  outer.statements[1].statement = ReturnStmt{ExprId{2}};
  ConstructedFamily family;
  family.members = {{std::move(outer), {}, {}},
                    {Method({1}, u"get " + key, false), {}, {}},
                    {Method({2}, u"set " + key, true), {}, {}}};
  family.root = {0};
  family.order = {{0}, {1}, {2}};
  family.parents = {{}, FamilyParent{{0}, {0}}, FamilyParent{{0}, {1}}};
  return family;
}
std::string Print(const ConstructedFamily& family) {
  std::ostringstream output;
  const auto printed = PrintFamilyDraft(family, output);
  test::Check(std::holds_alternative<PrintedFamilyDraft>(printed));
  const auto& positions = std::get<PrintedFamilyDraft>(printed);
  for (const auto& property : positions.members[0].properties)
    test::Check(property.begin < property.end &&
                property.end <= output.str().size());
  return output.str();
}
void Refuse(const ConstructedFamily& family) {
  std::ostringstream output;
  test::Check(std::holds_alternative<TreePrintFailure>(
      PrintFamilyDraft(family, output)));
}
}  // namespace
int main(int argc, char** argv) {
  std::ofstream output;
  if (argc == 2) {
    output.open(argv[1]);
    test::Check(output.is_open());
  }
  if (output.is_open()) output << "export default [\n";
  for (const auto key : {u"value", u"__proto__", u"constructor", u"prototype",
                         u"name", u"length", u"", u"a b", u"0", u"值"}) {
    auto family = Family(key);
    const auto text = Print(family);
    if (output.is_open()) output << text << ",\n";
    auto invalid = family;
    invalid.members[1].tree.names[0] = key;
    Refuse(invalid);
    invalid = family;
    invalid.members[2].tree.parameters[0].rest = true;
    Refuse(invalid);
    invalid = family;
    invalid.members[1].tree = Method({1}, u"get " + std::u16string(key), true);
    Refuse(invalid);
    invalid = family;
    invalid.members[2].tree = Method({2}, u"set " + std::u16string(key), false);
    Refuse(invalid);
    invalid = family;
    invalid.members[1].tree.callable = CallableKind::kAsyncMethod;
    Refuse(invalid);
    invalid = family;
    invalid.members[2].tree.callable = CallableKind::kGeneratorMethod;
    Refuse(invalid);
    invalid = family;
    invalid.members[0].tree.properties[0].kind = ObjectPropertyKind::kData;
    Refuse(invalid);
    invalid = family;
    invalid.members[0].tree.properties[0].effect =
        ObjectPropertyEffect::kSetPrototype;
    Refuse(invalid);
    invalid = family;
    invalid.members[0].tree.properties[0].computed_key = ExprId{1};
    Refuse(invalid);
    // A setter default is legal native syntax, independent of VM admission.
    auto& setter = family.members[2].tree;
    setter.expressions.push_back({TreeLiteral{BooleanLiteral{false}}, {0}});
    setter.parameters[0].initializer = ExprId{1};
    const auto default_text = Print(family);
    if (output.is_open()) output << default_text << ",\n";
  }
  if (output.is_open()) output << "];\n";
}
