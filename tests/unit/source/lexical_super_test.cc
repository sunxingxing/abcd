// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/lexical_super.h"
#include "../../../src/source/class_tree.h"
#include "../../../src/source/original_flow.h"
#include <array>
#include <cstdlib>
#include <iostream>
#include <source_location>
using namespace abcd;
using namespace abcd::source;
namespace {
void Check(bool value, std::source_location at = std::source_location::current()) { if (!value) { std::cerr << at.line() << "\n"; std::abort(); } }
TreeSymbol Binding(BindingKind kind) {
  return {{0}, {0}, kind, DeclarationKind::kLet, NameEvidence::kSynthesized, {}};
}
ConstructedFamily Make(unsigned count = 2) {
  ConstructedFamily f; f.root = {0}; f.members.resize(count);
  f.parents.resize(count);
  for (unsigned i = 0; i < count; ++i) {
    auto& t = f.members[i].tree; t.owner = {i};
    t.callable = i ? CallableKind::kArrow : CallableKind::kMethod;
    t.home_object = i ? HomeObjectBinding::kLexicalClass : HomeObjectBinding::kClass;
    t.symbols = {Binding(i ? BindingKind::kCapture : BindingKind::kLocal)};
    if (i) {
      f.parents[i] = FamilyParent{{i - 1}, {0}};
      t.captures = {{{0}, {{i - 1}, {0}}}};
      t.expressions = {{SymbolExpr{{0}}, {0}}, {MemberExpr{{0}, NameId{0}, analysis::PropertyLookup::kSuper}, {0}}};
    } else {
      t.expressions = {{ThisExpr{{0}}, {0}}};
      t.statements = {{DeclarationStmt{{0}, ExprId{0}}, {0}}};
    }
    f.order.push_back({i});
  }
  return f;
}
ConstructedFamily EmptyDeclaration(bool before, bool branches) {
  auto f = Make(); auto& t = f.members[0].tree;
  t.parameter_scope = {0}; t.body_scope = {1}; t.body = {0};
  t.scopes = {{ScopeKind::kParameters, {}}, {ScopeKind::kFunctionBody, ScopeId{0}}};
  t.symbols[0].scope = {1}; t.names = {u"cache"}; t.origins = {EntryOrigin{}};
  t.expressions.push_back({AssignmentExpr{SymbolTarget{{0}}, {0}}, {0}});
  t.expressions.push_back({FunctionExpr{{1}, {0, 1}}, {0}}); t.closure_captures = {{0}};
  t.statements = {{BlockStmt{{1}, 0, 3}, {0}}, {DeclarationStmt{{0}, {}}, {0}},
      {ExpressionStmt{{1}}, {0}}, {ReturnStmt{ExprId{2}}, {0}}};
  t.children = before ? std::vector<StmtId>{{1}, {3}, {2}} : std::vector<StmtId>{{1}, {2}, {3}};
  if (branches) {
    t.names.push_back(u"condition"); t.symbols.push_back(Binding(BindingKind::kParameter));
    t.symbols[1].name = {1}; t.symbols[1].declaration = DeclarationKind::kParameter;
    t.parameters = {{{1}, {}, false}};
    t.expressions.push_back({SymbolExpr{{1}}, {0}});
    t.expressions.push_back({ThisExpr{{0}}, {0}});
    t.expressions.push_back({AssignmentExpr{SymbolTarget{{0}}, {4}}, {0}});
    t.statements[2].statement = IfStmt{{3}, {4}, StmtId{5}};
    t.statements.push_back({ExpressionStmt{{1}}, {0}});
    t.statements.push_back({ExpressionStmt{{5}}, {0}});
  }
  return f;
}
bool Pass(const ConstructedFamily& f) {
  return std::holds_alternative<std::monostate>(VerifyFamilySuper(f));
}
FunctionTree LocalReceiver(bool branches) {
  auto tree = std::move(EmptyDeclaration(false, branches).members[0].tree);
  tree.expressions[2].expression = SymbolExpr{{0}};
  const ExprId member{static_cast<std::uint32_t>(tree.expressions.size())};
  tree.expressions.push_back({MemberExpr{{2}, NameId{0}, analysis::PropertyLookup::kSuper}, {0}});
  std::get<ReturnStmt>(tree.statements[3].statement).value = member;
  return tree;
}
bool Pass(const FunctionTree& tree) {
  return std::holds_alternative<std::monostate>(VerifyStandaloneSuper(tree, nullptr));
}
}
int main() {
  {
    auto literal = Make();
    auto& method = literal.members[1].tree;
    method.home_object = HomeObjectBinding::kObject;
    Check(!Pass(literal));  // An arrow cannot own a new home.
    method.callable = CallableKind::kMethod;
    Check(!Pass(literal));  // Captured outer this is a different receiver.
    method.expressions[0].expression = ThisExpr{method.owner};
    Check(Pass(literal));
    Check(!Pass(method));  // No enclosing literal in standalone output.
    method.expressions[0].expression = ThisExpr{literal.members[0].tree.owner};
    Check(!Pass(literal));
  }
  auto replaced = Make(3);
  replaced.members[1].tree.invocation = InvocationForm::kReceiverMethod;
  Check(!Pass(replaced));
  replaced.members[1].tree.expressions.clear();
  Check(!Pass(replaced));  // Descendant still observes the outer home.
  replaced.members[2].tree.expressions.clear();
  Check(Pass(replaced));
  Check(Pass(LocalReceiver(false)));
  Check(Pass(LocalReceiver(true)));
  auto overwritten_receiver = LocalReceiver(true);
  overwritten_receiver.expressions[4].expression = EmptyObjectExpr{};
  Check(!Pass(overwritten_receiver));
  auto uninitialized_receiver = LocalReceiver(true);
  std::get<IfStmt>(uninitialized_receiver.statements[2].statement).alternate.reset();
  Check(!Pass(uninitialized_receiver));
  auto early_read = LocalReceiver(false);
  early_read.children = {{3}, {1}, {2}};
  Check(!Pass(early_read));
  auto wrong_home = LocalReceiver(false);
  wrong_home.expressions[0].expression = ThisExpr{{1}};
  Check(!Pass(wrong_home));
  auto local_store = LocalReceiver(false);
  const auto rhs = ExprId{static_cast<std::uint32_t>(local_store.expressions.size())};
  local_store.expressions.push_back({TreeLiteral{IntegerLiteral{1}}, {0}});
  local_store.expressions[3].expression = AssignmentExpr{
      MemberTarget{{2}, NameId{0}}, rhs, analysis::PropertyLookup::kSuper};
  Check(Pass(local_store));

  // Exercise the verifier's occurrence binding separately from the raw
  // phase/SSA proof producer covered by the corpus regression.
  auto derived = LocalReceiver(false);
  derived.callable = CallableKind::kDerivedConstructor;
  derived.expressions[0].expression = TreeLiteral{UndefinedLiteral{}};
  OriginalFlow original{};
  original.identity = derived.identity;
  original.method = derived.method;
  original.value_revision = derived.value_revision;
  original.cfg_revision = derived.cfg_revision;
  original.uses.emplace_back(analysis::OperandUse{analysis::OpId{0}, analysis::OperandRole::kBase,
      analysis::ReadPurpose::kOperand, analysis::ValueId{0}});
  original.operations.push_back({.first_use = {0}, .use_count = 1, .life = analysis::ValueLife::kLive,
      .intrinsic_expression = ExprId{3}});
  original.super_receivers.push_back({{3}, {2}, {0}});
  const auto accepts = [&] {
    return std::holds_alternative<std::monostate>(VerifyStandaloneSuper(derived, &original));
  };
  Check(!Pass(derived) && accepts());
  original.super_receivers.front().base = {0};
  Check(!accepts());
  original.super_receivers.front().base = {2};
  original.operations.front().intrinsic_expression = ExprId{2};
  Check(!accepts());
  original.operations.front().intrinsic_expression = ExprId{3};
  original.uses.front().role = analysis::OperandRole::kInput;
  Check(!accepts());

  Check(Pass(EmptyDeclaration(false, false)));
  Check(Pass(EmptyDeclaration(false, true)));
  Check(!Pass(EmptyDeclaration(true, false)));
  auto missing = EmptyDeclaration(false, true);
  missing.members[0].tree.expressions.resize(4);
  missing.members[0].tree.statements.resize(5);
  std::get<IfStmt>(missing.members[0].tree.statements[2].statement).alternate.reset();
  Check(!Pass(missing));
  auto deferred = EmptyDeclaration(false, false);
  auto& d = deferred.members[0].tree;
  d.expressions.resize(2); d.expressions[1].expression = FunctionExpr{{1}, {0, 1}};
  d.statements = {{BlockStmt{{1}, 0, 2}, {0}}, {DeclarationStmt{{0}, ExprId{0}}, {0}},
      {ReturnStmt{ExprId{1}}, {0}}};
  d.children = {{1}, {2}}; Check(Pass(deferred));
  d.children = {{2}, {1}}; Check(!Pass(deferred));
  auto f = Make(); Check(Pass(f));
  f.members[0].tree.home_object = HomeObjectBinding::kNone; Check(!Pass(f));
  f = Make(3); f.members[1].tree.callable = CallableKind::kFunction;
  f.members[1].tree.home_object = HomeObjectBinding::kNone; Check(!Pass(f));
  f = Make(); f.members[1].tree.callable = CallableKind::kFunction; Check(!Pass(f));
  f = Make(); f.members[1].tree.captures[0].target.owner = {91}; Check(!Pass(f));
  f = Make(); f.members[0].tree.expressions[0].expression = TreeLiteral{UndefinedLiteral{}}; Check(!Pass(f));
  // A proven creation-time identity can coexist with an earlier raw store.
  // Exercise the consumer separately from the file-backed capture producer.
  f = Make(3);
  f.members[0].tree.callable = CallableKind::kDerivedConstructor;
  f.members[0].tree.expressions[0].expression = TreeLiteral{UndefinedLiteral{}};
  const auto admits = [&](std::span<const CapturedReceiverIdentity> proof) {
    return std::holds_alternative<std::monostate>(VerifyFamilySuper(f, proof));
  };
  std::array<CapturedReceiverIdentity, 2> proofs{{{{1}, {0}, {0}}, {{2}, {0}, {0}}}};
  Check(!Pass(f) && admits(proofs));
  Check(!admits(std::span(proofs).first(1)));
  proofs[1].receiver = {1};
  Check(!admits(proofs));
  // A descendant store aliases the parent cell, even when the receiver read
  // belongs to a different sibling. It is not an immutable captured value.
  f = Make(3); f.parents[2] = FamilyParent{{0}, {0}};
  f.members[2].tree.captures[0].target = {{0}, {0}};
  auto& child = f.members[2].tree;
  child.expressions.push_back({TreeLiteral{UndefinedLiteral{}}, {0}});
  child.expressions.push_back({AssignmentExpr{SymbolTarget{{0}}, {2}}, {0}});
  Check(!Pass(f));
  // An unprepared nested class cannot close the captured-write premise.
  // This tests the opaque-body refusal, not prepared-class write coverage.
  f = EmptyDeclaration(false, false);
  FunctionTree nested{}; nested.owner = {2}; nested.callable = CallableKind::kFunction;
  nested.symbols = {Binding(BindingKind::kCapture)};
  nested.captures = {{{0}, {{0}, {0}}}};
  nested.expressions = {{SymbolExpr{{0}}, {0}},
      {AssignmentExpr{SymbolTarget{{0}}, {0}}, {0}}};
  auto cls = std::make_shared<ClassTree>();
  cls->initializer.emplace(ClassInitializerCall{}, FunctionContext{EntryTreeContext{{}, {}, {}, {}}},
      std::move(nested), abc::EntityOffset{});
  f.members[0].tree.expressions.push_back({ClassExpr{cls, {}}, {0}});
  f.members[0].tree.statements.push_back({ExpressionStmt{{3}}, {0}});
  f.members[0].tree.children = {{1}, {2}, {4}, {3}};
  std::get<BlockStmt>(f.members[0].tree.statements[0].statement).child_count = 4;
  Check(!Pass(f));
  f = Make(); auto& root = f.members[0].tree;
  root.expressions.push_back({TreeLiteral{BooleanLiteral{true}}, {0}});
  root.expressions.push_back({ThisExpr{{0}}, {0}});
  root.expressions.push_back({ConditionalExpr{{1}, {0}, {2}}, {0}});
  std::get<DeclarationStmt>(root.statements[0].statement).initializer = ExprId{3};
  Check(Pass(f));
  root.expressions[2].expression = EmptyObjectExpr{}; Check(!Pass(f));
  // Copy transport changes neither the receiver identity nor the home chain.
  f = Make(); auto& copied = f.members[0].tree;
  copied.symbols.push_back(Binding(BindingKind::kLocal));
  copied.expressions.push_back({SymbolExpr{{0}}, {0}});
  copied.statements.push_back({DeclarationStmt{{1}, ExprId{1}}, {0}});
  f.members[1].tree.captures[0].target.symbol = {1}; Check(Pass(f));
  Check(std::holds_alternative<std::monostate>(VerifyFamilySuper(f)));
  for (const auto n : {200u, 201u, 400u, 800u}) {
    const auto result = VerifyFamilySuper(Make(n)); Check(std::holds_alternative<std::monostate>(result));
    auto wide = Make(n);
    wide.members[0].tree = std::move(EmptyDeclaration(false, false).members[0].tree);
    auto& root = wide.members[0].tree;
    root.expressions.resize(2); root.statements.resize(3);
    root.children = {{1}, {2}}; root.closure_captures.clear();
    for (unsigned i = 1; i < n; ++i) {
      const ExprId created{static_cast<std::uint32_t>(root.expressions.size())};
      root.expressions.push_back({FunctionExpr{{i}, {i - 1, 1}}, {0}});
      root.closure_captures.push_back({0});
      root.children.push_back({static_cast<std::uint32_t>(root.statements.size())});
      root.statements.push_back({ExpressionStmt{created}, {0}});
      wide.parents[i] = FamilyParent{{0}, created};
      wide.members[i].tree.captures[0].target = {{0}, {0}};
    }
    std::get<BlockStmt>(root.statements[0].statement).child_count = root.children.size();
    const auto batch = VerifyFamilySuper(wide); Check(std::holds_alternative<std::monostate>(batch));
  }
}
