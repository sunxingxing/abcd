// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/loop_syntax.h"
#include "../../../src/source/loop_declarations.h"
#include "../../../src/source/loop_entry_projection.h"
#include "../../../src/source/source_names.h"
#include "../../../src/source/flow_dominance.h"
#include "../../../src/source/flow_liveness.h"
#include "../../../src/source/binding_initializer.h"
#include "../../../src/source/expression_children.h"
#include "../../../src/source/nullish_syntax.h"
#include "../../../src/source/tail_completion.h"
#include "../../../src/source/discarded_read.h"
#include "abcd/source/tree_printer.h"
#include "../../support/analysis/ssa_fixture.h"
#include <algorithm>
#include <array>
#include <sstream>
#include <nlohmann/json.hpp>
using namespace abcd;
using namespace abcd::source;
namespace {
// Independent source trees exercise entry ownership, not a bytecode layout.
struct Fixture {
  FunctionTree tree{}; StmtId loop{1}; std::optional<StmtId> outside;
  ExprId Expr(TreeExpression node) {
    const ExprId id{static_cast<std::uint32_t>(tree.expressions.size())}; tree.expressions.push_back({std::move(node), {0}}); return id;
  }
  StmtId Stmt(TreeStatement node) {
    const StmtId id{static_cast<std::uint32_t>(tree.statements.size())}; tree.statements.push_back({std::move(node), {0}}); return id;
  }
  ScopeId Scope(ScopeId parent, ScopeKind kind = ScopeKind::kBlock) {
    const ScopeId id{static_cast<std::uint32_t>(tree.scopes.size())}; tree.scopes.push_back({kind, parent}); return id;
  }
  StmtId Block(ScopeId scope, const std::vector<StmtId>& children) {
    const auto first = static_cast<std::uint32_t>(tree.children.size()); tree.children.insert(tree.children.end(), children.begin(), children.end());
    return Stmt(BlockStmt{scope, first, static_cast<std::uint32_t>(children.size()), {}});
  }
  ExprId Read(unsigned symbol) { return Expr(SymbolExpr{{symbol}}); }
  ExprId Call(unsigned symbol, std::optional<unsigned> argument = {}) {
    const auto first = static_cast<std::uint32_t>(tree.arguments.size()); if (argument) tree.arguments.push_back(Read(*argument));
    return Expr(CallExpr{Read(symbol), {first, argument ? 1U : 0U}, CallReference::kValue});
  }
  StmtId Store(unsigned symbol, ExprId value) { return Stmt(ExpressionStmt{Expr(AssignmentExpr{SymbolTarget{{symbol}}, value})}); }
  Fixture() = default;
  Fixture(unsigned form, unsigned count, bool reverse) {
    tree.callable = form == 3 ? CallableKind::kAsyncFunction : form == 4 ? CallableKind::kGenerator : CallableKind::kFunction;
    tree.strictness = Strictness::kStrict; tree.parameter_scope = {0}; tree.body_scope = {1}; tree.body = {0};
    tree.scopes = {{ScopeKind::kParameters, {}}, {ScopeKind::kFunctionBody, ScopeId{0}}};
    tree.names = {u"initial", u"setup", u"report", u"step", u"mark", u"choose", u"state", u"next", u"error", u"local", u"gate"};
    tree.origins = {OriginalSite{{0}, {0}}};
    for (unsigned i = 0; i < 6; ++i) {
      tree.symbols.push_back({{0}, {i}, BindingKind::kParameter, DeclarationKind::kParameter, NameEvidence::kSynthesized, {}});
      tree.parameters.push_back({{i}, {}, false});
    }
    for (unsigned i : {6U, 7U}) tree.symbols.push_back({{1}, {i}, BindingKind::kLocal, DeclarationKind::kLet, NameEvidence::kSynthesized, {}});
    if (form == 11) tree.symbols.push_back({{1}, {10}, BindingKind::kLocal, DeclarationKind::kLet, NameEvidence::kSynthesized, {}});
    tree.statements = {{BlockStmt{{1}, 0, 0, {}}, {0}}, {LoopStmt{{0}, {}}, {0}}};
    const auto protected_scope = Scope({1});
    auto entry_scope = protected_scope;
    if (form == 1) for (unsigned i = 0; i <= count; ++i) entry_scope = Scope(entry_scope);
    if (form == 5 || form == 10) entry_scope = Scope(protected_scope);
    const auto scope = Scope(entry_scope);
    auto test = Read(6); if (form == 11) test = Expr(LogicalExpr{TreeLogical::kAnd, test, Read(8)});
    std::vector<StmtId> body{Stmt(IfStmt{Expr(UnaryExpr{TreeUnary::kNot, test}), Block(Scope(scope), {Stmt(BreakStmt{loop, {}})}), {}})};
    for (unsigned i = 0; i <= (form == 12 ? 0 : count); ++i) body.push_back(Stmt(ExpressionStmt{Call(2, 6)}));
    if (form == 8) {
      body.push_back(Stmt(IfStmt{Call(5), Block(Scope(scope), {Store(6, Call(3, 6)), Stmt(ContinueStmt{loop, {}})}), {}}));
      body.push_back(Stmt(TryStmt{Block(Scope(scope), {Stmt(ExpressionStmt{Call(4)})}), {}, Block(Scope(scope), {Stmt(ExpressionStmt{Call(4)})})}));
    }
    body.push_back(Store(6, Call(3, 6))); body.push_back(Stmt(ContinueStmt{loop, {}}));
    std::get<LoopStmt>(tree.statements[loop.value].statement).body = Block(scope, body);
    std::vector<StmtId> entry{Store(7, Read(0)), Stmt(ExpressionStmt{Call(4)})};
    if (form == 11) { outside = Store(8, Call(4)); entry.insert(entry.begin(), *outside); }
    std::vector<StmtId> locals; unsigned argument = 7;
    if (form == 12) for (unsigned i = 0; i < count; ++i) {
      const auto symbol = static_cast<std::uint32_t>(tree.symbols.size()), name = static_cast<std::uint32_t>(tree.names.size());
      const auto digits = std::to_string(i); tree.names.push_back(u"chain" + std::u16string(digits.begin(), digits.end()));
      tree.symbols.push_back({{1}, {name}, BindingKind::kLocal, DeclarationKind::kLet, NameEvidence::kSynthesized, {}});
      locals.push_back(Stmt(DeclarationStmt{{symbol}, {}}));
      entry.push_back(Store(symbol, Read(argument))); entry.push_back(Stmt(ExpressionStmt{Call(4)})); argument = symbol;
    }
    std::optional<ExprId> setup;
    if (form != 9) setup = Call(1, argument);
    if (form == 3) setup = Expr(AwaitExpr{*setup}); if (form == 4) setup = Expr(YieldExpr{*setup});
    if (form == 2) entry.push_back(Stmt(IfStmt{Call(5), Block(Scope(entry_scope), {Store(6, *setup)}), Block(Scope(entry_scope), {Store(6, Read(7))})}));
    else if (form == 9) {
      const auto local = static_cast<std::uint32_t>(tree.symbols.size());
      tree.symbols.push_back({protected_scope, {9}, BindingKind::kLocal, DeclarationKind::kLet, NameEvidence::kSynthesized, {}});
      entry.push_back(Store(6, Read(local))); entry.push_back(Stmt(DeclarationStmt{{local}, Read(0)}));
    } else entry.push_back(Store(6, *setup));
    if (form == 7) {
      const auto local = static_cast<std::uint32_t>(tree.symbols.size());
      tree.symbols.push_back({protected_scope, {9}, BindingKind::kLocal, DeclarationKind::kLet, NameEvidence::kSynthesized, {}});
      entry.push_back(Stmt(DeclarationStmt{{local}, Call(4)}));
    }
    std::vector<StmtId> protected_body;
    if (form == 1) {
      // Initial roots and the loop are in different transparent blocks.
      auto inner = Block(entry_scope, {entry[1], entry[2], loop});
      for (auto parent = *tree.scopes[entry_scope.value].parent; parent != protected_scope; parent = *tree.scopes[parent.value].parent)
        inner = Block(parent, {inner});
      protected_body = {entry[0], inner};
    } else if (form == 5 || form == 10) {
      std::vector<StmtId> nested;
      if (form == 5) {
        const auto local = static_cast<std::uint32_t>(tree.symbols.size());
        tree.symbols.push_back({entry_scope, {9}, BindingKind::kLocal, DeclarationKind::kLet, NameEvidence::kSynthesized, {}});
        nested.push_back(Stmt(DeclarationStmt{{local}, {}}));
      }
      nested.push_back(loop); const auto inner = Block(entry_scope, nested);
      if (form == 10) {
        tree.labels.push_back(inner); tree.children.push_back(Stmt(BreakStmt{inner, LabelId{0}}));
        auto& block = std::get<BlockStmt>(tree.statements[inner.value].statement); block.label = LabelId{0}; ++block.child_count;
      }
      protected_body = entry; protected_body.push_back(inner);
    } else { protected_body = entry; protected_body.push_back(loop); }
    const auto catch_scope = Scope({1}, ScopeKind::kCatch);
    const auto caught = static_cast<std::uint32_t>(tree.symbols.size());
    tree.symbols.push_back({catch_scope, {8}, BindingKind::kCatchParameter, DeclarationKind::kCatchParameter, NameEvidence::kSynthesized, {}});
    if (form == 6) protected_body = {loop};
    const auto region = Stmt(TryStmt{Block(protected_scope, protected_body), CatchClause{{caught}, Block(catch_scope, {Stmt(ReturnStmt{Read(6)})})}, {}});
    std::vector<StmtId> roots{Stmt(DeclarationStmt{{6}, Read(0)}), Stmt(DeclarationStmt{{7}, {}})};
    roots.insert(roots.end(), locals.begin(), locals.end());
    if (form == 11) roots.push_back(Stmt(DeclarationStmt{{8}, {}}));
    if (form == 6) roots.insert(roots.end(), entry.begin(), entry.end());
    roots.push_back(region); roots.push_back(Stmt(ReturnStmt{Read(6)}));
    const auto first = static_cast<std::uint32_t>(tree.children.size()); tree.children.insert(tree.children.end(), roots.begin(), roots.end());
    std::get<BlockStmt>(tree.statements[0].statement) = {{1}, first, static_cast<std::uint32_t>(roots.size()), {}};
    if (reverse) Reverse();
    for (std::uint32_t s = 0; s < tree.statements.size(); ++s)
      if (const auto* block = std::get_if<BlockStmt>(&tree.statements[s].statement))
        for (std::uint32_t i = 0; i <= block->child_count; ++i) {
          const auto index = static_cast<std::uint32_t>(tree.anchors.size()); tree.anchors.push_back({BlockBoundary{{s}, i}, {0}});
          tree.operations.push_back({{index}, AnchorId{index}});
        }
  }
  void Reverse() {
    const auto total = static_cast<std::uint32_t>(tree.statements.size()); const auto remap = [&](StmtId id) { return StmtId{total - 1 - id.value}; };
    for (auto& child : tree.children) child = remap(child);
    for (auto& label : tree.labels) label = remap(label);
    for (auto& statement : tree.statements) {
      if (auto* node = std::get_if<LoopStmt>(&statement.statement)) node->body = remap(node->body);
      if (auto* node = std::get_if<IfStmt>(&statement.statement)) { node->consequent = remap(node->consequent); if (node->alternate) node->alternate = remap(*node->alternate); }
      if (auto* node = std::get_if<TryStmt>(&statement.statement)) { node->body = remap(node->body); if (node->handler) node->handler->body = remap(node->handler->body); if (node->finalizer) node->finalizer = remap(*node->finalizer); }
      if (auto* node = std::get_if<BreakStmt>(&statement.statement)) node->target = remap(node->target);
      if (auto* node = std::get_if<ContinueStmt>(&statement.statement)) node->target = remap(node->target);
    }
    tree.body = remap(tree.body); loop = remap(loop); if (outside) outside = remap(*outside); std::reverse(tree.statements.begin(), tree.statements.end());
  }
};
void CoalescedLoopEntry(bool reverse, bool split, bool coupled, bool emit) {
  // Retire the trailing index declaration in favor of either the enclosing
  // slot or the loop state. Only the latter merge permits a native declaration.
  Fixture fixture;
  auto& tree=fixture.tree;
  tree.callable=CallableKind::kFunction;tree.strictness=Strictness::kStrict;
  tree.parameter_scope={0};tree.body_scope={1};
  tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}}};
  tree.origins={OriginalSite{{0},{0}}};
  tree.names={u"initial",u"setup",u"report",u"step",u"mark",u"state",u"index",u"next"};
  for(unsigned i=0;i<5;++i) {
    tree.symbols.push_back({{0},{i},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kSynthesized,{}});
    tree.parameters.push_back({{i},{},false});
  }
  std::vector<StmtId> roots;
  for(unsigned i=5;i<8;++i) {
    tree.symbols.push_back({{1},{i},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kPhiJoin});
    roots.push_back(fixture.Stmt(DeclarationStmt{{i},{}}));
  }
  roots.push_back(fixture.Store(7,fixture.Call(1,0)));
  roots.push_back(fixture.Stmt(ExpressionStmt{fixture.Call(4)}));
  roots.push_back(fixture.Stmt(ExpressionStmt{fixture.Call(2,7)}));
  const auto entry=fixture.Scope({1});
  const auto loop_scope=split?fixture.Scope(entry):entry;
  fixture.loop=fixture.Stmt(LoopStmt{{},{}});
  const auto body=fixture.Scope(loop_scope);
  const auto ended=fixture.Expr(UnaryExpr{TreeUnary::kNot,fixture.Read(5)});
  const auto leave=fixture.Block(fixture.Scope(body),{fixture.Stmt(BreakStmt{fixture.loop,{}})});
  std::vector<StmtId> body_children{fixture.Stmt(IfStmt{ended,leave,{}})};
  if(coupled) {
    body_children.push_back(fixture.Stmt(ExpressionStmt{fixture.Call(2,5)}));
    body_children.push_back(fixture.Store(6,fixture.Call(3,6)));
    body_children.push_back(fixture.Store(5,fixture.Read(6)));
  } else {
    body_children.push_back(fixture.Store(7,fixture.Call(3,6)));
    body_children.push_back(fixture.Stmt(ExpressionStmt{fixture.Call(2,5)}));
    body_children.push_back(fixture.Store(5,fixture.Call(3,5)));
    body_children.push_back(fixture.Store(6,fixture.Read(7)));
  }
  body_children.push_back(fixture.Stmt(ContinueStmt{fixture.loop,{}}));
  const auto body_stmt=fixture.Block(body,body_children);
  std::get<LoopStmt>(tree.statements[fixture.loop.value].statement).body=body_stmt;
  const auto state=fixture.Store(5,fixture.Call(1,0)), index=fixture.Store(6,fixture.Read(5));
  roots.push_back(split?fixture.Block(entry,{state,fixture.Block(loop_scope,{index,fixture.loop})}):
      fixture.Block(entry,{state,index,fixture.loop}));
  tree.body=fixture.Block({1},roots);
  if(reverse)fixture.Reverse();
  const auto loops=std::get<LoopSyntax>(PlanLoopSyntax(tree));
  test::Check(loops.initializers[fixture.loop.value].has_value());
  std::ostringstream source;
  test::Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,source)));
  if(emit)std::cout<<nlohmann::json{{"source",source.str()},{"coalescedEntry",true},{"coupled",coupled}}<<'\n';
}
std::uint64_t Native(unsigned form, unsigned count, bool reverse, bool emit) {
  Fixture fixture(form == 8 ? 1 : 0, count, false); auto& tree = fixture.tree;
  tree.symbols[6].kind = form == 6 ? BindingKind::kLocal : BindingKind::kCompilerTemporary;
  tree.symbols[7].kind = BindingKind::kCompilerTemporary;
  if (form != 6) tree.symbols[6].temporary = TemporaryReason::kPhiJoin;
  tree.symbols[7].temporary = TemporaryReason::kEffectSnapshot;
  // Preserve all expression ownership while replacing the initial source-local
  // value with private undefined storage. The old parameter read is discarded.
  const auto root = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
  const auto old = tree.children[root.first_child];
  const auto initial = *std::get<DeclarationStmt>(tree.statements[old.value].statement).initializer;
  tree.statements[old.value].statement = ExpressionStmt{initial};
  const auto declaration = fixture.Stmt(DeclarationStmt{{6}, {}});
  tree.children.insert(tree.children.begin() + root.first_child, declaration);
  // Stmt() can relocate the statement arena.
  ++std::get<BlockStmt>(tree.statements[tree.body.value].statement).child_count;
  for (auto& statement : tree.statements) if (const auto* returned = std::get_if<ReturnStmt>(&statement.statement); returned && returned->value) {
    if (form == 3 && returned->value == std::get<ReturnStmt>(tree.statements[tree.children.back().value].statement).value) continue;
    tree.expressions[returned->value->value].expression = TreeLiteral{UndefinedLiteral{}};
  }
  for (auto& expression : tree.expressions) if (const auto* call = std::get_if<CallExpr>(&expression.expression)) {
    const auto* callee = std::get_if<SymbolExpr>(&tree.expressions[call->callee.value].expression);
    if (callee && callee->symbol == SymbolId{1} && form == 4)
      std::get<SymbolExpr>(tree.expressions[tree.arguments[call->arguments.first].value].expression).symbol = {6};
  }
  if (form == 1 || form == 2) {
    tree.callable = form == 1 ? CallableKind::kAsyncFunction : CallableKind::kGenerator;
    std::optional<ExprId> store;
    for (unsigned i = 0; i < tree.expressions.size(); ++i) if (const auto* assignment = std::get_if<AssignmentExpr>(&tree.expressions[i].expression))
      if (const auto* target = std::get_if<SymbolTarget>(&assignment->target); target && target->symbol == SymbolId{6}) {
        const auto* call = std::get_if<CallExpr>(&tree.expressions[assignment->value.value].expression);
        if (call && std::get<SymbolExpr>(tree.expressions[call->callee.value].expression).symbol == SymbolId{1}) store = ExprId{i};
      }
    test::Check(store.has_value()); const auto value = std::get<AssignmentExpr>(tree.expressions[store->value].expression).value;
    const auto suspended = form == 1 ? fixture.Expr(AwaitExpr{value}) : fixture.Expr(YieldExpr{value});
    std::get<AssignmentExpr>(tree.expressions[store->value].expression).value = suspended;
  }
  if (form == 5) {
    // The entry observation retains its undefined value independently of the
    // storage used after the successful loop initializer.
    for (auto& expression : tree.expressions) if (auto* assignment = std::get_if<AssignmentExpr>(&expression.expression))
      if (const auto* target = std::get_if<SymbolTarget>(&assignment->target); target && target->symbol == SymbolId{7})
        std::get<SymbolExpr>(tree.expressions[assignment->value.value].expression).symbol = {6};
  }
  if (form == 7) {
    // A declarator list is not limited to a fixed number of SSA copies.
    const auto insert = [&](StmtId owner, unsigned index, const std::vector<StmtId>& items) {
      const auto at = std::get<BlockStmt>(tree.statements[owner.value].statement).first_child + index;
      tree.children.insert(tree.children.begin() + at, items.begin(), items.end());
      for (unsigned i = 0; i < tree.statements.size(); ++i) if (auto* block = std::get_if<BlockStmt>(&tree.statements[i].statement)) {
        if (i == owner.value) block->child_count += items.size();
        else if (block->first_child >= at) block->first_child += items.size();
      }
    };
    std::optional<StmtId> entry;
    unsigned index = 0;
    for (unsigned i = 0; i < tree.statements.size(); ++i) if (const auto* block = std::get_if<BlockStmt>(&tree.statements[i].statement))
      for (unsigned child = 0; child < block->child_count; ++child) if (tree.children[block->first_child + child] == fixture.loop) {entry = StmtId{i}; index = child;}
    test::Check(entry.has_value()); std::vector<StmtId> declarations, stores;
    unsigned previous = 6;
    for (unsigned i = 0; i < count; ++i) {
      const auto symbol = static_cast<std::uint32_t>(tree.symbols.size()), name = static_cast<std::uint32_t>(tree.names.size());
      const auto digits = std::to_string(i); tree.names.push_back(u"copy" + std::u16string(digits.begin(), digits.end()));
      tree.symbols.push_back({{1}, {name}, BindingKind::kCompilerTemporary, DeclarationKind::kLet, NameEvidence::kSynthesized, TemporaryReason::kPhiJoin});
      declarations.push_back(fixture.Stmt(DeclarationStmt{{symbol}, {}})); stores.push_back(fixture.Store(symbol, fixture.Read(previous))); previous = symbol;
    }
    insert(*entry, index, stores);
    insert(tree.body, 0, declarations);
  }
  if (form == 9) {
    tree.labels.push_back(fixture.loop); std::get<LoopStmt>(tree.statements[fixture.loop.value].statement).label = LabelId{0};
    std::optional<StmtId> next;
    for (unsigned i = 0; i < tree.statements.size(); ++i) if (std::holds_alternative<ContinueStmt>(tree.statements[i].statement)) next = StmtId{i};
    test::Check(next.has_value());
    const auto body = std::get<LoopStmt>(tree.statements[fixture.loop.value].statement).body;
    const auto parent = std::get<BlockStmt>(tree.statements[body.value].statement).scope;
    const auto nested = fixture.Block(fixture.Scope(parent), {fixture.Stmt(ContinueStmt{fixture.loop, LabelId{0}})});
    tree.statements[next->value].statement = LoopStmt{nested, {}};
  }
  tree.anchors.clear(); tree.operations.clear(); if (reverse) fixture.Reverse();
  for (unsigned i = 0; i < tree.statements.size(); ++i) if (const auto* block = std::get_if<BlockStmt>(&tree.statements[i].statement))
    for (unsigned child = 0; child <= block->child_count; ++child) {
      const auto anchor = static_cast<std::uint32_t>(tree.anchors.size());
      tree.anchors.push_back({BlockBoundary{{i}, child}, {0}}); tree.operations.push_back({{anchor}, AnchorId{anchor}});
    }
  const auto structure = VerifyTreeStructure(tree);
  test::Check(std::holds_alternative<TreeStructure>(structure));
  const auto loops = std::get<LoopSyntax>(PlanLoopSyntax(tree));
  const auto nullish = std::get<NullishSyntax>(PlanNullishSyntax(tree));
  const auto planned = PlanBindingInitializers(tree, loops, nullish);test::Check(std::holds_alternative<BindingInitializers>(planned));
  const auto& bindings = std::get<BindingInitializers>(planned);
  std::ostringstream source; const auto printed = PrintFunctionTree(tree, source); test::Check(std::holds_alternative<PrintedFunction>(printed));
  // Normalized entry reads no longer require the loop's later storage. An
  // actual post-loop read (form 3) still prevents narrowing its lifetime.
  const bool lexical = form != 3;
  test::Check((source.str().find("for (let state = ") != std::string::npos) == lexical);
  const auto& ranges = std::get<PrintedFunction>(printed);
  const auto completion = ImplicitTailCompletion(tree);
  std::vector<bool> elided(tree.expressions.size());
  if (completion && completion->value) elided[completion->value->value] = true;
  for(unsigned i=0;i<tree.statements.size();++i)if(bindings.omitted[i]) {
    const auto* effect=std::get_if<ExpressionStmt>(&tree.statements[i].statement);
    if(!effect)continue;
    std::vector<ExprId> pending{effect->expression};
    while(!pending.empty()) {
      const auto id=pending.back();pending.pop_back();
      if(bindings.forwarded_values[i]==id||elided[id.value])continue;
      elided[id.value]=true;VisitExpressionChildren(tree,tree.expressions[id.value].expression,
          [&](ExprId child){
            if(const auto transport=bindings.transports[id.value];transport&&transport->value==child)return;
            pending.push_back(child);
          });
      if(const auto replacement=bindings.replacements[id.value])pending.push_back(*replacement);
    }
  }
  for (unsigned i = 0; i < tree.statements.size(); ++i) if (const auto read = DiscardedInvocationRead(tree, StmtId{i})) elided[read->value] = true;
  for (unsigned i = 0; i < tree.statements.size(); ++i) if (const auto value = ElidedUndefinedReturn(tree, StmtId{i})) elided[value->value] = true;
  for (unsigned i = 0; i < ranges.expressions.size(); ++i) {
    const auto range = ranges.expressions[i];
    test::Check(range.begin <= range.end && range.end <= source.str().size());
    if (range.begin == range.end) {
      if(!elided[i]||!range.begin)std::cerr<<"binding="<<form<<" count="<<count<<" reverse="<<reverse<<" expr="<<i<<" kind="<<tree.expressions[i].expression.index()<<" replacement="<<bindings.replacements[i].has_value()<<" at="<<range.begin<<'\n';
      test::Check(elided[i] && range.begin > 0);
    }
  }
  for (const auto anchor : ranges.anchors) test::Check(anchor > 0 && anchor <= source.str().size());
  if (emit) std::cout << nlohmann::json{{"source", source.str()}, {"lexical", lexical}, {"binding", form}, {"count", count}} << '\n';
  return bindings.work;
}
void EntryScopeReads(bool reverse) {
  FunctionTree tree{};tree.callable=CallableKind::kFunction;tree.parameter_scope={0};tree.body_scope={1};tree.body={0};
  tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}},{ScopeKind::kBlock,ScopeId{1}}};
  tree.origins={OriginalSite{{0},{0}}};tree.names={u"prefix",u"index"};
  for(unsigned i=0;i<2;++i)tree.symbols.push_back({{1},{i},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kPhiJoin});
  tree.expressions={{IntegerLiteral{1},{0}},{AssignmentExpr{SymbolTarget{{0}},ExprId{0}},{0}},
      {SymbolExpr{{1}},{0}},{IntegerLiteral{2},{0}},{AssignmentExpr{SymbolTarget{{1}},ExprId{3}},{0}},
      {SymbolExpr{{0}},{0}},{SymbolExpr{{1}},{0}}};
  tree.statements={{BlockStmt{{1},0,7},{0}},{DeclarationStmt{{0},{}},{0}},{DeclarationStmt{{1},{}},{0}},
      {ExpressionStmt{{1}},{0}},{ExpressionStmt{{2}},{0}},{ExpressionStmt{{4}},{0}},
      {LoopStmt{{8},{}},{0}},{ReturnStmt{ExprId{5}},{0}},{BlockStmt{{2},7,2},{0}},
      {ExpressionStmt{{6}},{0}},{BreakStmt{{6},{}},{0}}};
  tree.children={{1},{2},{3},{4},{5},{6},{7},{9},{10}};
  test::Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  LoopSyntax loops;loops.initializers.resize(tree.statements.size());loops.initializers[6]=LoopInitializerSyntax{0,3};
  loops.initializer_roots={{{3},{}},{{4},{}},{{5},{}}};
  BindingInitializers plan;plan.statements.resize(tree.statements.size());plan.omitted.resize(tree.statements.size());
  plan.loop_declarations.resize(tree.statements.size());plan.statements[3]=BindingInitializer{{0},{1},DeclarationKind::kLet};
  plan.statements[5]=BindingInitializer{{1},{4},DeclarationKind::kLet};
  std::vector<std::optional<StmtId>> declarations{StmtId{1},StmtId{2}};
  const auto grammar=std::get<LoopDeclarations>(PlanLoopDeclarations(loops,plan,declarations));
  std::vector<SourceRegion> regions{{{0},{3}},{{1},{3}},{{2},{3}}};
  const SourceRegionId enclosing{reverse?2U:0U},loop{1};
  std::vector<SourceAllocation> allocations{ScopeId{1},LegacyLoopAllocation{},ScopeId{2}};
  if(reverse){std::reverse(regions.begin(),regions.end());std::reverse(allocations.begin(),allocations.end());}
  std::vector<SourceBindingScope> original(2,OriginalBindingScope{enclosing}),projected(2,ProjectedBindingScope{loop});
  std::vector<std::optional<SourcePosition>> occurrences(tree.statements.size(),SourcePosition{0});
  for(unsigned i:{3U,4U,5U,6U})occurrences[i]=SourcePosition{1};
  for(unsigned i:{8U,9U,10U})occurrences[i]=SourcePosition{2};
  std::vector<LoopEntryOccurrence> entries(tree.statements.size());
  for(unsigned i:{3U,4U,5U})entries[i]={StmtId{i},SourcePosition{0}};
  const std::array<SourceSpellingId,2> spellings{SourceSpellingId{0},SourceSpellingId{1}};
  const SourceScopeProjection scopes{regions,occurrences,projected,{},{},spellings,{},allocations};
  const auto adapted=std::get<LoopEntryProjection>(ProjectLoopEntryFlow(grammar,plan.statements,{},original,scopes,entries));
  std::vector<std::optional<SymbolId>> aliases(2);std::vector<std::optional<PrimitiveId>> literals(2);
  std::vector<std::optional<ExprId>> replacements(tree.expressions.size());
  std::vector<ExpressionEvaluation> evaluations(tree.expressions.size(),ExpressionEvaluation::kRequired);
  std::vector<std::uint8_t> stores(tree.expressions.size(),1);
  LegacyFlowProjection projection{aliases,literals,replacements,plan.omitted,evaluations,stores};
  projection.initializers=adapted.initializers;projection.source_scopes=scopes;
  projection.source_scopes.bindings=adapted.bindings;projection.source_scopes.occurrences=adapted.occurrences;
  projection.source_scopes.loop_allocations=adapted.allocations;
  const auto flow=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,projection));
  const std::array queries{SourceNameQuery{SymbolId{0},StmtId{7}},SourceNameQuery{SymbolId{1},StmtId{4}},SourceNameQuery{SymbolId{1},StmtId{9}}};
  const auto names=std::get<SourceNameResults>(ResolveSourceNames(flow,queries));
  test::Check(names.resolutions[0]==SourceNameResolution::kResolved);
  test::Check(names.resolutions[1]==SourceNameResolution::kUnavailable);
  test::Check(names.resolutions[2]==SourceNameResolution::kResolved);
  const auto prefix=std::find_if(flow.definitions.begin(),flow.definitions.end(),[](const auto& definition){return definition.write==ExprId{1};});
  test::Check(prefix!=flow.definitions.end() && prefix->kind==FlowDefinitionKind::kAssignment);
  const auto native=std::find_if(flow.definitions.begin(),flow.definitions.end(),[](const auto& definition){return definition.write==ExprId{4};});
  test::Check(native!=flow.definitions.end() && native->kind==FlowDefinitionKind::kInitializer);
  // Allocation is a semantic event shared by every native declarator, before
  // any initializer evaluation. The outlined prefix cannot acquire that unit.
  test::Check(flow.bindings[1].allocation.has_value());
  const auto allocated=*flow.bindings[1].allocation;
  test::Check(flow.events[allocated.value].kind==FlowEventKind::kEnterLoopEnvironment);
  test::Check(flow.events[allocated.value].loop_environment==StmtId{6});
  const auto order=std::get<FlowDominance>(AnalyzeFlowDominance(flow));
  test::Check(order.Dominates(flow.expressions[2],allocated));
  test::Check(order.Dominates(allocated,flow.expressions[3]));
  test::Check(order.Dominates(allocated,native->point));
  test::Check(flow.bindings[0].allocation!=allocated);

}
std::uint64_t NativeEntryOrder(unsigned count,bool reverse,bool future,bool split) {
  FunctionTree tree{};tree.callable=CallableKind::kFunction;tree.parameter_scope={0};tree.body_scope={1};tree.body={0};
  tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}},
      {ScopeKind::kBlock,ScopeId{1}},{ScopeKind::kBlock,ScopeId{1}}};tree.origins={OriginalSite{{0},{0}}};
  const auto expr=[&](TreeExpression node){const ExprId id{static_cast<std::uint32_t>(tree.expressions.size())};tree.expressions.push_back({std::move(node),{0}});return id;};
  const auto stmt=[&](TreeStatement node){const StmtId id{static_cast<std::uint32_t>(tree.statements.size())};tree.statements.push_back({std::move(node),{0}});return id;};
  const auto block=[&](ScopeId scope,const std::vector<StmtId>& children){
    const auto first=static_cast<std::uint32_t>(tree.children.size());tree.children.insert(tree.children.end(),children.begin(),children.end());
    return stmt(BlockStmt{scope,first,static_cast<std::uint32_t>(children.size())});
  };
  stmt(BlockStmt{{1},0,0});const auto loop=stmt(LoopStmt{{0},{}});
  std::vector<StmtId> original,roots;std::vector<ExprId> rhs,assignments;
  for(unsigned i=0;i<count;++i) {
    const auto digits=std::to_string(i);tree.names.push_back(u"value"+std::u16string(digits.begin(),digits.end()));
    tree.symbols.push_back({{1},{i},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kPhiJoin});
    original.push_back(stmt(DeclarationStmt{{i},{}}));
    rhs.push_back(i?expr(SymbolExpr{{i-1}}):future?expr(SymbolExpr{{count-1}}):expr(IntegerLiteral{1}));
    assignments.push_back(expr(AssignmentExpr{SymbolTarget{{i}},rhs.back()}));roots.push_back(stmt(ExpressionStmt{assignments.back()}));
  }
  // A binding in the same lexical region is not necessarily a native header
  // member. Its own declaration must not gain the header allocation proof.
  tree.names.push_back(u"peer");tree.symbols.push_back({{2},{count},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}});
  const auto peer=stmt(DeclarationStmt{{count},expr(IntegerLiteral{2})});
  const auto read=expr(SymbolExpr{{count-1}});
  const auto read_statement=stmt(ExpressionStmt{read});
  const auto body=block({2},{peer,read_statement,stmt(BreakStmt{loop,{}})});
  std::get<LoopStmt>(tree.statements[loop.value].statement).body=body;
  const auto prefix=stmt(ExpressionStmt{expr(IntegerLiteral{0})});
  auto children=original;children.push_back(prefix);
  if(split)children.push_back(block({3},roots));else children.insert(children.end(),roots.begin(),roots.end());
  children.push_back(loop);
  const auto first=static_cast<std::uint32_t>(tree.children.size());tree.children.insert(tree.children.end(),children.begin(),children.end());
  std::get<BlockStmt>(tree.statements[0].statement)={{1},first,static_cast<std::uint32_t>(children.size())};
  const auto remap=[&](StmtId id){return reverse?StmtId{static_cast<std::uint32_t>(tree.statements.size()-1-id.value)}:id;};
  if(reverse) {
    for(auto& child:tree.children)child=remap(child);
    for(auto& statement:tree.statements)std::visit([&](auto& node){using T=std::decay_t<decltype(node)>;
      if constexpr(std::is_same_v<T,LoopStmt>)node.body=remap(node.body);
      else if constexpr(std::is_same_v<T,BreakStmt>)node.target=remap(node.target);
    },statement.statement);
    tree.body=remap(tree.body);std::reverse(tree.statements.begin(),tree.statements.end());
  }
  if(!split)tree.scopes.pop_back();
  test::Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  LoopSyntax syntax;syntax.initializers.resize(tree.statements.size());syntax.initializers[remap(loop).value]=LoopInitializerSyntax{0,count};
  BindingInitializers plan;plan.statements.resize(tree.statements.size());plan.omitted.resize(tree.statements.size());plan.loop_declarations.resize(tree.statements.size());
  std::vector<std::optional<StmtId>> declarations(count+1);
  for(unsigned i=0;i<count;++i) {
    syntax.initializer_roots.push_back({remap(roots[i]),{}});plan.statements[remap(roots[i]).value]=BindingInitializer{{i},assignments[i],DeclarationKind::kLet};
    declarations[i]=remap(original[i]);plan.omitted[remap(original[i]).value]=1;
  }
  const auto grammar=std::get<LoopDeclarations>(PlanLoopDeclarations(syntax,plan,declarations));
  test::Check(grammar.environments.size()==1 && grammar.environments[0].entry==remap(roots[0]));
  std::vector<SourceRegion> regions{{{0},{4}},{{2},{3}},{{1},{4}}};
  std::vector<SourceAllocation> allocations{ScopeId{1},ScopeId{2},LegacyLoopAllocation{}};
  std::vector<SourceBindingScope> original_bindings(count+1,OriginalBindingScope{SourceRegionId{0}}),projected(count+1,ProjectedBindingScope{SourceRegionId{2}});
  std::vector<std::optional<SourcePosition>> occurrences(tree.statements.size(),SourcePosition{1});
  occurrences[remap(prefix).value]=SourcePosition{0};occurrences[remap(read_statement).value]=SourcePosition{2};
  std::vector<SourceSpellingId> spellings;for(unsigned i=0;i<=count;++i)spellings.push_back({i});
  std::vector<LoopEntryOccurrence> entry_occurrences(tree.statements.size());
  const SourceScopeProjection scopes{regions,occurrences,projected,{},{},spellings,{},allocations};
  const auto entry=std::get<LoopEntryProjection>(ProjectLoopEntryFlow(grammar,plan.statements,{},original_bindings,scopes,entry_occurrences));
  std::vector<std::optional<SymbolId>> aliases(count+1);std::vector<std::optional<PrimitiveId>> literals(count+1);
  std::vector<std::optional<ExprId>> replacements(tree.expressions.size());
  std::vector<ExpressionEvaluation> evaluations(tree.expressions.size(),ExpressionEvaluation::kRequired);
  std::vector<std::uint8_t> stores(tree.expressions.size(),1);
  LegacyFlowProjection projection{aliases,literals,replacements,plan.omitted,evaluations,stores};
  projection.initializers=entry.initializers;projection.source_scopes=scopes;projection.source_scopes.loop_allocations=entry.allocations;
  const auto flow=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,projection));
  const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow));
  const auto allocated=*flow.bindings[0].allocation;
  test::Check(!flow.bindings[count].allocation && !flow.ResetsBinding({count},allocated));
  unsigned environments=0;for(const auto& event:flow.events)environments+=event.kind==FlowEventKind::kEnterLoopEnvironment;
  test::Check(environments==1 && flow.events[allocated.value].loop_environment==remap(loop));
  test::Check(initialized.order.Dominates(flow.statements[remap(prefix).value],allocated));
  for(unsigned i=0;i<count;++i) {
    test::Check(flow.bindings[i].allocation==allocated && flow.ResetsBinding({i},allocated));
    test::Check(initialized.order.Dominates(allocated,flow.expressions[rhs[i].value]));
  }
  for(const auto& reference:flow.references)if(reference.kind==FlowReferenceKind::kRead) {
    const auto site=std::get<ExprId>(reference.site);
    test::Check(initialized.Completed(reference.binding,reference.point)==(site!=rhs[0]));
  }
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
  if(future) {
    const auto found=std::find_if(flow.references.begin(),flow.references.end(),[&](const auto& reference){return reference.site==FlowReferenceSite{rhs[0]};});
    test::Check(found!=flow.references.end());
    test::Check(std::any_of(live.unavailable.begin(),live.unavailable.end(),[&](const auto& fact){return fact.binding==SymbolId{count-1};}));
  }
  // A trial with declaration completion before its proposed allocation must
  // recompute completion. It cannot reuse the original successful certificate.
  if(count==2) {
    auto trial_allocations=entry.allocations;for(auto& member:trial_allocations)if(member)member->entry=remap(roots[1]);
    projection.source_scopes.loop_allocations=trial_allocations;
    const auto trial=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,projection));
    const auto checked=std::get<FlowInitializations>(AnalyzeFlowInitializations(trial));
    test::Check(!checked.declarations[0]);
    for(const auto& reference:trial.references)if(reference.site==FlowReferenceSite{rhs[1]})test::Check(!checked.Completed({0},reference.point));
    test::Check(initialized.declarations[0].has_value());
    projection.source_scopes.loop_allocations=entry.allocations;
  }
  test::Check(std::holds_alternative<RecoveryFlow>(BuildRecoveryFlow(tree,projection,{flow.allocated_bytes,flow.work})));
  test::Check(std::get<TreeStructureError>(BuildRecoveryFlow(tree,projection,{flow.allocated_bytes-1,flow.work}))==TreeStructureError::kResourceLimit);
  test::Check(std::holds_alternative<FlowInitializations>(AnalyzeFlowInitializations(flow,{initialized.allocated_bytes,initialized.work})));
  test::Check(std::get<TreeStructureError>(AnalyzeFlowInitializations(flow,{initialized.allocated_bytes,initialized.work-1}))==TreeStructureError::kWorkLimit);
  return grammar.work+entry.work+flow.work+initialized.work+live.work;
}
void DeclarationBatches() {
  // Independent loops must use the same input revision, regardless of arena
  // order or application order. Grammar forces every retained expression
  // before every native declarator; omitted roots impose no ordering fence.
  std::uint64_t previous=0;
  for(unsigned count:{1U,200U,201U,400U,800U})for(bool reverse:{false,true}) {
    LoopSyntax loops;BindingInitializers input;
    loops.initializers.resize(count);input.loop_declarations.resize(count);
    input.statements.resize(count*6);input.omitted.resize(count*6);
    std::vector<std::optional<StmtId>> declarations(count*2);
    for(unsigned i=0;i<count;++i) {
      const auto owner=reverse?count-1-i:i,first=static_cast<unsigned>(loops.initializer_roots.size());
      for(unsigned j=0;j<4;++j)loops.initializer_roots.push_back({StmtId{i*6+j},{}});
      loops.initializers[owner]=LoopInitializerSyntax{first,first+4};
      declarations[i*2]=StmtId{i*6+4};declarations[i*2+1]=StmtId{i*6+5};
      input.statements[i*6]=BindingInitializer{SymbolId{i*2},ExprId{i*2},DeclarationKind::kConst};
      input.statements[i*6+3]=BindingInitializer{SymbolId{i*2+1},ExprId{i*2+1},DeclarationKind::kConst};
      input.omitted[i*6+2]=1;
    }
    const auto result=std::get<LoopDeclarations>(PlanLoopDeclarations(loops,input,declarations));
    test::Check(result.starts.size()==count && result.demoted.size()==count && result.declarators.size()==count);
    // Placement owns a whole immutable proposal. Grammar must consume all
    // proposed initializers together, before any individual declaration edit
    // enters commit, without reading partially applied plan state.
    auto undecided=input;for(auto& initializer:undecided.statements)initializer.reset();
    auto candidate=BindingPlanView{undecided};candidate.statements=input.statements;
    const auto proposal=std::get<LoopDeclarations>(PlanLoopDeclarations(loops,candidate,declarations));
    test::Check(proposal.entries.size()==result.entries.size());
    for(unsigned i=0;i<result.entries.size();++i)
      test::Check(proposal.entries[i].statement==result.entries[i].statement && proposal.entries[i].loop==result.entries[i].loop);
    test::Check(result.entries.size()==count*4 && result.environments.size()==count && result.bindings.size()==count);
    for(const auto& environment:result.environments)test::Check(environment.entry.value%6==3);
    for(unsigned i=0;i<count;++i)for(unsigned j=0;j<4;++j) {
      const auto owner=reverse?count-1-i:i;
      const auto found=std::find_if(result.entries.begin(),result.entries.end(),[&](const auto& entry){return entry.statement==StmtId{i*6+j};});
      test::Check(found!=result.entries.end());
      test::Check(found->loop==(j>=2?std::optional{StmtId{owner}}:std::nullopt));
    }
    std::vector<SourceBindingScope> original(count*2,OriginalBindingScope{SourceRegionId{0}});
    std::vector<SourceBindingScope> projected(count*2,ProjectedBindingScope{SourceRegionId{1}});
    std::vector<std::optional<SourcePosition>> occurrences(count*6,SourcePosition{1});
    std::vector<LoopEntryOccurrence> entries(count*6);
    std::vector<std::optional<DeclarationCompletion>> completions(count*6);
    for(unsigned i=0;i<count;++i) {
      // A prefix root and its independently stored descendant keep the
      // enclosing source region; the native suffix stays in its loop region.
      for(unsigned j=0;j<4;++j)entries[i*6+j]={StmtId{i*6+j},SourcePosition{0}};
      entries[i*6+4]={StmtId{i*6},SourcePosition{0}};
      entries[i*6+5]={StmtId{i*6+3},SourcePosition{0}};
      completions[i*6]=DeclarationCompletion{SymbolId{i*2},{},DeclarationKind::kLet};
    }
    const SourceScopeProjection scopes{{},occurrences,projected};
    const auto adapted=std::get<LoopEntryProjection>(ProjectLoopEntryFlow(result,input.statements,completions,original,scopes,entries));
    for(unsigned i=0;i<count;++i) {
      test::Check(!adapted.allocations[i*2]);
      test::Check(adapted.allocations[i*2+1].has_value() && adapted.allocations[i*2+1]->entry==StmtId{i*6+3});
      test::Check(!adapted.initializers[i*6]);
      test::Check(adapted.initializers[i*6+3].has_value());
      test::Check(std::holds_alternative<OriginalBindingScope>(adapted.bindings[i*2]));
      test::Check(std::holds_alternative<ProjectedBindingScope>(adapted.bindings[i*2+1]));
      test::Check(adapted.completions[i*6]->kind==DeclarationCompletionKind::kAssignUndefined);
      test::Check(adapted.occurrences[i*6]==SourcePosition{0});
      test::Check(adapted.occurrences[i*6+4]==SourcePosition{0});
      test::Check(adapted.occurrences[i*6+3]==SourcePosition{1});
      test::Check(adapted.occurrences[i*6+5]==SourcePosition{1});
    }
    test::Check(std::holds_alternative<LoopEntryProjection>(ProjectLoopEntryFlow(result,input.statements,completions,original,scopes,entries,{adapted.allocated_bytes,adapted.work})));
    test::Check(std::get<TreeStructureError>(ProjectLoopEntryFlow(result,input.statements,completions,original,scopes,entries,{adapted.allocated_bytes-1,adapted.work}))==TreeStructureError::kResourceLimit);
    test::Check(std::get<TreeStructureError>(ProjectLoopEntryFlow(result,input.statements,completions,original,scopes,entries,{adapted.allocated_bytes,adapted.work-1}))==TreeStructureError::kWorkLimit);
    // A trial must plan against its own omission delta. Removing its only
    // retained declarator leaves an expression entry, never a lexical suffix
    // inferred from another revision's declaration metadata.
    auto trial_omitted=input.omitted;
    for(unsigned i=0;i<count;++i)trial_omitted[i*6+3]=1;
    auto candidate_trial=BindingPlanView{input};candidate_trial.omitted=trial_omitted;
    const auto trial=std::get<LoopDeclarations>(PlanLoopDeclarations(loops,candidate_trial,declarations));
    for(const auto& entry:trial.entries)test::Check(!entry.loop);
    test::Check(trial.environments.empty() && trial.bindings.empty());
    const auto trial_projection=std::get<LoopEntryProjection>(ProjectLoopEntryFlow(trial,input.statements,completions,original,scopes,entries));
    for(unsigned i=0;i<count;++i) {
      test::Check(!trial_projection.initializers[i*6+3] && !trial_projection.allocations[i*2+1]);
      test::Check(trial_projection.occurrences[i*6+5]==SourcePosition{0});
    }
    // Missing canonical occurrence precision stays missing. It cannot fall
    // back to the prospective loop region after a prefix was outlined.
    auto unknown=entries;unknown[4].enclosing.reset();
    const auto unknown_projection=std::get<LoopEntryProjection>(ProjectLoopEntryFlow(result,input.statements,completions,original,scopes,unknown));
    test::Check(!unknown_projection.occurrences[4]);
    // Planning must not alter declarations or omission facts.
    for(unsigned i=0;i<count;++i) {
      test::Check(!input.loop_declarations[i]);test::Check(input.statements[i*6].has_value());
      test::Check(input.statements[i*6+3]->declaration==DeclarationKind::kConst);
      test::Check(!input.omitted[i*6+4] && !input.omitted[i*6+5]);
    }
    auto applied=input;
    // Apply categories in reverse order to ensure the delta is self-contained.
    for(auto it=result.declarators.rbegin();it!=result.declarators.rend();++it) {
      applied.statements[it->initializer.value]->declaration=DeclarationKind::kLet;
      applied.omitted[it->declaration.value]=1;
    }
    for(const auto root:result.demoted)applied.statements[root.value].reset();
    for(const auto& start:result.starts)applied.loop_declarations[start.loop.value]=start.first;
    for(unsigned i=0;i<count;++i) {
      const auto owner=reverse?count-1-i:i;
      test::Check(applied.loop_declarations[owner]==i*4+2);
      test::Check(!applied.statements[i*6] && !applied.omitted[i*6+4]);
      test::Check(applied.statements[i*6+3]->declaration==DeclarationKind::kLet && applied.omitted[i*6+5]);
    }
    const auto again=std::get<LoopDeclarations>(PlanLoopDeclarations(loops,applied,declarations));
    test::Check(again.starts.empty() && again.demoted.empty() && again.declarators.empty());
    test::Check(again.entries.size()==result.entries.size() && again.environments.size()==result.environments.size() && again.bindings.size()==result.bindings.size());
    for(unsigned i=0;i<again.bindings.size();++i)test::Check(again.bindings[i].loop==result.bindings[i].loop && again.bindings[i].binding==result.bindings[i].binding);
    for(unsigned i=0;i<again.environments.size();++i)test::Check(again.environments[i].loop==result.environments[i].loop && again.environments[i].entry==result.environments[i].entry);
    for(unsigned i=0;i<result.entries.size();++i)
      test::Check(again.entries[i].statement==result.entries[i].statement && again.entries[i].loop==result.entries[i].loop);
    // Removing the final binding invalidates an earlier grammar suffix. The
    // planner explicitly clears it instead of retaining a stale declarator.
    auto without=applied;
    for(unsigned i=0;i<count;++i)without.statements[i*6+3].reset();
    const auto cleared=std::get<LoopDeclarations>(PlanLoopDeclarations(loops,without,declarations));
    test::Check(cleared.starts.size()==count);
    for(const auto& start:cleared.starts)test::Check(!start.first);
    test::Check(std::holds_alternative<LoopDeclarations>(PlanLoopDeclarations(loops,input,declarations,{result.allocated_bytes,result.work})));
    test::Check(std::get<TreeStructureError>(PlanLoopDeclarations(loops,input,declarations,{result.allocated_bytes-1,result.work}))==TreeStructureError::kResourceLimit);
    test::Check(std::get<TreeStructureError>(PlanLoopDeclarations(loops,input,declarations,{result.allocated_bytes,result.work-1}))==TreeStructureError::kWorkLimit);
    if(!reverse){if(count>=400)test::Check(result.work+adapted.work<previous*3);previous=result.work+adapted.work;}
  }
}

}
int main(int argc, char** argv) {
  for(bool reverse:{false,true})EntryScopeReads(reverse);
  DeclarationBatches();
  for(bool future:{false,true})for(bool split:{false,true}) {
    std::uint64_t previous=0;
    for(unsigned count:{2U,200U,201U,400U,800U})for(bool reverse:{false,true}) {
      const auto work=NativeEntryOrder(count,reverse,future,split);
      if(!reverse){if(count>=400)test::Check(work<previous*3);previous=work;}
    }
  }
  if(argc==2 && std::string_view(argv[1])=="--entry-projection")return 0;
  for(bool reverse:{false,true})for(bool split:{false,true})for(bool coupled:{false,true})
    CoalescedLoopEntry(reverse,split,coupled,argc>1);
  std::array<std::uint64_t, 3> small{}, large{};
  for (unsigned form = 0; form < 13; ++form) for (unsigned count : {0U, 1U, 200U, 201U, 400U, 800U}) for (bool reverse : {false, true}) {
    Fixture fixture(form, count, reverse); const auto planned = PlanLoopSyntax(fixture.tree);
    test::Check(std::holds_alternative<LoopSyntax>(planned)); const auto& plan = std::get<LoopSyntax>(planned);
    const bool native = form < 5 || form == 8 || form == 11 || form == 12; test::Check(bool(plan.initializers[fixture.loop.value]) == native);
    if (fixture.outside) test::Check(!plan.initializer_owners[fixture.outside->value]);
    if ((form < 2 || form == 12) && !reverse) {
      const auto sample = form == 12 ? 2 : form;
      if (count == 400) small[sample] = plan.work; if (count == 800) large[sample] = plan.work;
    }
    test::Check(std::get<TreeStructureError>(PlanLoopSyntax(fixture.tree, {0})) == TreeStructureError::kResourceLimit);
    std::ostringstream source; const auto printed = PrintFunctionTree(fixture.tree, source); test::Check(std::holds_alternative<PrintedFunction>(printed));
    const auto code = source.str(); const auto& ranges = std::get<PrintedFunction>(printed);
    for (const auto& range : ranges.expressions) test::Check(range.begin < range.end && range.end <= code.size());
    for (const auto& range : ranges.statements) test::Check(range.begin <= range.end && range.end <= code.size());
    for (const auto anchor : ranges.anchors) test::Check(anchor > 0 && anchor <= code.size());
    if (argc > 1) std::cout << nlohmann::json{{"source", code}, {"form", form}, {"count", count}, {"native", native}} << '\n';
  }
  for (unsigned i = 0; i < small.size(); ++i) test::Check(large[i] < small[i] * 3);
  for (unsigned form = 0; form < 10; ++form) {
    std::uint64_t small = 0, large = 0;
    for (unsigned count : {0U,1U,200U,201U,400U,800U}) for (bool reverse : {false,true}) {
      const auto work = Native(form, count, reverse, argc > 1);
      if (count == 400 && !reverse) small = work;if (count == 800 && !reverse) large = work;
    }
    test::Check(large < small * 3);
  }
}
