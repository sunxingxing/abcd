// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/tree_printer.h"
#include "../../../src/source/nullish_syntax.h"
#include "../../../tools/tree_position_json.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <source_location>
using namespace abcd;
using namespace abcd::source;
namespace {
void Check(bool value,std::source_location at=std::source_location::current()) {if (!value) {std::cerr<<"check failed at "<<at.line()<<'\n';std::abort();}}
struct Syntax {
  FunctionTree tree{};
  StmtId root;
  ExprId call;
  Syntax(unsigned guards, bool formed, bool computed, bool chained, bool reverse, bool value_call=false, bool assigned=false) {
    tree.owner = {0}; tree.callable = CallableKind::kFunction; tree.strictness = Strictness::kStrict;
    tree.parameter_scope = {0}; tree.body_scope = {1}; tree.body = {0};
    tree.scopes = {{ScopeKind::kParameters, {}}, {ScopeKind::kFunctionBody, ScopeId{0}}};
    tree.origins = {OriginalSite{{0}, {0}}}; tree.names = {u"value", u"key", u"source", u"field"};
    for (std::uint32_t i = 0; i < 3; ++i) {
      tree.symbols.push_back({{0}, {i}, BindingKind::kParameter, DeclarationKind::kParameter, NameEvidence::kSynthesized, {}});
      tree.parameters.push_back({{i}, {}, false});
    }
    if (assigned) {
      tree.names.push_back(u"result");
      tree.symbols.push_back({{0}, {4}, BindingKind::kParameter, DeclarationKind::kParameter, NameEvidence::kSynthesized, {}});
      tree.parameters.push_back({{3}, {}, false});
    }
    const auto empty = [&] {
      if (!assigned) return B({});
      return B({S(ExpressionStmt{E(AssignmentExpr{SymbolTarget{{3}},E(TreeLiteral{UndefinedLiteral{}})})})});
    };
    auto member = E(SymbolExpr{{0}});
    if(!value_call) member = E(MemberExpr{member, NameId{3}});
    if (chained) member = E(MemberExpr{member, NameId{3}});
    if (computed) member = E(MemberExpr{member, ComputedKey{E(SymbolExpr{{1}})}});
    const auto argument = E(CallExpr{E(SymbolExpr{{1}}), {0, 0}, CallReference::kValue});
    tree.arguments.push_back(argument); call = E(CallExpr{member, {0, 1}, value_call ? CallReference::kValue : CallReference::kMember});
    tree.statements.push_back({BlockStmt{{1}, 0, 0}, {0}});
    auto body = S(ExpressionStmt{assigned ? E(AssignmentExpr{SymbolTarget{{3}},call}) : call});
    for (unsigned i = guards; i > 0; --i) {
      const auto absent = E(BinaryExpr{analysis::BinaryOperator::kStrictEqual,
        E(SymbolExpr{{0}}), E(TreeLiteral{UndefinedLiteral{}})});
      body = S(IfStmt{absent, empty(), B({body})});
      const auto first = formed && i == 1 ? E(AssignmentExpr{SymbolTarget{{0}},
        E(CallExpr{E(SymbolExpr{{2}}), {0, 0}, CallReference::kValue})}) : E(SymbolExpr{{0}});
      const auto nil = E(BinaryExpr{analysis::BinaryOperator::kStrictEqual, first, E(TreeLiteral{NullLiteral{}})});
      body = S(IfStmt{nil, empty(), B({body})});
    }
    root = body; tree.children.push_back(root);
    std::get<BlockStmt>(tree.statements[0].statement).first_child = static_cast<std::uint32_t>(tree.children.size()-1);
    std::get<BlockStmt>(tree.statements[0].statement).child_count = assigned ? 2 : 1;
    if (assigned) tree.children.push_back(S(ReturnStmt{E(SymbolExpr{{3}})}));
    std::vector<std::pair<StmtId, ScopeId>> queue{{tree.body, {0}}};
    for (std::size_t at = 0; at < queue.size(); ++at) {
      const auto [id, scope] = queue[at]; const auto& node = tree.statements[id.value].statement;
      if (const auto* block = std::get_if<BlockStmt>(&node)) {
        tree.scopes[block->scope.value].parent = scope;
        for (std::uint32_t i=0; i<block->child_count; ++i) queue.emplace_back(tree.children[block->first_child+i],block->scope);
      } else if (const auto* branch = std::get_if<IfStmt>(&node)) {
        queue.emplace_back(branch->consequent, scope); if(branch->alternate) queue.emplace_back(*branch->alternate,scope);
      }
    }
    if (reverse) {
      const auto map = [&](StmtId id) {return StmtId{static_cast<std::uint32_t>(tree.statements.size()-1-id.value)};};
      std::reverse(tree.statements.begin(),tree.statements.end());
      for(auto& node:tree.statements) if(auto* branch=std::get_if<IfStmt>(&node.statement)) {
        branch->consequent=map(branch->consequent);if(branch->alternate) branch->alternate=map(*branch->alternate);
      }
      for(auto& child:tree.children) child=map(child);tree.body=map(tree.body);root=map(root);
    }
  }
  ExprId E(TreeExpression expression) {
    const ExprId id{static_cast<std::uint32_t>(tree.expressions.size())};tree.expressions.push_back({std::move(expression),{0}});return id;
  }
  StmtId S(TreeStatement statement) {
    const StmtId id{static_cast<std::uint32_t>(tree.statements.size())};tree.statements.push_back({std::move(statement),{0}});return id;
  }
  StmtId B(std::initializer_list<StmtId> items) {
    const ScopeId scope{static_cast<std::uint32_t>(tree.scopes.size())};tree.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    const auto first=static_cast<std::uint32_t>(tree.children.size());tree.children.insert(tree.children.end(),items);
    return S(BlockStmt{scope,first,static_cast<std::uint32_t>(items.size())});
  }
};
enum class SaveInterference { kNone, kSourceWrite, kTargetWrite, kConditionalSave };
void CheckGuardedSave(SaveInterference interference) {
  Syntax syntax(1,false,false,false,false);
  auto& tree=syntax.tree;
  tree.statements.clear();tree.children.clear();tree.expressions.clear();tree.arguments.clear();
  tree.scopes.resize(2);
  tree.names.insert(tree.names.end(),{u"inputSnapshot",u"catchSnapshot",u"methodSnapshot"});
  for(std::uint32_t name=4;name<7;++name)
    tree.symbols.push_back({{1},{name},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kCrossRegionValue});
  const auto save=[&](SymbolId target,SymbolId source) {
    return syntax.S(ExpressionStmt{syntax.E(AssignmentExpr{SymbolTarget{target},syntax.E(SymbolExpr{source})})});
  };
  const auto input=syntax.S(DeclarationStmt{{3},syntax.E(SymbolExpr{{2}})});
  const auto saved=syntax.S(DeclarationStmt{{4},{}});
  const auto method=syntax.S(DeclarationStmt{{5},{}});
  auto prefix=save({4},{3});
  if(interference==SaveInterference::kConditionalSave)
    prefix=syntax.S(IfStmt{syntax.E(SymbolExpr{{1}}),syntax.B({prefix}),{}});
  const auto getter=syntax.E(MemberExpr{syntax.E(SymbolExpr{{0}}),NameId{3}});
  const auto snapshot=syntax.E(AssignmentExpr{SymbolTarget{{5}},getter});
  const auto nil=syntax.E(BinaryExpr{analysis::BinaryOperator::kStrictNotEqual,snapshot,
      syntax.E(TreeLiteral{NullLiteral{}})});
  const auto absent=syntax.E(BinaryExpr{analysis::BinaryOperator::kStrictNotEqual,syntax.E(SymbolExpr{{5}}),
      syntax.E(TreeLiteral{UndefinedLiteral{}})});
  const auto repeated=save({4},{3});
  const auto call=syntax.S(ExpressionStmt{syntax.E(CallExpr{syntax.E(SymbolExpr{{5}}),{0,0},CallReference::kGuardedMember})});
  const auto invocation=syntax.B({repeated,call});
  const auto undefined_test=syntax.S(IfStmt{absent,invocation,{}});
  const auto nonnull=syntax.B({undefined_test});
  const auto guarded=syntax.S(IfStmt{nil,nonnull,{}});
  const auto result=syntax.S(ReturnStmt{syntax.E(SymbolExpr{{4}})});
  tree.scopes[std::get<BlockStmt>(tree.statements[invocation.value].statement).scope.value].parent=
      std::get<BlockStmt>(tree.statements[nonnull.value].statement).scope;
  const auto first=static_cast<std::uint32_t>(tree.children.size());
  tree.children.insert(tree.children.end(),{input,saved,method,prefix});
  if(interference==SaveInterference::kSourceWrite)tree.children.push_back(save({3},{1}));
  if(interference==SaveInterference::kTargetWrite)tree.children.push_back(save({4},{1}));
  tree.children.insert(tree.children.end(),{guarded,result});
  tree.body=syntax.S(BlockStmt{{1},first,static_cast<std::uint32_t>(tree.children.size()-first)});
  const auto checked=VerifyTreeStructure(tree);
  if(const auto* error=std::get_if<TreeStructureError>(&checked))
    std::cerr<<"guarded save structure "<<unsigned(*error)<<'\n';
  Check(std::holds_alternative<TreeStructure>(checked));
  const auto planned=PlanNullishSyntax(tree);
  Check(std::holds_alternative<NullishSyntax>(planned));
  const auto& plan=std::get<NullishSyntax>(planned);
  Check(bool(plan.statement_projections[guarded.value])==(interference==SaveInterference::kNone));
  if(interference==SaveInterference::kNone)
    Check(plan.statement_omitted_by[repeated.value]==guarded && !plan.statement_omitted_by[prefix.value]);
}

enum class StagedCall { kArgument, kChangedMethod, kNoArgument };
void CheckStagedCall(StagedCall form) {
  Syntax syntax(1, false, false, false, false);
  auto& tree = syntax.tree;
  tree.statements.clear(); tree.children.clear(); tree.expressions.clear(); tree.arguments.clear();
  tree.scopes.resize(2);
  tree.names.insert(tree.names.end(), {u"methodSnapshot", u"catchSnapshot"});
  const SymbolId method{3}, saved{4};
  for (std::uint32_t name = 4; name < 6; ++name)
    tree.symbols.push_back({{1}, {name}, BindingKind::kCompilerTemporary, DeclarationKind::kLet,
        NameEvidence::kSynthesized, TemporaryReason::kCrossRegionValue});
  const auto null = [&] { return syntax.E(TreeLiteral{NullLiteral{}}); };
  const auto undefined = [&] { return syntax.E(TreeLiteral{UndefinedLiteral{}}); };
  const auto member = syntax.E(MemberExpr{syntax.E(SymbolExpr{{0}}), NameId{3}});
  const auto before_lookup = syntax.E(AssignmentExpr{SymbolTarget{saved}, syntax.E(SymbolExpr{{1}})});
  const auto base = syntax.E(SequenceExpr{before_lookup, member});
  const auto formation = syntax.E(AssignmentExpr{SymbolTarget{method}, base});
  const auto nil = syntax.E(BinaryExpr{analysis::BinaryOperator::kStrictEqual, formation, null()});
  const auto absent = syntax.E(BinaryExpr{analysis::BinaryOperator::kStrictEqual, syntax.E(SymbolExpr{method}), undefined()});
  const auto condition = syntax.E(LogicalExpr{TreeLogical::kOr, nil, absent});
  if (form != StagedCall::kNoArgument) tree.arguments.push_back(syntax.E(SymbolExpr{{1}}));
  const auto call = syntax.E(CallExpr{syntax.E(SymbolExpr{method}), {0, static_cast<std::uint32_t>(tree.arguments.size())},
      CallReference::kGuardedMember});
  const auto after_guard = syntax.E(AssignmentExpr{SymbolTarget{form == StagedCall::kChangedMethod ? method : saved},
      syntax.E(SymbolExpr{{2}})});
  const auto taken = syntax.E(SequenceExpr{after_guard, call});
  const auto root = syntax.E(ConditionalExpr{condition, undefined(), taken});
  tree.children = {syntax.S(DeclarationStmt{method, {}}), syntax.S(DeclarationStmt{saved, {}}),
      syntax.S(ReturnStmt{root})};
  tree.body = syntax.S(BlockStmt{{1}, 0, 3});
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  const auto plan = std::get<NullishSyntax>(PlanNullishSyntax(tree));
  Check(plan.projections[root.value].has_value() == (form == StagedCall::kArgument));
  if (form == StagedCall::kArgument) {
    const auto& call = std::get<OptionalCallSyntax>(*plan.projections[root.value]);
    Check(call.base == base && call.guarded_prefix == taken);
    Check(!plan.Omission(before_lookup) && !plan.Omission(after_guard));
  }
}

enum class GuardedResultUse { kDiscarded, kTakenTail, kSkippedTail, kBeforeCall, kAfterGuard };
std::string CheckGuardedCompletion(bool differentNullishOutcomes, GuardedResultUse use = GuardedResultUse::kDiscarded) {
  Syntax syntax(1, false, false, false, false);
  auto& tree = syntax.tree;
  tree.statements.clear(); tree.children.clear(); tree.expressions.clear(); tree.arguments.clear();
  tree.scopes.resize(2);
  tree.names[2] = u"didCall0";
  tree.names.push_back(u"methodSnapshot");
  const SymbolId method{3}, result{2}, saved{4};
  tree.symbols.push_back({{1}, {4}, BindingKind::kCompilerTemporary, DeclarationKind::kLet,
      NameEvidence::kSynthesized, TemporaryReason::kCrossRegionValue});
  if (use != GuardedResultUse::kDiscarded) {
    tree.names.push_back(u"callResult");
    tree.symbols.push_back({{1}, {5}, BindingKind::kCompilerTemporary, DeclarationKind::kLet,
        NameEvidence::kSynthesized, TemporaryReason::kCrossRegionValue});
  }
  const auto read = [&](SymbolId symbol) { return syntax.E(SymbolExpr{symbol}); };
  const auto assign = [&](ExprId value) {
    return syntax.S(ExpressionStmt{syntax.E(AssignmentExpr{SymbolTarget{result}, value})});
  };
  const auto store = [&](int value) {
    return assign(syntax.E(TreeLiteral{IntegerLiteral{value}}));
  };
  const auto formation = syntax.E(AssignmentExpr{SymbolTarget{method}, syntax.E(MemberExpr{read({0}), NameId{3}})});
  const auto nil = syntax.E(BinaryExpr{analysis::BinaryOperator::kStrictEqual, formation,
      syntax.E(TreeLiteral{NullLiteral{}})});
  const auto absent = syntax.E(BinaryExpr{analysis::BinaryOperator::kStrictEqual, read(method),
      syntax.E(TreeLiteral{UndefinedLiteral{}})});
  tree.arguments.push_back(read({1}));
  const auto call = syntax.E(CallExpr{read(method), {0, 1}, CallReference::kGuardedMember});
  const auto assignment = use == GuardedResultUse::kDiscarded ? std::nullopt :
      std::optional{syntax.E(AssignmentExpr{SymbolTarget{saved}, call})};
  const auto invoke = syntax.S(ExpressionStmt{assignment.value_or(call)});
  const auto tail = assignment ? assign(read(saved)) : store(2);
  const auto taken = use == GuardedResultUse::kBeforeCall ? syntax.B({assign(read(saved)), invoke, tail}) :
      syntax.B({invoke, tail});
  const auto skipped = syntax.B({use == GuardedResultUse::kSkippedTail ? assign(read(saved)) : store(1)});
  StmtId guard;
  if (differentNullishOutcomes) {
    const auto undefined_branch = syntax.S(IfStmt{absent, syntax.B({store(3)}), taken});
    const auto non_null = syntax.B({undefined_branch});
    const auto scope = std::get<BlockStmt>(tree.statements[non_null.value].statement).scope;
    for (const auto id : {std::get<IfStmt>(tree.statements[undefined_branch.value].statement).consequent, taken})
      tree.scopes[std::get<BlockStmt>(tree.statements[id.value].statement).scope.value].parent = scope;
    guard = syntax.S(IfStmt{nil, skipped, non_null});
  } else {
    guard = syntax.S(IfStmt{syntax.E(LogicalExpr{TreeLogical::kOr, nil, absent}), skipped, taken});
  }
  const auto first = static_cast<std::uint32_t>(tree.children.size());
  tree.children.push_back(syntax.S(DeclarationStmt{method, {}}));
  if (assignment) tree.children.push_back(syntax.S(DeclarationStmt{saved, {}}));
  tree.children.push_back(guard);
  tree.children.push_back(syntax.S(ReturnStmt{read(use == GuardedResultUse::kAfterGuard ? saved : result)}));
  tree.body = syntax.S(BlockStmt{{1}, first, static_cast<std::uint32_t>(tree.children.size() - first)});
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  const auto plan = std::get<NullishSyntax>(PlanNullishSyntax(tree));
  if (differentNullishOutcomes || (assignment && use != GuardedResultUse::kTakenTail)) {
    Check(plan.guarded_call_completions.empty());
    return {};
  }
  Check(plan.guarded_call_completions[guard.value].has_value());
  Check(plan.statement_assignments[guard.value] == assignment);
  Check(plan.statement_forms[guard.value] == NullishStatementForm::kProgram);
  std::ostringstream source;
  Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree, source)));
  Check(source.str().find("let didCall1 = false;") != std::string::npos);
  Check(source.str().find("field?.((didCall1 = true, key))") != std::string::npos);
  const auto completed = source.str().find("if (didCall1)");
  Check(completed != std::string::npos);
  Check(source.str().find(assignment ? "didCall0 = callResult" : "didCall0 = 2", completed) != std::string::npos);
  Check(source.str().find("didCall0 = 1", completed) != std::string::npos);
  return source.str();
}

