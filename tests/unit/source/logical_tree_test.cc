// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/tree_structure.h"
#include "../../../src/source/family_print.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string_view>

namespace {
using namespace abcd::source;
void Check(bool condition) { if (!condition) std::abort(); }
struct Fixture {
  FunctionTree tree{};
  Fixture() {
    tree.callable = CallableKind::kFunction;
    tree.strictness = Strictness::kStrict;
    tree.parameter_scope = {0}; tree.body_scope = {1}; tree.body = {0};
    tree.scopes = {{ScopeKind::kParameters, {}}, {ScopeKind::kFunctionBody, ScopeId{0}}};
    tree.origins.emplace_back(OriginalSite{{0}, {0}});
    tree.statements.push_back({BlockStmt{{1}, 0, 1}, {0}});
    tree.statements.push_back({ReturnStmt{}, {0}});
    tree.children.push_back({1});
  }
  ExprId Add(TreeExpression expression) {
    ExprId id{static_cast<std::uint32_t>(tree.expressions.size())};
    tree.expressions.push_back({std::move(expression), {0}}); return id;
  }
  NameId Name(std::u16string text) {
    NameId id{static_cast<std::uint32_t>(tree.names.size())};
    tree.names.push_back(std::move(text)); return id;
  }
  ExprId Global(std::u16string text) { return Add(GlobalNameExpr{Name(std::move(text))}); }
  ExprId Invoke(std::u16string text) {
    return Add(CallExpr{Global(std::move(text)), {0, 0}, CallReference::kValue});
  }
  ExprId Logical(TreeLogical op, ExprId left, ExprId right) { return Add(LogicalExpr{op, left, right}); }
  void Return(ExprId expression) { tree.statements[1].statement = ReturnStmt{expression}; }
};
std::string Print(const FunctionTree& tree) {
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  const auto family = std::get<ConstructedFamily>(BuildFunctionFamily({{tree, {}, {}}}, tree.owner));
  std::ostringstream output;
  Check(std::holds_alternative<PrintedFamilyDraft>(PrintFamilyDraft(family, output)));
  return output.str();
}
// Syntax fixtures exercise the common tree/printer only. They do not certify
// any CFG projection or permission to fuse a member read across a branch.
FunctionTree MemberArgument(unsigned shape) {
  Fixture f;
  const auto callee = f.Add(MemberExpr{f.Global(u"target"), f.Name(u"method")});
  const auto value = f.Add(MemberExpr{f.Global(u"subject"), f.Name(u"value")});
  const auto fallback = f.Invoke(u"fallback");
  ExprId argument{};
  if (shape == 0) argument = f.Logical(TreeLogical::kNullish, value, fallback);
  else if (shape <= 2) {
    const auto inner = f.Logical(TreeLogical::kNullish, value, fallback);
    argument = f.Logical(shape == 1 ? TreeLogical::kOr : TreeLogical::kAnd, inner, f.Invoke(u"extra"));
  } else if (shape >= 5) {
    const auto extra = f.Invoke(u"extra");
    if (shape == 5) argument = f.Add(ConditionalExpr{value, fallback, extra});
    else if (shape == 6) {
      const auto inner = f.Add(ConditionalExpr{value, fallback, extra});
      argument = f.Logical(TreeLogical::kNullish, inner, f.Invoke(u"tail"));
    } else {
      const auto predicate = f.Logical(TreeLogical::kNullish, value, fallback);
      argument = f.Add(ConditionalExpr{predicate, extra, f.Invoke(u"tail")});
    }
  } else {
    const auto inner = f.Logical(shape == 3 ? TreeLogical::kOr : TreeLogical::kAnd, fallback, f.Invoke(u"extra"));
    argument = f.Logical(TreeLogical::kNullish, value, inner);
  }
  f.tree.arguments.push_back(argument);
  f.Return(f.Add(CallExpr{callee, {0, 1}, CallReference::kMember}));
  return f.tree;
}
void Conditionals() {
  for (const unsigned count : {1U, 200U, 201U, 402U}) {
    Fixture f;
    auto value = f.Add(TreeLiteral{NullLiteral{}});
    for (unsigned i = 0; i < count; ++i)
      value = f.Add(ConditionalExpr{f.Invoke(u"test"), value,
          f.Add(TreeLiteral{UndefinedLiteral{}})});
    f.Return(value);
    const auto source = Print(f.tree);
    // Each shared fallback folds a pair of conditions into one short-circuit test.
    const auto occurrences = [&](std::string_view token) {
      unsigned total = 0;
      for (auto pos = source.find(token); pos != std::string::npos;
           pos = source.find(token, pos + token.size())) ++total;
      return total;
    };
    Check(occurrences("test()") == count);
    Check(occurrences("&&") == count / 2);
    Check(occurrences("?") == count - count / 2);
    Check(occurrences(":") == occurrences("?"));
    if (count > 1) {
      auto distinct = f.tree;
      const auto last = std::get<ConditionalExpr>(distinct.expressions.back().expression).alternate;
      distinct.expressions[last.value].expression = TreeLiteral{BooleanLiteral{false}};
      const auto printed = Print(distinct);
      Check(printed.find("false") != std::string::npos);
      Check(std::count(printed.begin(), printed.end(), '?') == 1 + count / 2);
    }
    for (unsigned child = 0; child < 3; ++child) {
      auto invalid = f.tree;
      auto& node = std::get<ConditionalExpr>(invalid.expressions.back().expression);
      if (child == 0) node.condition = node.consequent;
      else if (child == 1) node.consequent = node.alternate;
      else node.alternate = node.condition;
      Check(std::get<TreeStructureError>(VerifyTreeStructure(invalid)) == TreeStructureError::kOwnership);
    }
  }
}
void Structure() {
  for (const unsigned count : {1U, 200U, 201U, 402U}) {
    Fixture f;
    auto value = f.Add(TreeLiteral{NullLiteral{}});
    for (unsigned i = 0; i < count; ++i)
      value = f.Logical(TreeLogical::kNullish, value, f.Add(TreeLiteral{UndefinedLiteral{}}));
    f.Return(value);
    const auto text = Print(f.tree);
    std::size_t found = 0, offset = 0;
    while ((offset = text.find(" ?? ", offset)) != std::string::npos) { ++found; offset += 4; }
    Check(found == count);
    auto invalid = f.tree;
    std::get<LogicalExpr>(invalid.expressions.back().expression).operation = static_cast<TreeLogical>(255);
    Check(std::get<TreeStructureError>(VerifyTreeStructure(invalid)) == TreeStructureError::kUnsupportedSyntax);
    invalid = f.tree;
    auto& node = std::get<LogicalExpr>(invalid.expressions.back().expression);
    node.right = node.left;
    Check(std::get<TreeStructureError>(VerifyTreeStructure(invalid)) == TreeStructureError::kOwnership);
  }
}
}  // namespace
int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--sources") {
    std::cout << "[\n";
    for (unsigned shape = 0; shape < 8; ++shape) {
      if (shape) std::cout << ",\n";
      std::cout << Print(MemberArgument(shape));
    }
    std::cout << "]\n"; return 0;
  }
  Structure();
  Conditionals();
  for (unsigned shape = 0; shape < 8; ++shape) Check(!Print(MemberArgument(shape)).empty());
}