enum class ContinuationEffect { kRetained, kNoArgument, kChangedCallee, kObservedResult };
std::size_t CheckContinuationEffects(unsigned count, ContinuationEffect kind) {
  Syntax syntax(1, false, false, false, false);
  auto& tree = syntax.tree;
  tree.statements.clear(); tree.children.clear(); tree.expressions.clear(); tree.arguments.clear();
  tree.scopes.resize(2);
  tree.names.insert(tree.names.end(), {u"method", u"intermediate", u"result"});
  const SymbolId method{3}, intermediate{4}, result{5};
  for (std::uint32_t name = 4; name < 7; ++name)
    tree.symbols.push_back({{1}, {name}, BindingKind::kCompilerTemporary, DeclarationKind::kLet,
        NameEvidence::kSynthesized, TemporaryReason::kCrossRegionValue});
  const auto read = [&](SymbolId symbol) { return syntax.E(SymbolExpr{symbol}); };
  const auto undefined = [&] { return syntax.E(TreeLiteral{UndefinedLiteral{}}); };
  const auto assign = [&](SymbolId symbol, ExprId value) {
    return syntax.S(ExpressionStmt{syntax.E(AssignmentExpr{SymbolTarget{symbol}, value})});
  };
  const auto guard = [&](ExprId input, SymbolId name) {
    auto nil = syntax.E(BinaryExpr{analysis::BinaryOperator::kStrictEqual, input, syntax.E(TreeLiteral{NullLiteral{}})});
    auto missing = syntax.E(BinaryExpr{analysis::BinaryOperator::kStrictEqual, read(name), undefined()});
    return syntax.E(LogicalExpr{TreeLogical::kOr, nil, missing});
  };
  const auto formation = syntax.E(AssignmentExpr{SymbolTarget{method}, syntax.E(MemberExpr{read({0}), NameId{3}})});
  const auto condition = guard(formation, method);
  const auto absent = syntax.B({assign(result, undefined())});
  const auto next_condition = guard(read(intermediate), intermediate);
  const auto missing = syntax.B({assign(result, undefined())});
  const auto present = syntax.B({assign(result, syntax.E(MemberExpr{read(intermediate), NameId{3}}))});
  const auto next = syntax.S(IfStmt{next_condition, missing, present});
  const ScopeId taken_scope{static_cast<std::uint32_t>(tree.scopes.size())};
  tree.scopes.push_back({ScopeKind::kBlock, ScopeId{1}});
  for (const auto child : {missing, present})
    tree.scopes[std::get<BlockStmt>(tree.statements[child.value].statement).scope.value].parent = taken_scope;
  const auto first = static_cast<std::uint32_t>(tree.children.size());
  std::vector<ExprId> effects;
  for (unsigned i = 0; i < count; ++i) {
    const auto effect = syntax.E(CallExpr{read({2}), {}, CallReference::kValue});
    effects.push_back(effect);
    tree.children.push_back(syntax.S(ExpressionStmt{effect}));
  }
  if (kind == ContinuationEffect::kChangedCallee) tree.children.push_back(assign(method, read({1})));
  if (kind != ContinuationEffect::kNoArgument) tree.arguments.push_back(read({1}));
  const auto call = syntax.E(CallExpr{read(method), {0, static_cast<std::uint32_t>(tree.arguments.size())},
      CallReference::kGuardedMember});
  tree.children.push_back(assign(intermediate, call));
  tree.children.push_back(next);
  const auto taken = syntax.S(BlockStmt{taken_scope, first, static_cast<std::uint32_t>(tree.children.size()) - first});
  const auto root = syntax.S(IfStmt{condition, absent, taken});
  const auto body = static_cast<std::uint32_t>(tree.children.size());
  for (const auto symbol : {method, intermediate, result}) tree.children.push_back(syntax.S(DeclarationStmt{symbol, {}}));
  tree.children.push_back(root);
  tree.children.push_back(syntax.S(ReturnStmt{read(kind == ContinuationEffect::kObservedResult ? intermediate : result)}));
  tree.body = syntax.S(BlockStmt{{1}, body, 5});
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  const auto plan = std::get<NullishSyntax>(PlanNullishSyntax(tree));
  const auto& choice = plan.statement_projections[root.value];
  if (kind != ContinuationEffect::kRetained) {
    Check(!choice);
    return 0;
  }
  Check(choice.has_value());
  const auto& composition = std::get<OptionalContinuationSyntax>(*choice);
  const auto& prefix = std::get<OptionalCallSyntax>(composition.prefix);
  Check(prefix.call == call && prefix.effects.has_value());
  std::vector<NullishEffectId> remaining{*prefix.effects};
  std::vector<ExprId> retained;
  while (!remaining.empty()) {
    const auto effect = remaining.back(); remaining.pop_back();
    if (const auto* sequence = std::get_if<NullishEffectSequence>(&plan.effects[effect.value])) {
      remaining.push_back(sequence->second); remaining.push_back(sequence->first);
    } else {
      const auto expression = std::get<NullishExpressionEffect>(plan.effects[effect.value]).expression;
      Check(!plan.Omission(expression));
      retained.push_back(expression);
    }
  }
  Check(retained == effects);
  return plan.effects.size();
}

enum class CopyHistory { kSame, kSourceChanged, kTargetChanged, kConditionalSave, kCapturedTarget };
void CheckRepeatedExpressionSave(CopyHistory history, bool continuation) {
  Syntax syntax(1, false, false, false, false);
  auto& tree = syntax.tree;
  tree.statements.clear(); tree.children.clear(); tree.expressions.clear(); tree.arguments.clear();
  tree.scopes.resize(2);
  tree.names.insert(tree.names.end(), {u"method", u"input", u"saved", u"received", u"key"});
  const SymbolId method{3}, input{4}, saved{5}, received{6};
  for (std::uint32_t name = 4; name < 8; ++name)
    tree.symbols.push_back({{1}, {name}, BindingKind::kCompilerTemporary, DeclarationKind::kLet,
        NameEvidence::kSynthesized, TemporaryReason::kCrossRegionValue});
  const auto read = [&](SymbolId id) { return syntax.E(SymbolExpr{id}); };
  const auto save = [&](SymbolId id, ExprId value) { return syntax.E(AssignmentExpr{SymbolTarget{id}, value}); };
  const auto undef = [&] { return syntax.E(TreeLiteral{UndefinedLiteral{}}); };
  const auto sequence = [&](ExprId left, ExprId right) { return syntax.E(SequenceExpr{left, right}); };
  const auto guard = [&](SymbolId value, ExprId definition, ExprId branch, bool separated) {
    const auto equal = [&](ExprId operand, ExprId literal) {
      return syntax.E(BinaryExpr{analysis::BinaryOperator::kStrictEqual, operand, literal});
    };
    const auto nil = equal(separated ? read(value) : definition, syntax.E(TreeLiteral{NullLiteral{}}));
    const auto absent = equal(read(value), undef());
    auto test = syntax.E(LogicalExpr{TreeLogical::kOr, nil, absent});
    if (separated) test = sequence(definition, test);
    return syntax.E(ConditionalExpr{test, undef(), branch});
  };
  const auto first = save(saved, read(input));
  auto lookup = syntax.E(MemberExpr{read({0}), NameId{3}});
  if (history == CopyHistory::kSourceChanged || history == CopyHistory::kTargetChanged) {
    const auto target = history == CopyHistory::kSourceChanged ? input : saved;
    // This write commits after its RHS, whose inner save precedes it.
    lookup = sequence(save(target, sequence(first, read({2}))), lookup);
  } else if (history == CopyHistory::kConditionalSave) {
    lookup = sequence(syntax.E(ConditionalExpr{read({1}), first, undef()}), lookup);
  } else lookup = sequence(first, lookup);
  const auto repeat = save(saved, read(input));
  const auto call = syntax.E(CallExpr{read(method), {}, CallReference::kGuardedMember});
  auto branch = sequence(repeat, call);
  if (continuation) {
    const auto property = syntax.E(MemberExpr{read(received), ComputedKey{read({1})}});
    branch = guard(received, save(received, branch), sequence(save(saved, read(input)), property), true);
  }
  const auto root = guard(method, save(method, lookup), branch, false);
  tree.arguments = {syntax.E(ArrayElement{ArrayValueElement{root}}),
      syntax.E(ArrayElement{ArrayValueElement{read(saved)}})};
  if (history == CopyHistory::kCapturedTarget) {
    tree.symbols[saved.value].kind = BindingKind::kLocal;
    tree.symbols[saved.value].temporary.reset();
    tree.closure_captures.push_back(saved);
    const auto capture = syntax.E(FunctionExpr{{1}, {0, 1}});
    tree.arguments.push_back(syntax.E(ArrayElement{ArrayValueElement{capture}}));
  }
  tree.children = {syntax.S(DeclarationStmt{method, {}}), syntax.S(DeclarationStmt{input, read({2})}),
      syntax.S(DeclarationStmt{saved, {}}), syntax.S(DeclarationStmt{received, {}}),
      syntax.S(ReturnStmt{syntax.E(ArrayExpr{{0, static_cast<std::uint32_t>(tree.arguments.size())}})})};
  tree.body = syntax.S(BlockStmt{{1}, 0, static_cast<std::uint32_t>(tree.children.size())});
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  const auto plan = std::get<NullishSyntax>(PlanNullishSyntax(tree));
  const bool redundant = history == CopyHistory::kSame;
  Check(plan.projections[root.value].has_value() == redundant);
  if (redundant) {
    std::ostringstream output;
    const auto printed = PrintFunctionTree(tree, output);
    Check(plan.Omission(repeat).has_value());
    Check(!plan.Omission(first));
    Check(std::holds_alternative<PrintedFunction>(printed));
    Check(output.str().find("?.()") != std::string::npos);
    if (continuation) Check(output.str().find("?.[key]") != std::string::npos);
    const auto span = std::get<PrintedFunction>(printed).expressions[call.value];
    Check(span.begin < span.end);
    const auto skipped = std::get<PrintedFunction>(printed).expressions[repeat.value];
    Check(skipped.begin == skipped.end);
  }
}

enum class DefaultCase { kSplit, kCombined, kUnequal, kOtherTarget, kEffect, kPartial, kStorePresent, kFormation, kDefault, kDifferentCopy };
void CheckDefault(DefaultCase mode, bool loop = false) {
  Syntax s(1,false,false,false,false);
  auto& t = s.tree;
  t.statements.clear(); t.children.clear(); t.expressions.clear(); t.arguments.clear();
  t.scopes.resize(2);
  const auto read = s.E(SymbolExpr{{0}});
  const auto first = mode == DefaultCase::kFormation ?
      s.E(AssignmentExpr{SymbolTarget{{0}},read}) : read;
  const auto nil = s.E(BinaryExpr{analysis::BinaryOperator::kStrictEqual, first, s.E(TreeLiteral{NullLiteral{}})});
  const auto absent = [&] {
    return s.E(BinaryExpr{analysis::BinaryOperator::kStrictEqual,
        s.E(TreeLiteral{UndefinedLiteral{}}), s.E(SymbolExpr{{0}})});
  };
  const auto store = [&](unsigned target, int number) {
    return s.S(ExpressionStmt{s.E(AssignmentExpr{SymbolTarget{{target}},s.E(TreeLiteral{IntegerLiteral{number}})})});
  };
  const bool total = mode == DefaultCase::kDefault || mode == DefaultCase::kDifferentCopy;
  const auto copy = [&](unsigned from) {
    return s.S(ExpressionStmt{s.E(AssignmentExpr{SymbolTarget{{2}},s.E(SymbolExpr{{from}})})});
  };
  const auto a = total ? copy(1) : store(0, 7);
  auto yes = mode == DefaultCase::kEffect ? s.B({store(1, 3), a}) : s.B({a});
  const auto condition = mode == DefaultCase::kCombined ?
      s.E(LogicalExpr{TreeLogical::kOr, nil, absent()}) : nil;
  std::optional<StmtId> no;
  if (mode != DefaultCase::kPartial && mode != DefaultCase::kCombined) {
    const auto b = total ? copy(1) :
        store(mode == DefaultCase::kOtherTarget ? 1 : 0, mode == DefaultCase::kUnequal ? 8 : 7);
    std::optional<StmtId> other;
    if (mode == DefaultCase::kStorePresent) other = s.B({store(0, 9)});
    if (total) other = s.B({copy(mode == DefaultCase::kDefault ? 0 : 1)});
    const auto inner = s.S(IfStmt{absent(),s.B({b}),other});
    no = s.B({inner});
    const auto scope = std::get<BlockStmt>(t.statements[no->value].statement).scope;
    const auto& nested = std::get<IfStmt>(t.statements[inner.value].statement);
    for (auto arm : {std::optional{nested.consequent},other})
      if (arm) t.scopes[std::get<BlockStmt>(t.statements[arm->value].statement).scope.value].parent = scope;
  }
  const auto root = s.S(IfStmt{condition,yes,no});
  t.children.push_back(loop ? s.S(LoopStmt{s.B({root}),{}}) : root);
  t.children.push_back(s.S(ReturnStmt{s.E(SymbolExpr{{total ? 2U : 0U}})}));
  t.body = s.S(BlockStmt{{1},static_cast<std::uint32_t>(t.children.size()-2),2});
  const auto plan = std::get<NullishSyntax>(PlanNullishSyntax(t));
  const bool expected = mode == DefaultCase::kSplit || mode == DefaultCase::kCombined;
  Check((plan.statement_forms[root.value] == NullishStatementForm::kConditionalStore) == expected);
  Check((plan.statement_forms[root.value] == NullishStatementForm::kDefaultStore) ==
        (!loop && mode == DefaultCase::kDefault));
  if (loop) return;
  if (!expected && mode != DefaultCase::kDefault) return;
  std::ostringstream source;
  const auto printed = PrintFunctionTree(t,source);
  Check(std::holds_alternative<PrintedFunction>(printed));
  Check(source.str().find(total ? "source = value ?? key;" : "value ?" "?= 7;") != std::string::npos);
  const auto span = std::get<PrintedFunction>(printed).expressions[read.value];
  Check(span.begin < span.end);
}
}
int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--guarded-completion-source") {
    std::cout << CheckGuardedCompletion(false);
    return 0;
  }
  CheckGuardedCompletion(false);
  for (auto mode : {DefaultCase::kSplit, DefaultCase::kCombined, DefaultCase::kUnequal,
       DefaultCase::kOtherTarget, DefaultCase::kEffect, DefaultCase::kPartial, DefaultCase::kStorePresent,
       DefaultCase::kFormation, DefaultCase::kDefault, DefaultCase::kDifferentCopy})
    CheckDefault(mode);
  CheckDefault(DefaultCase::kDefault, true);
  CheckGuardedCompletion(true);
  for (const auto use : {GuardedResultUse::kTakenTail, GuardedResultUse::kSkippedTail,
      GuardedResultUse::kBeforeCall, GuardedResultUse::kAfterGuard}) CheckGuardedCompletion(false, use);
  for(const auto interference:{SaveInterference::kNone,SaveInterference::kSourceWrite,
      SaveInterference::kTargetWrite,SaveInterference::kConditionalSave})CheckGuardedSave(interference);
  for (const auto form : {StagedCall::kArgument, StagedCall::kChangedMethod, StagedCall::kNoArgument})
    CheckStagedCall(form);
  for (const auto form : {ContinuationEffect::kNoArgument, ContinuationEffect::kChangedCallee,
      ContinuationEffect::kObservedResult}) CheckContinuationEffects(1, form);
  CheckContinuationEffects(1, ContinuationEffect::kRetained);
  auto effects = CheckContinuationEffects(200, ContinuationEffect::kRetained);
  for (const auto count : {201U, 400U}) {
    const auto current = CheckContinuationEffects(count, ContinuationEffect::kRetained);
    Check(current < 3 * effects);
    effects = current;
  }
  for (const auto copy : {CopyHistory::kSame, CopyHistory::kSourceChanged, CopyHistory::kTargetChanged,
      CopyHistory::kConditionalSave, CopyHistory::kCapturedTarget})
    for (const bool continuation : {false, true}) CheckRepeatedExpressionSave(copy, continuation);
  for (const unsigned guards : {1u,200u,201u,402u}) for(const bool formed:{false,true})
    for(const bool computed:{false,true}) for(const bool chained:{false,true}) for(const bool reverse:{false,true}) for(const bool value:{false,true}) for(const bool assigned:{false,true}) {
      if(value && (computed || chained)) continue;
      Syntax syntax(guards,formed,computed,chained,reverse,value,assigned);std::ostringstream source;
      const auto result=PrintFunctionTree(syntax.tree,source);
      if(const auto* error=std::get_if<TreePrintFailure>(&result)) std::cerr<<"print error="<<unsigned(*error)<<'\n';
      Check(std::holds_alternative<PrintedFunction>(result));
      if(source.str().find("?.")==std::string::npos) {std::cerr<<"missing native optional statement\n";std::abort();}
      const auto& positions=std::get<PrintedFunction>(result);Check(positions.expressions[syntax.call.value].begin<positions.expressions[syntax.call.value].end);
      const auto planned=PlanNullishSyntax(syntax.tree);Check(std::holds_alternative<NullishSyntax>(planned));
      const auto& plan=std::get<NullishSyntax>(planned);Check(bool(plan.statement_projections[syntax.root.value]));
      if (assigned) {
        const auto store=plan.statement_assignments[syntax.root.value];Check(store.has_value());
        const auto range=positions.expressions[store->value];
        const auto call_range=positions.expressions[syntax.call.value];
        Check(range.begin<call_range.begin && range.end==call_range.end);
        Check(!plan.Omission(*store));
      }
      const auto base=plan.Base(syntax.tree,NullishRoot{syntax.root});
      const GeneratedRange boundary{positions.expressions[base.value].end,positions.expressions[base.value].end};
      for(std::size_t i=0;i<plan.statement_expressions_by.size();++i) if(plan.statement_expressions_by[i]) Check(positions.expressions[i]==boundary);
      for(std::size_t i=0;i<plan.statement_omitted_by.size();++i) if(plan.statement_omitted_by[i]) Check(positions.statements[i]==boundary);
      const auto shape=(assigned?32u:0u)+(formed?16u:0u)+(computed?8u:0u)+(chained?4u:0u)+(reverse?2u:0u)+(value?1u:0u);
      std::ostringstream mapping;tools::WriteTreePositions(mapping,syntax.tree,positions);Check(bool(mapping));
      if(argc>1) std::cout<<nlohmann::json{{"guards",guards},{"formed",formed},{"computed",computed},{"chained",chained},{"reverse",reverse},{"value",value},{"assigned",assigned},{"source",source.str()}}<<'\n';
    }
  // A void observation cannot erase abrupt completion, debugger, a second
  // effect, or guards that would consume a reference after an opaque effect.
  for(unsigned form=0;form<6;++form) for(const bool assigned:{false,true}) {
    Syntax syntax(1,form<4,false,false,false,false,assigned);
    const StmtId leaf{1};const auto original=syntax.tree.statements[leaf.value];
    const auto parent=std::find_if(syntax.tree.statements.begin(),syntax.tree.statements.end(),[&](const auto& node) {
      const auto* block=std::get_if<BlockStmt>(&node.statement);
      return block && block->child_count==1 && syntax.tree.children[block->first_child]==leaf;
    });Check(parent!=syntax.tree.statements.end());
    const auto parent_scope=std::get<BlockStmt>(parent->statement).scope;
    const ScopeId scope{static_cast<std::uint32_t>(syntax.tree.scopes.size())};syntax.tree.scopes.push_back({ScopeKind::kBlock,parent_scope});
    const auto kept=syntax.S(original.statement);
    const auto extra=form==0 ? syntax.S(DebuggerStmt{}) : form==1 ? syntax.S(ReturnStmt{}) :
      form==2 ? syntax.S(ExpressionStmt{syntax.E(MemberExpr{syntax.E(SymbolExpr{{0}}),NameId{3}})}) :
      form==4 ? syntax.S(ExpressionStmt{syntax.E(SymbolExpr{{0}})}) :
      form==5 ? syntax.S(ExpressionStmt{syntax.E(AssignmentExpr{SymbolTarget{{0}},
        syntax.E(CallExpr{syntax.E(SymbolExpr{{2}}),{0,0},CallReference::kValue})})}) :
      syntax.S(IfStmt{syntax.E(BinaryExpr{analysis::BinaryOperator::kStrictEqual,syntax.E(SymbolExpr{{0}}),syntax.E(TreeLiteral{NullLiteral{}})}),
        syntax.B({syntax.S(ExpressionStmt{syntax.E(MemberExpr{syntax.E(SymbolExpr{{0}}),NameId{3}})})}),syntax.B({})});
    if(form==3) {
      const auto& branch=std::get<IfStmt>(syntax.tree.statements[extra.value].statement);
      syntax.tree.scopes[std::get<BlockStmt>(syntax.tree.statements[branch.consequent.value].statement).scope.value].parent=scope;
      syntax.tree.scopes[std::get<BlockStmt>(syntax.tree.statements[branch.alternate->value].statement).scope.value].parent=scope;
    }
    const auto first=static_cast<std::uint32_t>(syntax.tree.children.size());
    syntax.tree.children.push_back(kept);syntax.tree.children.push_back(extra);syntax.tree.statements[leaf.value].statement=BlockStmt{scope,first,2};
    const auto planned=PlanNullishSyntax(syntax.tree);Check(std::holds_alternative<NullishSyntax>(planned));
    Check(!std::get<NullishSyntax>(planned).statement_projections[syntax.root.value]);
    std::ostringstream text;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(syntax.tree,text)));
    Check(text.str().find("if (")!=std::string::npos);
  }
  // A missing nil domain and a different binding are semantic counterexamples,
  // regardless of the guard's position or the common statement representation.
  for (const bool foreign : {false, true}) {
    Syntax syntax(1, true, false, false, false);
    const auto guard = std::find_if(syntax.tree.expressions.begin(), syntax.tree.expressions.end(), [&](const auto& node) {
      const auto* comparison = std::get_if<BinaryExpr>(&node.expression);
      if (!comparison) return false;
      const auto* literal = std::get_if<TreeLiteral>(&syntax.tree.expressions[comparison->right.value].expression);
      return literal && std::holds_alternative<UndefinedLiteral>(*literal);
    });
    Check(guard != syntax.tree.expressions.end());
    const auto& comparison = std::get<BinaryExpr>(guard->expression);
    if (foreign) syntax.tree.expressions[comparison.left.value].expression = SymbolExpr{{1}};
    else syntax.tree.expressions[comparison.right.value].expression = TreeLiteral{BooleanLiteral{false}};
    const auto planned = PlanNullishSyntax(syntax.tree);
    Check(std::holds_alternative<NullishSyntax>(planned));
    Check(!std::get<NullishSyntax>(planned).statement_projections[syntax.root.value]);
    std::ostringstream text;
    Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(syntax.tree, text)));
    Check(text.str().find("if (") != std::string::npos);
  }
  // All paths must store exactly once to the same declarative reference.
  // Neither a missing store, different target, non-undefined fallback nor a
  // property-reference evaluation is licensed by equal guard truth values.
  for (unsigned form=0;form<4;++form) {
    Syntax syntax(1,true,false,false,false,false,true);
    auto found=std::find_if(syntax.tree.expressions.begin(),syntax.tree.expressions.end(),[&](const auto& node) {
      const auto* store=std::get_if<AssignmentExpr>(&node.expression);
      return store && std::holds_alternative<TreeLiteral>(syntax.tree.expressions[store->value.value].expression);
    });
    Check(found!=syntax.tree.expressions.end());
    const auto id=static_cast<std::uint32_t>(found-syntax.tree.expressions.begin());
    auto& store=std::get<AssignmentExpr>(syntax.tree.expressions[id].expression);
    if(form==0) syntax.tree.expressions[id].expression=TreeLiteral{UndefinedLiteral{}};
    else if(form==1) store.target=SymbolTarget{{1}};
    else if(form==2) syntax.tree.expressions[store.value.value].expression=TreeLiteral{NullLiteral{}};
    else {
      const auto base=syntax.E(SymbolExpr{{2}});
      std::get<AssignmentExpr>(syntax.tree.expressions[id].expression).target=MemberTarget{base,NameId{3}};
    }
    const auto plan=std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));
    Check(!plan.statement_projections[syntax.root.value]);
  }
  for (const bool assigned : {false, true}) {
    Syntax bounded(201, true, true, true, true, false, assigned);
    const auto full = std::get<NullishSyntax>(PlanNullishSyntax(bounded.tree));

    Check(std::holds_alternative<NullishSyntax>(PlanNullishSyntax(bounded.tree)));
  }
}
