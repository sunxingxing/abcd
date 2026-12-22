// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "readable_statements.h"
#include "statement_projection.h"
#include "brace_plan.h"
#include "original_flow.h"
#include "abcd/source/tree_printer.h"
#include "abcd/source/counting_sink.h"
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <source_location>
using namespace abcd;using namespace abcd::source;
void Check(bool x,std::source_location at=std::source_location::current()){if(!x){std::cerr<<at.line()<<'\n';std::abort();}}
FunctionTree Branch(unsigned count=1){
 FunctionTree t{};t.owner={0};t.callable=CallableKind::kFunction;t.strictness=Strictness::kStrict;
 t.parameter_scope={0};t.body_scope={1};t.body={0};t.origins={EntryOrigin{}};
 t.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}}};
 t.statements.push_back({BlockStmt{{1},0,count},{0}});
 for(unsigned i=0;i<count;++i)t.children.push_back({1+3*i});
 for(unsigned i=0;i<count;++i){
  const auto scope=unsigned(t.scopes.size());t.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});t.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  t.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
  t.statements.push_back({IfStmt{{i},{2+3*i},StmtId{3+3*i}},{0}});
  t.statements.push_back({BlockStmt{{scope},count,0},{0}});t.statements.push_back({BlockStmt{{scope+1},count,0},{0}});
 }return t;
}
struct Inputs {
 BindingInitializers b;NullishSyntax n;LoopSyntax l;
 explicit Inputs(const FunctionTree&t){const auto count=t.statements.size();b.statements.resize(count);b.omitted.resize(count);b.statement_values.resize(count);b.declaration_completions.resize(count);b.declaration_values.resize(count);b.replacements.resize(t.expressions.size());b.evaluations.resize(t.expressions.size(),ExpressionEvaluation::kInert);l.tail_starts.resize(count);l.initializer_owners.resize(count);}
};
ReadableStatements Plan(const FunctionTree&t,const OriginalFlow* original=nullptr){Inputs in(t);return BuildReadableStatements(t,in.b,in.n,in.l,original);}
std::string Print(const FunctionTree&t){std::ostringstream out;auto p=PrintFunctionTree(t,out);if(const auto* e=std::get_if<TreePrintFailure>(&p))std::cerr<<"print "<<unsigned(e->kind)<<" cause "<<e->cause.index()<<" statements "<<t.statements.size()<<"\n";Check(std::holds_alternative<PrintedFunction>(p));CountingSink sink;std::ostream count(&sink);Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(t,count)));Check(sink.Bytes()==out.str().size());for(const auto&span:std::get<PrintedFunction>(p).statements)Check(span.begin<=span.end&&span.end<=out.str().size());return out.str();}
FunctionTree Guard(){auto t=Branch();t.children={{1},{2}};t.scopes.resize(2);t.names={u"x"};t.symbols={{{1},{0},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}}};t.expressions={{SymbolExpr{{0}},{0}},{TreeLiteral{IntegerLiteral{4}},{0}},{AssignmentExpr{SymbolTarget{{0}},{1}},{0}}};t.statements={{BlockStmt{{1},0,2},{0}},{ExpressionStmt{{0}},{0}},{ExpressionStmt{{2}},{0}}};return t;}
OriginalFlow Certificate(){OriginalFlow o;o.operations.resize(2);for(auto& x:o.operations)x.life=analysis::ValueLife::kLive;o.action_region_members={OriginalActionRegionId{0},OriginalActionRegionId{0}};o.action_regions.push_back({{0},{0},{1},{0},SymbolId{0},{},OriginalReadKind::kCapture});return o;}
FunctionTree Switch(){
 auto t=Branch();t.children={{1},{2},{4},{6}};
 t.names={u"cache"};t.symbols={{{1},{0},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,{}}};
 t.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
 t.expressions={{BinaryExpr{analysis::BinaryOperator::kStrictEqual,{1},{2}},{0}},{SymbolExpr{{0}},{0}},{TreeLiteral{IntegerLiteral{1}},{0}},{TreeLiteral{IntegerLiteral{7}},{0}}};
 t.statements={{BlockStmt{{1},0,2},{0}},{DeclarationStmt{{0},ExprId{3}},{0}},
 {SwitchStmt{{3},LabelId{0}},{0}},{BlockStmt{{2},2,1},{0}},
 {SwitchCaseStmt{ExprId{0},{5}},{0}},{BlockStmt{{3},3,1},{0}},{BreakStmt{{2},LabelId{0}},{0}}};
 t.labels={{2}};return t;
}
FunctionTree NativeLoopTail() {
  auto tree = Branch();
  tree.scopes[2] = {ScopeKind::kBlock, ScopeId{1}};
  tree.scopes[3] = {ScopeKind::kBlock, ScopeId{2}};
  tree.children = {{1}, {3}, {5}};
  tree.statements = {{BlockStmt{{1}, 0, 1}, {0}},
      {ForOfStmt{{0}, {0}, {2}, ForOfBinding::kAssignment, LabelId{0}}, {0}},
      {BlockStmt{{2}, 1, 1}, {0}}, {LoopStmt{{4}, {}}, {0}},
      {BlockStmt{{3}, 2, 1}, {0}}, {ContinueStmt{{1}, LabelId{0}}, {0}}};
  tree.labels = {{1}};
  return tree;
}
// A loop placed after its arms in the statement table must still
// supply their completion before either arm is classified.
void CheckProjectedCompletionSite() {
  for (auto count : {1U, 3U}) {
    auto t = Branch(count);
    const auto jump = static_cast<std::uint32_t>(t.statements.size());
    const StmtId loop{jump + 2}, body{jump + 3};
    t.children[0] = loop;
    t.children.insert(t.children.end(), {StmtId{jump}, StmtId{1}, StmtId{jump + 1}});
    auto& arm = std::get<BlockStmt>(t.statements[3].statement);
    arm.first_child = count;
    arm.child_count = 1;
    const ScopeId scope{static_cast<std::uint32_t>(t.scopes.size())};
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    t.scopes[2].parent = scope;
    t.scopes[3].parent = scope;
    t.statements.push_back({ContinueStmt{loop,{}},{0}});
    t.statements.push_back({ExpressionStmt{{0}},{0}});
    t.statements.push_back({LoopStmt{body,{}},{0}});
    t.statements.push_back({BlockStmt{scope,count+1,2},{0}});
    // An emitted operation after the decision is a real successor.
    Check(!Plan(t).statements[jump].omit_continue);
    Inputs in(t);
    const auto operation = t.statements[jump+1].statement;
    t.statements[jump+1].statement = ContinueStmt{loop,{}};
    const auto latch = Plan(t);
    Check(latch.statements[jump+1].omit_continue && latch.statements[jump].omit_continue);
    t.statements[jump+1].statement = ContinueStmt{StmtId{0},{}};
    Check(!Plan(t).statements[jump].omit_continue);
    t.statements[jump+1].statement = operation;
    in.b.omitted[jump+1] = true;
    const auto plan = [&] { return BuildReadableStatements(t,in.b,in.n,in.l,nullptr); };
    const auto folded = plan();
    Check(folded.statements[jump].omit_continue);
    Check(folded.statements[1].branch == ReadableBranch::kDropElse);
    in.b.frame_resets_before.push_back({jump+1});
    Check(!plan().statements[jump].omit_continue);
    in.b.frame_resets_before.clear();
    in.b.statement_values[jump+1] = ExprId{0};
    Check(!plan().statements[jump].omit_continue);
    in.b.statement_values[jump+1].reset();
    std::get<ContinueStmt>(t.statements[jump].statement).target = StmtId{0};
    Check(!plan().statements[jump].omit_continue);
    t.statements[jump].statement = BreakStmt{body,LabelId{0}};
    std::get<BlockStmt>(t.statements[body.value].statement).label = LabelId{0};
    t.labels = {body};
    Check(plan().statements[jump].omit_break);
    in.b.omitted[jump+1] = false;
    Check(!plan().statements[jump].omit_break);
  }
}
void CheckNativeLoopTail() {
  OriginalFlow original;
  original.iterations.Emplace();
  const auto tail = NativeLoopTail();
  Check(!Plan(tail, &original).statements[5].plain_break);
  original.iterations->retained_returns.push_back({});
  const auto narrowed = Plan(tail, &original);
  Check(narrowed.statements[5].plain_break && narrowed.statements[1].omit_label);
  Check(!Plan(tail).statements[5].plain_break);
  {
    auto shared_label = tail;
    shared_label.statements.push_back({BreakStmt{{1}, LabelId{0}}, {0}});
    std::get<BlockStmt>(shared_label.statements[4].statement).child_count = 2;
    shared_label.children.push_back(StmtId{6});
    const auto surviving = Plan(shared_label, &original);
    Check(surviving.statements[5].plain_break && !surviving.statements[1].omit_label);
  }
  {
    auto following = tail;
    auto& block = std::get<BlockStmt>(following.statements[2].statement);
    block.first_child = following.children.size();
    block.child_count = 2;
    following.children.insert(following.children.end(), {{3}, {6}});
    following.statements.push_back({DebuggerStmt{}, {0}});
    Check(!Plan(following, &original).statements[5].plain_break);
  }
  const StmtId nested_body{7};
  for (const TreeStatement& intervening : {TreeStatement{LoopStmt{nested_body, {}}},
           TreeStatement{ForOfStmt{{0}, {0}, nested_body}}, TreeStatement{SwitchStmt{nested_body, {}}}}) {
    auto nested = tail;
    nested.children[2] = StmtId{6};
    nested.children.push_back(StmtId{5});
    nested.scopes.push_back({ScopeKind::kBlock, ScopeId{3}});
    nested.statements.push_back({intervening, {0}});
    nested.statements.push_back({BlockStmt{{4}, 3, 1}, {0}});
    Check(!Plan(nested, &original).statements[5].plain_break);
  }
  {
    auto caught = tail;
    caught.children[1] = StmtId{6};
    caught.children.push_back(StmtId{3});
    caught.scopes.push_back({ScopeKind::kBlock, ScopeId{2}});
    caught.scopes.push_back({ScopeKind::kBlock, ScopeId{2}});
    caught.statements.push_back({TryStmt{{7}, CatchClause{{0}, {8}}, {}}, {0}});
    caught.statements.push_back({BlockStmt{{4}, 3, 1}, {0}});
    caught.statements.push_back({BlockStmt{{5}, 4, 0}, {0}});
    Check(Plan(caught, &original).statements[5].plain_break);
    caught.statements[6].statement = TryStmt{{7}, {}, StmtId{8}};
    Check(!Plan(caught, &original).statements[5].plain_break);
  }
}
// The deepest alternate begins as a single decision, then expands to
// a guard and a continuing list. All outer else-if links depend on it.
void CheckGuardPropagation() {
  auto tree = Branch(0);
  tree.statements[0].statement = BlockStmt{{1},0,1};
  tree.children = {{1}};
  constexpr unsigned length = 4;
  for (unsigned i = 0; i < length; ++i) {
    const auto id = 1 + 4*i, scope = 2 + 2*i;
    tree.scopes.push_back({ScopeKind::kBlock,ScopeId{scope-1}});
    tree.scopes.push_back({ScopeKind::kBlock,ScopeId{scope-1}});
    tree.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    tree.statements.push_back({IfStmt{{i},{id+1},StmtId{id+3}},{0}});
    tree.statements.push_back({BlockStmt{{scope},1+2*i,1},{0}});
    tree.statements.push_back({ReturnStmt{},{0}});
    tree.statements.push_back({BlockStmt{{scope+1},2+2*i,i+1==length ? 2U : 1U},{0}});
    tree.children.push_back({id+2});
    tree.children.push_back({id+4});
  }
  tree.children.push_back({18});
  tree.children.push_back({20});
  tree.children.push_back({22});
  tree.scopes.push_back({ScopeKind::kBlock,ScopeId{9}});
  tree.scopes.push_back({ScopeKind::kBlock,ScopeId{10}});
  tree.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
  tree.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
  tree.statements.push_back({DebuggerStmt{},{0}});
  tree.statements.push_back({IfStmt{{4},{19},{}},{0}});
  tree.statements.push_back({BlockStmt{{10},10,1},{0}});
  tree.statements.push_back({IfStmt{{5},{21},{}},{0}});
  tree.statements.push_back({BlockStmt{{11},11,1},{0}});
  tree.statements.push_back({DebuggerStmt{},{0}});
  for (bool reverse : {false,true}) {
    auto sequence = tree;
    if (reverse) {
      auto& branch = std::get<IfStmt>(sequence.statements[5].statement);
      std::swap(branch.consequent,*branch.alternate);
    }
    const auto plan = Plan(sequence);
    for (unsigned i = 0; i < length; ++i)
      Check(plan.statements[1+4*i].branch ==
          (reverse && i == 1 ? ReadableBranch::kEndElse : ReadableBranch::kEndThen));
    Check(Print(sequence).find(" else ") == std::string::npos);
    // One normal predecessor must retain the conditional suffix.
    sequence.statements[7].statement = DebuggerStmt{};
    const auto open = Plan(sequence);
    Check(!RequiresElseBlock(open.statements[5].branch));
    Check(!RequiresElseBlock(open.statements[1].branch));
    Check(Print(sequence).find(" else ") != std::string::npos);
  }
}

void CheckControlSurface() {
  auto tail = Branch(0);
  tail.children = {{1},{16}};
  tail.statements[0].statement = BlockStmt{{1},0,2};
  for (unsigned i=0; i<5; ++i) {
    tail.scopes.push_back({ScopeKind::kBlock,ScopeId{1+i}});
    tail.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    tail.statements.push_back({IfStmt{{i},{2+3*i},{}},{0}});
    tail.statements.push_back({BlockStmt{{2+i},2+2*i,i==4?1U:2U},{0}});
    tail.statements.push_back({DebuggerStmt{},{0}});
    tail.children.push_back({3+3*i});
    if (i<4) tail.children.push_back({4+3*i});
  }
  tail.statements.push_back({ReturnStmt{},{0}});
  Check(Plan(tail).statements[1].branch == ReadableBranch::kFallthroughReturn);
  // Normal completion of an interior case is fallthrough. Only a
  // physical break to this switch can turn it into an early break.
  for (bool final : {false,true}) {
    auto cases = tail;
    cases.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    cases.scopes.push_back({ScopeKind::kBlock,ScopeId{7}});
    cases.scopes[2].parent = ScopeId{8};
    cases.children[0] = StmtId{17};
    cases.statements.push_back({SwitchStmt{{18},{},true},{0}});
    cases.statements.push_back({BlockStmt{{7},11,final ? 1U : 2U},{0}});
    cases.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    cases.statements.push_back({SwitchCaseStmt{ExprId{5},{20}},{0}});
    cases.children.push_back({19});
    cases.statements.push_back({BlockStmt{{8},final ? 12U : 14U,1},{0}});
    if (!final) {
      cases.scopes.push_back({ScopeKind::kBlock,ScopeId{7}});
      cases.children.push_back({21});
      cases.statements.push_back({SwitchCaseStmt{{},{22}},{0}});
      cases.statements.push_back({BlockStmt{{9},13,1},{0}});
      cases.statements.push_back({DebuggerStmt{},{0}});
    }
    if (!final) cases.children.push_back({23});
    cases.children.push_back({1});
    const auto leaves = [&] {
      return Plan(cases).statements[1].branch == ReadableBranch::kLeaveSwitch;
    };
    Check(leaves() == final);
    std::get<BlockStmt>(cases.statements[20].statement).child_count = 2;
    cases.children.push_back({static_cast<unsigned>(cases.statements.size())});
    cases.statements.push_back({BreakStmt{{17},{}},{0}});
    Check(leaves());
    cases.statements.back().statement = DebuggerStmt{};
    Check(!leaves());
  }
  // The continuing side of a terminal split has the same completion
  // as the function tail. Reversing the split must retain that fact.
  for (bool reverse : {false,true}) {
    auto split = tail;
    split.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    split.statements.push_back({BlockStmt{{7},11,1},{0}});
    split.statements.push_back({ReturnStmt{},{0}});
    split.children.push_back({18});
    auto& outer = std::get<IfStmt>(split.statements[1].statement);
    outer.alternate = StmtId{17};
    if (reverse) std::swap(outer.consequent,*outer.alternate);
    const auto selected = Plan(split);
    Check(selected.statements[1].branch ==
          (reverse ? ReadableBranch::kEndThen : ReadableBranch::kEndElse));
    Check(selected.statements[4].branch == ReadableBranch::kFallthroughReturn);
    Check(Print(split).find("if (!true) { return; }") != std::string::npos);
    // A real effect after the split breaks the normal completion edge.
    split.statements[16].statement = DebuggerStmt{};
    Check(Plan(split).statements[4].branch == ReadableBranch::kKeep);
  }
  {
    Inputs inputs(tail);
    const StatementProjection projection(tail,inputs.b,inputs.n,inputs.l);
    const auto braces = BuildBracePlan(projection);
    const auto readable = BuildReadableStatements(projection,nullptr);
    Check(VerifyBracePlan(tail,inputs.b,inputs.n,inputs.l,braces));
    Check(VerifyReadableStatements(tail,inputs.b,inputs.n,inputs.l,nullptr,readable));
  }
  const auto guarded_tail = Print(tail);
  Check(guarded_tail.find("if (!true) { return; }") != std::string::npos);
  Check(guarded_tail.find("\n\n") == std::string::npos);
  tail.statements[16].statement = DebuggerStmt{};
  Check(Plan(tail).statements[1].branch == ReadableBranch::kKeep);
  tail.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  tail.scopes[2].parent = ScopeId{7};
  tail.children[0] = StmtId{17};
  tail.children.push_back({1});
  tail.statements.push_back({LoopStmt{{18},{}},{0}});
  tail.statements.push_back({BlockStmt{{7},11,1},{0}});
  Check(Plan(tail).statements[1].branch == ReadableBranch::kNextIteration);
  Check(Print(tail).find("if (!true) { continue; }") != std::string::npos);
  {
    // Two early exits share the iteration boundary. Keep the payload
    // flat even when the guards have already been linked as a predicate.
    auto grouped = tail;
    grouped.labels = {{19}};
    grouped.scopes.push_back({ScopeKind::kBlock,ScopeId{7}});
    grouped.scopes[2].parent = ScopeId{8};
    grouped.children[11] = StmtId{19};
    grouped.statements.push_back({BlockStmt{{8},12,3,LabelId{0}},{0}});
    grouped.children.insert(grouped.children.end(),{{20},{23},{1},{22},{25}});
    for (unsigned i=0; i<2; ++i) {
      grouped.scopes.push_back({ScopeKind::kBlock,ScopeId{8}});
      grouped.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
      grouped.statements.push_back({IfStmt{{5+i},{21+3*i},{}},{0}});
      grouped.statements.push_back({BlockStmt{{9+i},15+i,1},{0}});
      grouped.statements.push_back({BreakStmt{{19},LabelId{0}},{0}});
    }
    const auto flat = Plan(grouped);
    for (unsigned edge : {22U,25U})
      Check(flat.statements[edge].branch == ReadableBranch::kContinue);
    // A real sibling effect belongs to both skip paths.
    grouped.children.insert(grouped.children.end(),{{19},{26}});
    grouped.statements[18].statement = BlockStmt{{7},17,2};
    grouped.statements.push_back({DebuggerStmt{},{0}});
    const auto retained = Plan(grouped);
    for (unsigned edge : {22U,25U})
      Check(retained.statements[edge].branch != ReadableBranch::kContinue);
  }
  {
    auto explicit_latch = tail;
    explicit_latch.children.push_back({19});
    explicit_latch.statements.push_back({ContinueStmt{{17},{}},{0}});
    std::get<BlockStmt>(explicit_latch.statements[18].statement).child_count = 2;
    const auto projected = Plan(explicit_latch);
    Check(projected.statements[19].omit_continue);
    Check(projected.statements[1].branch == ReadableBranch::kNextIteration);
    Check(Print(explicit_latch).find("if (!true) { continue; }") != std::string::npos);
    std::get<ContinueStmt>(explicit_latch.statements[19].statement).target = StmtId{0};
    Check(Plan(explicit_latch).statements[1].branch != ReadableBranch::kNextIteration);
  }
  // The update is owned by the for header only when both loop columns
  // describe this exact container. Otherwise it remains a trailing effect.
  tail.children.push_back({19});
  std::get<BlockStmt>(tail.statements[18].statement).child_count = 2;
  tail.statements.push_back({ExpressionStmt{{5}},{0}});
  tail.expressions.push_back({TreeLiteral{IntegerLiteral{1}},{0}});
  Inputs update(tail);
  update.l.conditions.resize(tail.statements.size());
  update.l.transitions.resize(tail.statements.size());
  update.l.conditions[17] = LoopConditionSyntax{0,{},{18}};
  update.l.transitions[17] = LoopTransitionSyntax{{18},1,2};
  const auto next_iteration = [&] {
    return BuildReadableStatements(tail,update.b,update.n,update.l,nullptr)
        .statements[1].branch == ReadableBranch::kNextIteration;
  };
  Check(!next_iteration());
  update.l.tail_starts[18] = 1;
  Check(next_iteration());
  update.l.conditions[17]->header_count = 1;
  Check(!next_iteration());
  auto t = Branch(0);
  t.names = {u"key"};
  t.symbols = {{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kSynthesized,{}}};
  t.parameters = {{{0},{},false}};
  t.children = {{1},{4},{7},{3},{6},{9}};
  std::get<BlockStmt>(t.statements[0].statement).child_count = 3;
  for (unsigned i = 0; i < 3; ++i) {
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    t.expressions.push_back({SymbolExpr{{0}}, {0}});
    t.expressions.push_back({TreeLiteral{IntegerLiteral{int(i)}}, {0}});
    t.expressions.push_back({BinaryExpr{analysis::BinaryOperator::kStrictEqual,{4*i},{4*i+1}}, {0}});
    t.expressions.push_back({TreeLiteral{IntegerLiteral{int(i+1)}}, {0}});
    t.statements.push_back({IfStmt{{4*i+2},{3*i+2},{}},{0}});
    t.statements.push_back({BlockStmt{{2+i},3+i,1}, {0}});
    t.statements.push_back({ReturnStmt{ExprId{4*i+3}}, {0}});
  }
  const auto text = Print(t);
  Check(text.find("switch (key)") != std::string::npos);
  Check(text.find("case 2:") != std::string::npos);
  // An early return may split one dispatch between sibling and
  // nested tests. The final two tests share a single sibling slot.
  {
    auto mixed = t;
    mixed.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    mixed.scopes[4].parent = ScopeId{5};
    std::get<BlockStmt>(mixed.statements[0].statement).child_count = 2;
    std::get<IfStmt>(mixed.statements[4].statement).alternate = StmtId{10};
    mixed.statements.push_back({BlockStmt{{5},2,1},{0}});
    auto code = Print(mixed);
    Check(code.find("switch (key)") != std::string::npos &&
          code.find("case 0:") < code.find("case 1:") &&
          code.find("case 1:") < code.find("case 2:") &&
          code.find("case 2:") != std::string::npos);
    mixed.statements[3].statement = DebuggerStmt{};
    Check(Plan(mixed).statements[1].branch != ReadableBranch::kDispatch);
  }
  // A lexical case is evaluated only after the preceding miss. A TDZ
  // guard must remain live, but cannot reenter and change the selector.
  {
    auto names = t;
    names.names.push_back(u"tag");
    names.symbols.push_back({{1},{1},BindingKind::kLocal,DeclarationKind::kLet,
                             NameEvidence::kSynthesized,{}});
    names.expressions[1].expression = SymbolExpr{{1}};
    Inputs facts(names);
    facts.b.literals.resize(2);
    facts.b.evaluations[1] = ExpressionEvaluation::kRequired;
    const auto selected = [&] {
      return BuildReadableStatements(names,facts.b,facts.n,facts.l,nullptr)
          .statements[1].branch == ReadableBranch::kDispatch;
    };
    Check(selected());
    auto& read = std::get<SymbolExpr>(names.expressions[1].expression);
    read.loading = analysis::ModuleLoading::kLazy;
    Check(!selected());
    read.loading = analysis::ModuleLoading::kOrdinary;
    read.approximate_import = true;
    Check(!selected());
    read.approximate_import = false;
    names.symbols[1].kind = BindingKind::kModule;
    Check(!selected());
    names.symbols[1].kind = BindingKind::kCapture;
    Check(selected());
    facts.b.evaluations[0] = ExpressionEvaluation::kRequired;
    Check(!selected());
  }
  // A trailing action after the last if/else is reachable only from
  // that alternate. Flattening all three tests would run it on a hit
  // in either of the first two arms.
  auto suffix = t;
  std::get<BlockStmt>(suffix.statements[0].statement).child_count = 1;
  suffix.scopes[3].parent = ScopeId{5};
  suffix.scopes[4].parent = ScopeId{6};
  for (unsigned i=0;i<3;++i) {
    suffix.scopes.push_back({ScopeKind::kBlock,ScopeId{i ? 4+i : 1}});
    std::get<IfStmt>(suffix.statements[1+3*i].statement).alternate = StmtId{10+i};
  }
  suffix.children = {{1},{4},{7},{13},{3},{6},{9}};
  for (unsigned i=0;i<3;++i)
    std::get<BlockStmt>(suffix.statements[2+3*i].statement).first_child = 4+i;
  suffix.statements.push_back({BlockStmt{{5},1,1},{0}});
  suffix.statements.push_back({BlockStmt{{6},2,2},{0}});
  suffix.statements.push_back({BlockStmt{{7},7,0},{0}});
  suffix.statements.push_back({DebuggerStmt{},{0}});
  Check(Print(suffix).find("switch") == std::string::npos);
  {
    auto projected = suffix;
    projected.statements[13].statement = ExpressionStmt{{0}};
    Inputs evidence(projected);
    evidence.b.literals.resize(1);
    const auto selected = [&] {
      return BuildReadableStatements(projected,evidence.b,evidence.n,evidence.l,nullptr)
          .statements[1].branch == ReadableBranch::kDispatch;
    };
    // An ignored parameter read is a source boundary. A real suffix
    // or a loop-owned operation cannot be folded into the dispatch.
    Check(selected());
    projected.statements[13].statement = ExpressionStmt{{3}};
    Check(!selected());
    evidence.b.omitted[13] = true;
    Check(selected());
    evidence.l.initializer_owners[13] = StmtId{1};
    Check(!selected());
  }
  // Miss branches can be the consequent. Keep all six arm identities,
  // including a default that is reached only after the third miss.
  auto reversed = suffix;
  std::get<BlockStmt>(reversed.statements[11].statement).child_count = 1;
  std::get<BlockStmt>(reversed.statements[12].statement) = BlockStmt{{7},3,1};
  for (unsigned i=0;i<3;++i) {
    auto& test = std::get<IfStmt>(reversed.statements[1+3*i].statement);
    std::swap(test.consequent,*test.alternate);
    if (i==1) {
      std::get<BinaryExpr>(reversed.expressions[test.condition.value].expression).operation =
          analysis::BinaryOperator::kStrictNotEqual;
    } else {
      reversed.expressions.push_back({UnaryExpr{TreeUnary::kNot,test.condition},{0}});
      test.condition = ExprId{static_cast<unsigned>(reversed.expressions.size()-1)};
    }
  }
  const auto oriented = Print(reversed);
  Check(oriented.find("switch (key)") != std::string::npos);
  Check(oriented.find("case 0:") < oriented.find("return 1;"));
  Check(oriented.find("return 1;") < oriented.find("case 1:"));
  Check(oriented.find("case 2:") < oriented.find("return 3;"));
  Check(oriented.find("return 3;") < oriented.find("default:"));
  Check(oriented.find("default:") < oriented.find("debugger;"));
  {
    // On a miss of both keys the consequent owns the remaining dispatch.
    // The negated first comparison and reversed second one share a body.
    auto multiple = reversed;
    auto& first = std::get<IfStmt>(multiple.statements[1].statement);
    const auto base = static_cast<std::uint32_t>(multiple.expressions.size());
    multiple.expressions.insert(multiple.expressions.end(), {
        {SymbolExpr{{0}}, {0}}, {TreeLiteral{IntegerLiteral{17}}, {0}},
        {BinaryExpr{analysis::BinaryOperator::kStrictNotEqual,{base+1},{base}}, {0}},
        {LogicalExpr{TreeLogical::kAnd,first.condition,{base+2}}, {0}}});
    first.condition = ExprId{base+3};
    const auto code = Print(multiple);
    Check(code.find("switch (key)") != std::string::npos);
    Check(code.find("case 0:") < code.find("case 17:") &&
          code.find("case 17:") < code.find("return 1;") &&
          code.find("return 1;") < code.find("case 1:") &&
          code.find("default:") < code.find("debugger;"));
    auto& other = std::get<BinaryExpr>(multiple.expressions[base+2].expression);
    other.operation = analysis::BinaryOperator::kStrictEqual;
    Check(Print(multiple).find("switch") == std::string::npos);
    other.operation = analysis::BinaryOperator::kNotEqual;
    Check(Print(multiple).find("switch") == std::string::npos);
  }
  std::get<BinaryExpr>(reversed.expressions[6].expression).operation =
      analysis::BinaryOperator::kStrictEqual;
  Check(Print(reversed).find("switch") == std::string::npos);

  auto generator = t;
  generator.callable = CallableKind::kGenerator;
  generator.generator_invocation_end.emplace();
  Inputs native(generator);
  native.b.literals.resize(1);
  const auto generator_switch = [&] {
    return BuildReadableStatements(generator,native.b,native.n,native.l,nullptr)
        .statements[1].branch == ReadableBranch::kDispatch;
  };
  Check(generator_switch());
  native.b.frame_markers.push_back({2});
  Check(!generator_switch());
  native.b.frame_markers.clear();
  generator.callable = t.callable;
  Check(!generator_switch());
  auto members = t;
  members.names.push_back(u"option");
  members.expressions.push_back({SymbolExpr{{0}},{0}});
  members.expressions[1].expression = MemberExpr{{12}, NameId{1}};
  members.expressions.push_back({TreeLiteral{IntegerLiteral{1}},{0}});
  members.expressions.push_back({MemberExpr{{12},NameId{1}},{0}});
  auto evidence = Inputs(members);
  evidence.b.literals.resize(1);
  evidence.b.scope_uses.resize(1);
  const auto dispatch = [&]{
    return BuildReadableStatements(members,evidence.b,evidence.n,evidence.l,nullptr)
        .statements[1].branch == ReadableBranch::kDispatch;
  };
  Check(!dispatch());
  evidence.b.scope_uses[0].closed_storage = true;
  Check(dispatch());
  evidence.b.scope_uses[0].writes = BindingScopeUse::Writes::kOne;
  Check(!dispatch());
  evidence.b.scope_uses[0].writes = BindingScopeUse::Writes::kNone;
  auto& comparison = std::get<BinaryExpr>(members.expressions[2].expression);
  std::swap(comparison.left,comparison.right);
  Check(dispatch());
  Check(BuildReadableStatements(members,evidence.b,evidence.n,evidence.l,nullptr)
        .statements[1].selector_on_right);
  evidence.b.scope_uses[0].closed_storage = false;
  Check(!dispatch());
  evidence.b.scope_uses[0].closed_storage = true;
  std::swap(comparison.left,comparison.right);
  auto& member = std::get<MemberExpr>(members.expressions[1].expression);
  member.key = ComputedKey{{13}};
  Check(dispatch());
  members.expressions[13].expression = SymbolExpr{{0}};
  Check(!dispatch());
  member.key = NameId{1};
  members.expressions[12].expression = CallExpr{{13},{0,0},CallReference::kValue};
  members.expressions[13].expression = GlobalNameExpr{{1}};
  Check(dispatch());
  std::get<CallExpr>(members.expressions[12].expression).arguments.count = 1;
  Check(!dispatch());
  // Forwarded case expressions retain their original print sites. A
  // forwarded selector or an argument-bearing factory is not covered.
  members.expressions[1].expression = SymbolExpr{{0}};
  // A projected name stays at its original case site. It is not a
  // constant and cannot license caching a selector visible to a getter.
  evidence.b.replacements[1] = ExprId{12};
  members.expressions[12].expression = SymbolExpr{{0}};
  Check(dispatch());
  evidence.b.scope_uses[0].closed_storage = false;
  Check(!dispatch());
  evidence.b.replacements[1] = ExprId{5};
  Check(dispatch());
  evidence.b.scope_uses[0].closed_storage = true;
  members.expressions[12].expression = CallExpr{{13},{0,0},CallReference::kValue};
  std::get<CallExpr>(members.expressions[12].expression).arguments.count = 1;
  evidence.b.replacements[1] = ExprId{14};
  Check(!dispatch());
  std::get<CallExpr>(members.expressions[12].expression).arguments.count = 0;
  Check(dispatch());
  evidence.b.replacements[0] = ExprId{14};
  Check(!dispatch());
  evidence.b.replacements[0] = std::nullopt;
  evidence.b.scope_uses[0].closed_storage = false;
  Check(!dispatch());
  auto grouped = t;
  grouped.expressions.insert(grouped.expressions.end(),{
      {SymbolExpr{{0}}, {0}}, {TreeLiteral{IntegerLiteral{17}}, {0}},
      {BinaryExpr{analysis::BinaryOperator::kStrictEqual,{12},{13}},{0}},
      {LogicalExpr{TreeLogical::kOr,{2},{14}},{0}}});
  std::get<IfStmt>(grouped.statements[1].statement).condition = ExprId{15};
  const auto cases = Print(grouped);
  Check(cases.find("switch (key)") != std::string::npos);
  Check(cases.find("case 0:") < cases.find("case 17:"));
  Check(cases.find("case 17:") < cases.find("case 1:"));
  std::get<LogicalExpr>(grouped.expressions[15].expression).operation = TreeLogical::kAnd;
  Check(Print(grouped).find("switch") == std::string::npos);
  std::get<LogicalExpr>(grouped.expressions[15].expression).operation = TreeLogical::kOr;
  std::get<BinaryExpr>(grouped.expressions[14].expression).operation = analysis::BinaryOperator::kEqual;
  Check(Print(grouped).find("switch") == std::string::npos);
  std::get<BinaryExpr>(t.expressions[6].expression).operation = analysis::BinaryOperator::kEqual;
  Check(Print(t).find("switch") == std::string::npos);
  auto guard = Branch(0);
  guard.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  guard.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  guard.labels = {{1}};
  guard.children = {{1},{2},{5},{4}};
  guard.expressions = {{TreeLiteral{BooleanLiteral{false}},{0}},{TreeLiteral{IntegerLiteral{1}},{0}}};
  guard.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,2,LabelId{0}},{0}},
      {IfStmt{{0},{3},{}},{0}}, {BlockStmt{{3},3,1},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}, {ReturnStmt{ExprId{1}},{0}}};
  const auto folded = Print(guard);
  Check(folded.find("exit") == std::string::npos && folded.find("if (!false)") != std::string::npos);
  guard.expressions.pop_back();
  guard.statements[5].statement = BreakStmt{{1},LabelId{0}};
  Check(Print(guard).find("break") == std::string::npos);
}
void CheckLoopSelector() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U,3U,5U,2U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.names = {u"hit",u"miss"};
  t.symbols = {{{1},{0},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,{}},
               {{0},{1},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kSynthesized,{}}};
  t.parameters.push_back({{1},{}});
  t.labels = {{4}};
  t.children = {{1},{2}, {4},{14},{17}, {5},{13}, {7}, {9},{12}, {11},{18}, {16}};
  t.expressions = {{SymbolExpr{{1}},{0}}, {SymbolExpr{{1}},{0}},
      {TreeLiteral{BooleanLiteral{false}},{0}}, {AssignmentExpr{SymbolTarget{{0}},{2}},{0}},
      {TreeLiteral{BooleanLiteral{true}},{0}}, {AssignmentExpr{SymbolTarget{{0}},{4}},{0}},
      {SymbolExpr{{0}},{0}}, {SymbolExpr{{1}},{0}}, {CallExpr{{7},{0,0},CallReference::kValue},{0}}};
  t.statements = {{BlockStmt{{1},0,2},{0}}, {DeclarationStmt{{0},{}},{0}},
      {LoopStmt{{3},{}},{0}}, {BlockStmt{{2},2,3},{0}}, {BlockStmt{{3},5,2,LabelId{0}},{0}},
      {IfStmt{{0},{6},StmtId{8}},{0}}, {BlockStmt{{4},7,1},{0}}, {DebuggerStmt{},{0}},
      {BlockStmt{{5},8,2},{0}}, {IfStmt{{1},{10},{}},{0}}, {BlockStmt{{6},10,2},{0}},
      {ExpressionStmt{{3}},{0}}, {DebuggerStmt{},{0}}, {ExpressionStmt{{5}},{0}},
      {IfStmt{{6},{15},{}},{0}}, {BlockStmt{{7},12,1},{0}}, {ContinueStmt{{2},{}},{0}},
      {ExpressionStmt{{8}},{0}}, {BreakStmt{{4},LabelId{0}},{0}}};
  Inputs input(t);
  input.b.scope_uses.resize(2);
  auto& use = input.b.scope_uses[0];
  use.private_temporary = use.closed_storage = use.declaration_before_first = true;
  use.first = StmtId{11};
  use.last = StmtId{14};
  use.declaration = StmtId{1};
  use.references = 3;
  use.writes = BindingScopeUse::Writes::kMultiple;
  const auto plan = [&] { return BuildReadableStatements(t,input.b,input.n,input.l,nullptr); };
  const auto selected = plan();
  // A relocated edge reaches the second store. Both the continue and
  // the call must follow the value of that store, even through Boolean
  // coercion and an inverted guard around the advance.
  auto moved = t;
  moved.symbols[0].temporary = TemporaryReason::kPhiJoin;
  moved.scopes.resize(2);
  for (unsigned parent : {1U,2U,2U,3U,4U,5U,7U,7U,9U})
    moved.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  moved.labels = {{4},{5},{8},{14},{17}};
  moved.children = {{1},{2}, {4},{5},{6},{7}, {8},{9}, {10},{11}, {14},{15},{16},
                    {13}, {17},{18},{19}, {22},{25},{26}, {21}, {24}};
  moved.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
  moved.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
  moved.expressions.push_back({ConditionalExpr{{6},{9},{10}},{0}});
  moved.expressions.push_back({UnaryExpr{TreeUnary::kNot,{11}},{0}});
  moved.expressions.push_back({UnaryExpr{TreeUnary::kNot,{12}},{0}});
  moved.statements = {{BlockStmt{{1},0,2},{0}}, {DeclarationStmt{{0},{}},{0}},
      {LoopStmt{{3},{}},{0}}, {BlockStmt{{2},2,4},{0}},
      {BlockStmt{{3},6,2,LabelId{0}},{0}}, {BlockStmt{{4},8,2,LabelId{1}},{0}},
      {ExpressionStmt{{8}},{0}}, {ContinueStmt{{2},{}},{0}},
      {BlockStmt{{5},10,3,LabelId{2}},{0}}, {ExpressionStmt{{3}},{0}},
      {IfStmt{{13},{12},{}},{0}}, {ContinueStmt{{2},{}},{0}}, {BlockStmt{{6},13,1},{0}},
      {BreakStmt{{5},LabelId{1}},{0}}, {BlockStmt{{7},14,3,LabelId{3}},{0}},
      {ExpressionStmt{{5}},{0}}, {BreakStmt{{4},LabelId{0}},{0}},
      {BlockStmt{{9},17,3,LabelId{4}},{0}}, {IfStmt{{1},{20},{}},{0}},
      {DebuggerStmt{},{0}}, {BlockStmt{{8},20,1},{0}}, {BreakStmt{{8},LabelId{2}},{0}},
      {IfStmt{{0},{23},{}},{0}}, {BlockStmt{{10},21,1},{0}}, {BreakStmt{{17},LabelId{4}},{0}},
      {DebuggerStmt{},{0}}, {BreakStmt{{14},LabelId{3}},{0}}};
  const auto recovered = Print(moved);
  const auto invoke = recovered.find("miss();");
  Check(invoke != std::string::npos && recovered.find("miss();",invoke+1)==std::string::npos);
  Check(recovered.find("continue;",invoke)!=std::string::npos &&
        recovered.find("break exit")==std::string::npos && recovered.find("let hit")==std::string::npos);
  std::swap(moved.expressions[2],moved.expressions[4]);
  const auto flipped = Print(moved);
  Check(flipped.find("continue;") < flipped.find("miss();") &&
        flipped.find("miss();") != std::string::npos && flipped.find("let hit")==std::string::npos);
  // The input tree retains an explicit back edge and an elided
  // producer. Neither is present in the rendered statement sequence.
  auto loop = t;
  loop.statements.push_back({ContinueStmt{{2},{}},{0}});
  loop.symbols[0].temporary = TemporaryReason::kPhiJoin;
  loop.origins.emplace_back(RegionOrigin{{0},{}});
  loop.statements[4].origin = {1};
  auto insert_in_body = [&](unsigned position, StmtId child) {
    auto& body = std::get<BlockStmt>(loop.statements[3].statement);
    loop.children.insert(loop.children.begin()+body.first_child+position,child);
    ++body.child_count;
    for (auto& row : loop.statements)
      if (auto* block = std::get_if<BlockStmt>(&row.statement);
          block && block->first_child > body.first_child) ++block->first_child;
  };
  insert_in_body(3,StmtId{19});
  const auto source = Print(loop);
  const auto call = source.find("miss();");
  Check(call != std::string::npos && source.find("miss();",call+1)==std::string::npos);
  Check(source.find("continue;",call)!=std::string::npos &&
        source.find("break exit")==std::string::npos && source.find("let hit")==std::string::npos);
  auto wrapped = loop;
  wrapped.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  wrapped.scopes[2] = {ScopeKind::kBlock,ScopeId{8}};
  wrapped.statements[2].statement = LoopStmt{{20},{}};
  std::get<BlockStmt>(wrapped.statements[3].statement).child_count = 3;
  wrapped.children.erase(wrapped.children.begin()+5);
  for (auto& row : wrapped.statements)
    if (auto* block = std::get_if<BlockStmt>(&row.statement);
        block && block->first_child > 5) --block->first_child;
  wrapped.statements.push_back({BlockStmt{{8},13,2},{0}});
  wrapped.children.insert(wrapped.children.end(),{StmtId{3},StmtId{19}});
  Inputs outer(wrapped);
  outer.b.scope_uses = input.b.scope_uses;
  const auto wrapper_folds = [&] {
    const auto p = BuildReadableStatements(wrapped,outer.b,outer.n,outer.l,nullptr);
    return p.statements[18].branch == ReadableBranch::kActionContinue;
  };
  Check(wrapper_folds());
  wrapped.statements[19].statement = DebuggerStmt{};
  Check(!wrapper_folds());
  loop.statements.push_back({ExpressionStmt{{9}},{0}});
  loop.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
  insert_in_body(1,StmtId{20});
  Inputs projected(loop);
  projected.b.scope_uses = input.b.scope_uses;
  projected.b.omitted[20] = true;
  const auto folds = [&] {
    const auto p = BuildReadableStatements(loop,projected.b,projected.n,projected.l,nullptr);
    return p.statements[18].branch == ReadableBranch::kActionContinue;
  };
  Check(folds());
  projected.b.omitted[20] = false;
  Check(!folds());
  projected.b.omitted[20] = true;
  loop.statements[19].statement = DebuggerStmt{};
  Check(!folds());
  loop.statements[19].statement = ContinueStmt{{2},{}};
  loop.symbols.push_back(loop.symbols[0]);
  loop.expressions[2].expression = SymbolExpr{{2}};
  projected.b.literals.resize(3);
  projected.b.read_literals.resize(loop.expressions.size());
  projected.b.primitives.push_back(BooleanLiteral{true});
  projected.b.primitives.push_back(BooleanLiteral{false});
  projected.b.literals[2] = PrimitiveId{0};
  Check(!folds());
  projected.b.read_literals[2] = PrimitiveId{1};
  Check(folds());
  auto inverse = t;
  inverse.expressions.push_back({UnaryExpr{TreeUnary::kNot,{6}},{0}});
  std::get<IfStmt>(inverse.statements[14].statement).condition = {9};
  Inputs inverted(inverse);
  inverted.b.scope_uses = input.b.scope_uses;
  const auto inverse_plan = [&] {
    return BuildReadableStatements(inverse,inverted.b,inverted.n,inverted.l,nullptr);
  };
  Check(inverse_plan().statements[18].branch != ReadableBranch::kActionContinue);
  std::swap(inverse.expressions[2],inverse.expressions[4]);
  Check(inverse_plan().statements[18].branch == ReadableBranch::kActionContinue);
  Check(selected.statements[4].omit_label && selected.statements[18].branch == ReadableBranch::kActionContinue);
  Check(selected.continuation[18] == StmtId{17} && selected.statements[17].branch == ReadableBranch::kMoved);
  for (unsigned i : {1U,11U,13U,14U})
    Check(selected.statements[i].branch == ReadableBranch::kConsumedSelector);
  const auto rejected = [&] { Check(plan().statements[18].branch != ReadableBranch::kActionContinue); };
  use.references = 4;
  rejected();
  use.references = 3;
  use.declaration_before_first = false;
  rejected();
  use.declaration_before_first = true;
  use.closed_storage = false;
  rejected();
  use.closed_storage = true;
  t.expressions[2].expression = TreeLiteral{BooleanLiteral{true}};
  rejected();
  t.expressions[2].expression = TreeLiteral{BooleanLiteral{false}};
  t.capture_scope = ScopeId{5};
  rejected();
  t.capture_scope.reset();
  std::swap(t.children[3],t.children[4]);
  rejected();
}

void CheckTerminalContinuations() {
  auto t = Branch(0);
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  t.names = {u"makeError"};
  t.symbols = {{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,
                NameEvidence::kSynthesized,{}}};
  t.parameters.push_back({{0},{}});
  t.labels = {{1}};
  t.children = {{1},{6},{2},{5},{3},{4}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}}, {SymbolExpr{{0}},{0}},
                   {CallExpr{{1},{0,0},CallReference::kValue},{0}}};
  t.statements = {{BlockStmt{{1},0,2},{0}}, {BlockStmt{{2},2,2,LabelId{0}},{0}},
      {IfStmt{{0},{7},{}},{0}}, {DebuggerStmt{},{0}}, {BreakStmt{{1},LabelId{0}},{0}},
      {ReturnStmt{},{0}}, {ThrowStmt{{2}},{0}}, {BlockStmt{{3},4,2},{0}}};
  const auto plan = Plan(t);
  Check(plan.statements[1].omit_label && plan.statements[4].branch == ReadableBranch::kTerminalAtExit);
  Check(plan.continuation[4] == StmtId{6} && plan.statements[6].branch == ReadableBranch::kMoved);
  const auto output = Print(t);
  const auto raised = output.find("throw ");
  Check(output.find("exit") == std::string::npos && output.find("debugger;") < raised);
  Check(raised < output.find("return;") && output.find("return;") != std::string::npos);
  Check(raised == output.rfind("throw ") && output.find("makeError",raised) != std::string::npos);
  {
    auto result = t;
    result.names[0] = u"factory";
    result.statements[6].statement = ReturnStmt{ExprId{2}};
    const auto verify = [&](std::string_view expression) {
      const auto moved = Plan(result);
      Check(moved.statements[1].omit_label &&
            moved.statements[4].branch == ReadableBranch::kTerminalAtExit);
      Check(moved.continuation[4] == StmtId{6} && moved.statements[6].branch == ReadableBranch::kMoved);
      const auto text = Print(result);
      const auto call = text.find(expression);
      Check(text.find("exit") == std::string::npos && text.find("debugger;") < call);
      Check(call < text.find("return;") && text.find("return;") != std::string::npos);
      Check(call == text.rfind(expression));
    };
    verify("return factory()");
    result.expressions[2].expression = ConstructExpr{{1},ArgumentRange{0,0}};
    verify("return new factory(");
    result.statements[5].statement = DebuggerStmt{};
    Check(Plan(result).statements[6].branch != ReadableBranch::kMoved);
    result.statements[5].statement = BreakStmt{{1},LabelId{0}};
    Check(Plan(result).statements[4].branch != ReadableBranch::kTerminalAtExit);
  }
  {
    // Both leaves converge before the call. Keep the call outside the
    // arm scopes, even when one arm becomes empty after removing its jump.
    auto shared = t;
    for (unsigned i=0; i<2; ++i) shared.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    shared.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
    shared.children[5] = {8};
    shared.children.insert(shared.children.end(),{{4},{11},{12}});
    shared.statements.insert(shared.statements.end(),{
        {IfStmt{{3},{9},StmtId{10}},{0}}, {BlockStmt{{4},6,1},{0}},
        {BlockStmt{{5},7,2},{0}}, {DebuggerStmt{},{0}}, {BreakStmt{{1},LabelId{0}},{0}}});
    const auto verify = [&](std::string_view terminal) {
      const auto joined = Plan(shared);
      Check(joined.statements[1].omit_label && joined.statements[4].omit_break &&
            joined.statements[12].omit_break);
      Check(joined.statements[8].branch == ReadableBranch::kJoinedTerminal &&
            joined.continuation[8] == StmtId{6} && joined.statements[6].branch == ReadableBranch::kMoved);
      const auto text = Print(shared);
      const auto call = text.find(terminal);
      Check(text.find("exit") == std::string::npos && text.rfind("debugger;") < call);
      // The inverted guard returns before either effect. The shared
      // call belongs after both effects, on the other path only.
      Check(call != std::string::npos && call == text.rfind(terminal) &&
            text.find("if (!true)") < text.find("return;") &&
            text.find("return;") < text.find("debugger;") &&
            text.find("debugger;") < text.rfind("debugger;"));
    };
    verify("throw makeError(");
    shared.statements[6].statement = ReturnStmt{ExprId{2}};
    verify("return makeError(");
    auto number = shared;
    number.expressions[2].expression = TreeLiteral{IntegerLiteral{42}};
    number.expressions[1].expression = TreeLiteral{BooleanLiteral{false}};
    number.statements[8].statement = IfStmt{{1},{9},StmtId{10}};
    number.expressions.pop_back();
    Check(Plan(number).statements[8].branch == ReadableBranch::kJoinedTerminal);
    const auto numeric = Print(number);
    Check(numeric.find("return 42;") != std::string::npos &&
          numeric.find("return 42;") == numeric.rfind("return 42;"));
    shared.statements[5].statement = DebuggerStmt{};
    Check(Plan(shared).statements[6].branch != ReadableBranch::kMoved);
    shared.statements[5].statement = BreakStmt{{1},LabelId{0}};
    Check(Plan(shared).statements[8].branch != ReadableBranch::kJoinedTerminal);
  }
  {
    auto guards = t;
    guards.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    guards.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
    guards.children = {{1},{6},{3},{2},{8},{5},{4},{10}};
    guards.statements[1].statement = BlockStmt{{2},2,4,LabelId{0}};
    guards.statements[7].statement = BlockStmt{{3},6,1};
    guards.statements.push_back({IfStmt{{3},{9},{}},{0}});
    guards.statements.push_back({BlockStmt{{4},7,1},{0}});
    guards.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
    const auto group = Plan(guards);
    Check(group.statements[1].omit_label && group.statements[2].join_next &&
          group.statements[8].join_previous && group.statements[4].omit_break &&
          group.statements[10].branch == ReadableBranch::kTerminalAtExit);
    const auto text = Print(guards);
    Check(text.find("exit") == std::string::npos && text.find("debugger;") < text.find(" || ") &&
          text.find(" || ") < text.find("throw makeError(") && text.find("throw ") == text.rfind("throw ") &&
          text.find("throw ") < text.find("return;") && text.find("return;") != std::string::npos);
    // A && (B || C) || D. All three hits transfer to the same throwing
    // expression. The statement table is deliberately not in source order.
    auto nested = guards;
    nested.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    nested.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    nested.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
    nested.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    nested.children = {{1},{6},{3},{2},{8},{5},{11},{13},{10},{4},{15}};
    nested.statements[7].statement = BlockStmt{{3},6,2};
    nested.statements[9].statement = BlockStmt{{4},8,1};
    nested.statements.insert(nested.statements.end(),{
        {IfStmt{{4},{12},{}},{0}}, {BlockStmt{{5},9,1},{0}},
        {IfStmt{{5},{14},{}},{0}}, {BlockStmt{{6},10,1},{0}},
        {BreakStmt{{1},LabelId{0}},{0}}});
    const auto terms = Plan(nested);
    Check(terms.statements[1].omit_label && terms.statements[2].branch == ReadableBranch::kTerminalTerm &&
          terms.statements[8].branch == ReadableBranch::kTerminalLeaf &&
          terms.continuation[8] == StmtId{6} && terms.statements[6].branch == ReadableBranch::kMoved);
    const auto combined = Print(nested);
    Check(combined.find("if ((true) && ((false) || (true)) || (false)) {") != std::string::npos &&
          combined.find("exit") == std::string::npos && combined.find("throw makeError(") != std::string::npos &&
          combined.find("throw ") == combined.rfind("throw "));
    std::swap(nested.children[2],nested.children[3]);
    Check(Plan(nested).statements[6].branch != ReadableBranch::kMoved);
    std::swap(nested.children[2],nested.children[3]);
    nested.statements[5].statement = DebuggerStmt{};
    Check(Plan(nested).statements[6].branch != ReadableBranch::kMoved);

    // The second condition cannot be moved across the intervening effect.
    std::swap(guards.children[2],guards.children[3]);
    const auto separate = Plan(guards);
    Check(!separate.statements[2].join_next && separate.statements[6].branch != ReadableBranch::kMoved);
  }
  {
    // The inner jump takes a closed suffix into its own arm. A separate
    // jump still reaches the outer throw in the original lexical scope.
    auto split = t;
    split.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    split.scopes[3].parent = ScopeId{4};
    split.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    split.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
    split.labels.push_back({8});
    split.children = {{1},{6},{8},{13},{14},{2},{9},{5},{3},{4},{11},{12}};
    split.statements[1].statement = BlockStmt{{2},2,3,LabelId{0}};
    split.statements[7].statement = BlockStmt{{3},8,2};
    split.statements.insert(split.statements.end(), {
        {BlockStmt{{4},5,3,LabelId{1}},{0}}, {IfStmt{{3},{10},{}},{0}},
        {BlockStmt{{5},10,2},{0}}, {DebuggerStmt{},{0}}, {BreakStmt{{8},LabelId{1}},{0}},
        {DebuggerStmt{},{0}}, {ReturnStmt{},{0}}});
    const auto moved = Plan(split);
    Check(moved.statements[1].branch == ReadableBranch::kDetached &&
          moved.statements[4].branch == ReadableBranch::kTerminalAtExit &&
          moved.statements[12].branch == ReadableBranch::kRelocate);
    const auto printed = Print(split);
    const auto call = printed.find("throw makeError()");
    Check(printed.find("exit") == std::string::npos && call != std::string::npos &&
          call == printed.rfind("throw makeError()") && call < printed.rfind("debugger;"));
    // An open inserted suffix also reaches the throw. The first arm
    // must not take exclusive ownership of the terminal expression.
    split.statements[14].statement = DebuggerStmt{};
    Check(Plan(split).statements[6].branch != ReadableBranch::kMoved);
  }
  // Normal completion supplies a second path to the same call.
  auto open = t;
  open.statements[5].statement = DebuggerStmt{};
  Check(Plan(open).statements[6].branch != ReadableBranch::kMoved);
  // Throwing before cleanup could change which exception reaches
  // the handler, even when only one break names the outer block.
  auto guarded = t;
  for (unsigned i=0; i<2; ++i) guarded.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
  guarded.children[5] = StmtId{8};
  guarded.children.insert(guarded.children.end(),{{4},{11}});
  guarded.statements.insert(guarded.statements.end(),{
      {TryStmt{{9},{},StmtId{10}},{0}}, {BlockStmt{{4},6,1},{0}},
      {BlockStmt{{5},7,1},{0}}, {DebuggerStmt{},{0}}});
  Check(Plan(guarded).statements[4].branch != ReadableBranch::kTerminalAtExit);
  guarded.statements[6].statement = ReturnStmt{ExprId{2}};
  Check(Plan(guarded).statements[4].branch != ReadableBranch::kTerminalAtExit);
  // A declaration on the insertion path may shadow the callee.
  auto shadow = t;
  shadow.symbols.push_back({{3},{0},BindingKind::kLocal,DeclarationKind::kLet,
                            NameEvidence::kSynthesized,{}});
  shadow.statements[3].statement = DeclarationStmt{{1},{}};
  Check(Plan(shadow).statements[6].branch != ReadableBranch::kMoved);
  shadow.statements[6].statement = ReturnStmt{ExprId{2}};
  Check(Plan(shadow).statements[6].branch != ReadableBranch::kMoved);
  // A named property of this has no free lexical operand.
  shadow.names.push_back(u"payload");
  shadow.expressions[1].expression = ThisExpr{shadow.owner};
  shadow.expressions[2].expression = MemberExpr{{1},NameId{1}};
  Check(Plan(shadow).statements[4].branch == ReadableBranch::kTerminalAtExit);

  // The literal argument does not depend on the intervening declaration.
  // Keep the receiver, its getter and the call together. A local argument
  // or a substituted operand needs its own visibility proof.
  auto invoke = shadow;
  invoke.arguments.push_back({3});
  invoke.expressions.push_back({TreeLiteral{IntegerLiteral{7}},{0}});
  invoke.expressions.push_back({CallExpr{{2},{0,1},CallReference::kMember},{0}});
  invoke.statements[6].statement = ReturnStmt{ExprId{4}};
  Check(Plan(invoke).statements[4].branch == ReadableBranch::kTerminalAtExit);
  Inputs projected_call(invoke);
  projected_call.b.replacements[3] = ExprId{1};
  Check(BuildReadableStatements(invoke,projected_call.b,projected_call.n,projected_call.l,nullptr)
        .statements[4].branch != ReadableBranch::kTerminalAtExit);
  invoke.expressions[3].expression = SymbolExpr{{0}};
  Check(Plan(invoke).statements[4].branch != ReadableBranch::kTerminalAtExit);

  // A sentinel comparison in the parent condition witnesses the
  // exact thrown local, even with an unrelated declaration in scope.
  auto caught = t;
  caught.names = {u"sentinel",u"error",u"scratch"};
  caught.symbols.push_back({{1},{1},BindingKind::kLocal,DeclarationKind::kLet,
                            NameEvidence::kSynthesized,{}});
  caught.symbols.push_back({{2},{2},BindingKind::kLocal,DeclarationKind::kLet,
                            NameEvidence::kSynthesized,{}});
  caught.expressions = {{BinaryExpr{analysis::BinaryOperator::kStrictNotEqual,{1},{3}},{0}},
                        {SymbolExpr{{0}},{0}}, {SymbolExpr{{1}},{0}}, {SymbolExpr{{1}},{0}}};
  caught.children = {{8},{1},{6},{9},{2},{5},{3},{4}};
  caught.statements[0].statement = BlockStmt{{1},0,3};
  caught.statements[1].statement = BlockStmt{{2},3,3,LabelId{0}};
  caught.statements[7].statement = BlockStmt{{3},6,2};
  caught.statements.push_back({DeclarationStmt{{1},{}},{0}});
  caught.statements.push_back({DeclarationStmt{{2},{}},{0}});
  Inputs proof(caught);
  proof.b.literals.resize(3);
  const auto moved = [&] {
    return BuildReadableStatements(caught,proof.b,proof.n,proof.l,nullptr).statements[4].branch ==
        ReadableBranch::kTerminalAtExit;
  };
  Check(moved());
  proof.b.replacements[3] = ExprId{1};
  Check(!moved());
  proof.b.replacements[3].reset();
  caught.expressions[3].expression = SymbolExpr{{2}};
  Check(!moved());

  // A member call has two independent lexical inputs. Both are read
  // at the insertion site, despite the unrelated intervening binding.
  auto pair = caught;
  pair.names.push_back(u"second");
  pair.names.push_back(u"consume");
  pair.symbols.push_back({{1},{3},BindingKind::kLocal,DeclarationKind::kLet,
                          NameEvidence::kSynthesized,{}});
  pair.children = {{8},{10},{1},{6},{9},{2},{5},{3},{11},{14},{4},{13},{16}};
  pair.statements[0].statement = BlockStmt{{1},0,4};
  pair.statements[1].statement = BlockStmt{{2},4,3,LabelId{0}};
  pair.statements[7].statement = BlockStmt{{3},7,4};
  pair.statements.push_back({DeclarationStmt{{3},{}},{0}});
  pair.expressions[3].expression = TreeLiteral{IntegerLiteral{0}};
  for (unsigned i=0; i<2; ++i) {
    pair.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    pair.statements.push_back({IfStmt{{4+i},{12+3*i},{}},{0}});
    pair.statements.push_back({BlockStmt{{4+i},11+i,1},{0}});
    pair.statements.push_back({DebuggerStmt{},{0}});
    pair.expressions.push_back({SymbolExpr{{1+2*i}},{0}});
  }
  pair.expressions.push_back({ThisExpr{pair.owner},{0}});
  pair.expressions.push_back({MemberExpr{{6},NameId{4}},{0}});
  pair.expressions.push_back({SymbolExpr{{3}},{0}});
  pair.arguments = {{2},{8}};
  pair.expressions.push_back({CallExpr{{7},{0,2},CallReference::kMember},{0}});
  pair.statements[6].statement = ReturnStmt{ExprId{9}};
  Inputs view(pair);
  view.b.literals.resize(4);
  const auto selected = [&] {
    return BuildReadableStatements(pair,view.b,view.n,view.l,nullptr).statements[4].branch ==
        ReadableBranch::kTerminalAtExit;
  };
  Check(selected());
  view.b.replacements[5] = ExprId{3};
  Check(!selected());
  view.b.replacements[5].reset();
  view.b.replacements[8] = ExprId{3};
  Check(!selected());
  view.b.replacements[8].reset();
  pair.expressions[5].expression = SymbolExpr{{1}};
  Check(!selected());
}
void CheckIndexedReturnJoin() {
  auto t = Branch(0);
  t.names = {u"index",u"id"};
  t.symbols = {{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,
                NameEvidence::kSynthesized,{}}};
  t.parameters.push_back({{0},{}});
  for (unsigned parent : {1U,2U,3U,3U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{1}};
  t.children = {{1},{10},{2},{9},{4},{6},{8}};
  t.statements = {{BlockStmt{{1},0,2},{0}}, {BlockStmt{{2},2,2,LabelId{0}},{0}},
      {IfStmt{{0},{3},{}},{0}}, {BlockStmt{{3},4,1},{0}},
      {IfStmt{{1},{5},StmtId{7}},{0}}, {BlockStmt{{4},5,1},{0}},
      {DebuggerStmt{},{0}}, {BlockStmt{{5},6,1},{0}}, {BreakStmt{{1},LabelId{0}},{0}},
      {ReturnStmt{ExprId{5}},{0}}, {ReturnStmt{ExprId{9}},{0}}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}}};
  for (unsigned base : {2U,6U}) {
    t.expressions.push_back({ThisExpr{t.owner},{0}});
    t.expressions.push_back({SymbolExpr{{0}},{0}});
    t.expressions.push_back({MemberExpr{{base},ComputedKey{{base+1}}},{0}});
    t.expressions.push_back({MemberExpr{{base+2},NameId{1}},{0}});
  }
  const auto result = Plan(t);
  Check(result.statements[9].branch == ReadableBranch::kSharedCompletion &&
        result.statements[1].omit_label && result.statements[8].omit_break);
  const auto text = Print(t);
  const auto read = text.find("this[index].id");
  Check(read != std::string::npos && read == text.rfind("this[index].id") &&
        text.find("debugger;") < read && text.find("exit") == std::string::npos);
  Inputs projected(t);
  projected.b.replacements[7] = ExprId{1};
  Check(BuildReadableStatements(t,projected.b,projected.n,projected.l,nullptr)
        .statements[9].branch != ReadableBranch::kSharedCompletion);
  t.expressions[7].expression = TreeLiteral{IntegerLiteral{1}};
  Check(Plan(t).statements[9].branch != ReadableBranch::kSharedCompletion);
  t.expressions[3].expression = TreeLiteral{IntegerLiteral{1}};
  Check(Plan(t).statements[9].branch == ReadableBranch::kSharedCompletion);
  t.statements.push_back({DebuggerStmt{},{0}});
  t.children.insert(t.children.begin()+1,StmtId{11});
  for (unsigned id : {1U,3U,5U,7U}) ++std::get<BlockStmt>(t.statements[id].statement).first_child;
  ++std::get<BlockStmt>(t.statements[0].statement).child_count;
  Check(Plan(t).statements[9].branch != ReadableBranch::kSharedCompletion);
}
void CheckLiteralContinuation() {
  auto t = Branch(0);
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  t.labels = {{1}};
  t.children = {{1},{6},{2},{5},{3},{4}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}}};
  t.statements = {{BlockStmt{{1},0,2},{0}}, {BlockStmt{{2},2,2,LabelId{0}},{0}},
      {IfStmt{{0},{7},{}},{0}}, {DebuggerStmt{},{0}}, {BreakStmt{{1},LabelId{0}},{0}},
      {DebuggerStmt{},{0}}, {ReturnStmt{ExprId{1}},{0}}, {BlockStmt{{3},4,2},{0}}};
  Check(Plan(t).statements[4].branch == ReadableBranch::kReturnFalse);
  const auto text = Print(t);
  Check(text.find("exit") == std::string::npos);
  Check(text.find("return false;") != text.rfind("return false;"));
  {
    // outer: { if (p) { inner: { if (q) { act(); break inner; }
    // fallback(); } break outer; } other(); } return false;
    auto chained = t;
    chained.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    chained.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    chained.scopes[2].parent = ScopeId{5};
    chained.labels.push_back({8});
    chained.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    chained.children = {{8},{6},{2},{5},{3},{4},{9},{12},{1},{11}};
    chained.statements.insert(chained.statements.end(), {
        {BlockStmt{{4},6,2,LabelId{1}},{0}}, {IfStmt{{2},{10},{}},{0}},
        {BlockStmt{{5},8,2},{0}}, {BreakStmt{{8},LabelId{1}},{0}}, {DebuggerStmt{},{0}}});
    const auto propagated = Plan(chained);
    Check(propagated.statements[11].branch == ReadableBranch::kReturnFalse &&
          propagated.statements[4].branch == ReadableBranch::kReturnFalse);
    const auto printed = Print(chained);
    Check(printed.find("exit") == std::string::npos &&
          printed.find("debugger;") < printed.find("return false;"));
    Check(!propagated.statements[11].omit_break);
    auto closed = chained;
    closed.statements[5].statement = ReturnStmt{};
    Check(Plan(closed).statements[11].omit_break);
    // An effect between the label and outer transfer must run on a hit.
    chained.children.insert(chained.children.begin()+9, StmtId{13});
    chained.statements[10].statement = BlockStmt{{5},8,3};
    chained.statements.push_back({DebuggerStmt{},{0}});
    Check(Plan(chained).statements[4].branch != ReadableBranch::kReturnFalse);
  }
  t.expressions[1].expression = TreeLiteral{NullLiteral{}};
  Check(Plan(t).statements[4].branch == ReadableBranch::kReturnNull);
  auto empty = t;
  empty.expressions[1].expression = TreeLiteral{UndefinedLiteral{}};
  // The same parameterless tree could be an entry fragment.
  Check(Plan(empty).statements[4].branch != ReadableBranch::kReturn);
  empty.names = {u"arg"};
  empty.symbols = {{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,
                    NameEvidence::kSynthesized,{}}};
  empty.parameters.push_back({{0},{}});
  Check(Plan(empty).statements[4].branch == ReadableBranch::kReturn);
  const auto early = Print(empty);
  Check(early.find("return;") != std::string::npos && early.find("exit") == std::string::npos);
  Check(Plan(empty).statements[6].branch != ReadableBranch::kDeadReturn);
  auto terminal = empty;
  terminal.statements[5].statement = ReturnStmt{};
  Check(Plan(terminal).statements[6].branch == ReadableBranch::kDeadReturn);
  empty.callable = CallableKind::kAsyncGenerator;
  Check(Plan(empty).statements[4].branch != ReadableBranch::kReturn);
  auto alternative = t;
  alternative.statements[6].statement = DebuggerStmt{};
  alternative.expressions.pop_back();
  const auto arms = Print(alternative);
  Check(arms.find("exit") == std::string::npos);
  Check(arms.find("} else {") != std::string::npos);
  Check(arms.find("debugger;") < arms.find("} else {"));
  Check(arms.rfind("debugger;") > arms.find("} else {"));
  auto local = t;
  local.names = {u"result"};
  local.symbols = {{{1},{0},BindingKind::kCompilerTemporary,DeclarationKind::kLet,
                    NameEvidence::kSynthesized,{}}};
  local.expressions[1].expression = SymbolExpr{{0}};
  auto inert = Inputs(local);
  inert.b.literals.resize(1);
  const auto direct = [&] {
    return BuildReadableStatements(local,inert.b,inert.n,inert.l,nullptr).statements[4].branch;
  };
  Check(direct() == ReadableBranch::kReturnLocal);
  {
    // An unrelated declaration in the enclosing block must not block
    // a return of the very register just written in the branch.
    auto scoped = local;
    scoped.names.push_back(u"other");
    scoped.symbols.push_back({{2},{1},BindingKind::kLocal,DeclarationKind::kLet,
                              NameEvidence::kSynthesized,{}});
    scoped.children = {{1},{6},{8},{2},{5},{3},{4}};
    scoped.statements[1].statement = BlockStmt{{2},2,3,LabelId{0}};
    scoped.statements[7].statement = BlockStmt{{3},5,2};
    scoped.statements.push_back({DeclarationStmt{{1},{}},{0}});
    scoped.expressions.push_back({TreeLiteral{NullLiteral{}},{0}});
    scoped.expressions.push_back({AssignmentExpr{SymbolTarget{{0}},{2}},{0}});
    scoped.statements[3].statement = ExpressionStmt{{3}};
    Inputs proof(scoped);
    proof.b.literals.resize(2);
    const auto returns_local = [&] {
      return BuildReadableStatements(scoped,proof.b,proof.n,proof.l,nullptr).statements[4].branch ==
          ReadableBranch::kReturnLocal;
    };
    Check(returns_local());
    proof.b.replacements[3] = ExprId{0};
    Check(!returns_local());
    proof.b.replacements[3].reset();
    // Same spelling is not evidence when the assignment targets a
    // distinct block-local binding.
    scoped.symbols[1].name = NameId{0};
    std::get<AssignmentExpr>(scoped.expressions[3].expression).target = SymbolTarget{{1}};
    Check(!returns_local());
  }
  {
    // The result lives in the block enclosing the label and return,
    // rather than the function body. Only its exact local write proves
    // that the insertion site can name this binding.
    auto scoped = local;
    scoped.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    scoped.scopes[2].parent = ScopeId{4};
    scoped.names.push_back(u"arg");
    scoped.symbols[0] = {{4},{0},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}};
    scoped.symbols.push_back({{0},{1},BindingKind::kParameter,DeclarationKind::kParameter,
                              NameEvidence::kSynthesized,{}});
    scoped.parameters.push_back({{1},{}});
    scoped.expressions.push_back({TreeLiteral{IntegerLiteral{42}},{0}});
    scoped.expressions.push_back({AssignmentExpr{SymbolTarget{{0}},{2}},{0}});
    scoped.children = {{8},{9},{1},{6},{2},{5},{3},{4}};
    scoped.statements[0].statement = BlockStmt{{1},0,1};
    scoped.statements[1].statement = BlockStmt{{2},4,2,LabelId{0}};
    scoped.statements[3].statement = ExpressionStmt{{3}};
    scoped.statements[7].statement = BlockStmt{{3},6,2};
    scoped.statements.push_back({BlockStmt{{4},1,3},{0}});
    scoped.statements.push_back({DeclarationStmt{{0},{}},{0}});
    Inputs proof(scoped);
    proof.b.literals.resize(2);
    proof.b.scope_uses.resize(2);
    proof.b.scope_uses[0].closed_storage = true;
    proof.b.scope_uses[0].declaration = StmtId{9};
    const auto copied = [&] {
      return BuildReadableStatements(scoped,proof.b,proof.n,proof.l,nullptr).statements[4].branch ==
          ReadableBranch::kReturnLocal;
    };
    Check(copied());
    proof.b.scope_uses[0].declaration = StmtId{3};
    Check(!copied());
    proof.b.scope_uses[0].declaration = StmtId{9};
    std::get<AssignmentExpr>(scoped.expressions[3].expression).target = SymbolTarget{{1}};
    Check(!copied());
  }
  inert.b.evaluations[1] = ExpressionEvaluation::kRequired;
  Check(direct() != ReadableBranch::kReturnLocal);
  inert.b.evaluations[1] = ExpressionEvaluation::kInert;
  local.symbols[0] = {{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,
                      NameEvidence::kSynthesized,{}};
  local.parameters.push_back({{0},{}});
  // Exercise the real projection as well as the isolated proof below.
  // There is no array pattern in this function.
  {
    const auto loops = std::get<LoopSyntax>(PlanLoopSyntax(local));
    const auto nullish = std::get<NullishSyntax>(PlanNullishSyntax(local));
    const auto plan = std::get<BindingInitializers>(PlanBindingInitializers(local,loops,nullish));
    Check(plan.scope_uses[0].stable_entry);
    const auto open = BuildReadableStatements(local,plan,nullish,loops,nullptr);
    Check(open.statements[4].branch == ReadableBranch::kReturnLocal);
    Check(open.statements[6].branch != ReadableBranch::kDeadReturn);
    const auto printed = Print(local);
    Check(printed.find("exit") == std::string::npos);
    Check(printed.find("return result;") != printed.rfind("return result;"));
  }
  inert.b.scope_uses.resize(1);
  auto& use = inert.b.scope_uses[0];
  use.closed_storage = true;
  Check(direct() != ReadableBranch::kReturnLocal);
  use.stable_entry = true;
  Check(direct() == ReadableBranch::kReturnLocal);
  {
    auto raised = local;
    raised.statements[6].statement = ThrowStmt{{1}};
    const auto plan = BuildReadableStatements(raised,inert.b,inert.n,inert.l,nullptr);
    Check(plan.statements[4].branch == ReadableBranch::kThrowLocal &&
          plan.continuation[4] == StmtId{6} && plan.statements[6].branch != ReadableBranch::kDeadReturn);
    const auto output = Print(raised);
    Check(output.find("exit") == std::string::npos &&
          output.find("throw result;") < output.rfind("debugger;") &&
          output.rfind("debugger;") < output.rfind("throw result;") &&
          output.rfind("throw result;") != std::string::npos);
    // The same read is inert, but an earlier throw inside try would
    // execute a handler that cannot observe the original completion.
    raised.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    raised.scopes.push_back({ScopeKind::kCatch,ScopeId{3}});
    raised.names.push_back(u"error");
    raised.symbols.push_back({{5},{1},BindingKind::kCatchParameter,
        DeclarationKind::kCatchParameter,NameEvidence::kSynthesized,{}});
    raised.children[5] = StmtId{8};
    raised.children.push_back({4});
    raised.statements.insert(raised.statements.end(),{
        {TryStmt{{9},CatchClause{{1},{10}},{}},{0}},
        {BlockStmt{{4},6,1},{0}}, {BlockStmt{{5},7,0},{0}}});
    Inputs protected_read(raised);
    protected_read.b.literals.resize(2);
    protected_read.b.scope_uses.resize(2);
    protected_read.b.scope_uses[0] = use;
    const auto kept = BuildReadableStatements(raised,protected_read.b,protected_read.n,protected_read.l,nullptr);
    Check(kept.statements[4].branch != ReadableBranch::kThrowLocal &&
          kept.statements[6].branch != ReadableBranch::kDeadReturn);
  }
  {
    auto closed = local;
    closed.statements[5].statement = ReturnStmt{};
    const auto plan = BuildReadableStatements(closed,inert.b,inert.n,inert.l,nullptr);
    Check(plan.statements[4].branch == ReadableBranch::kReturnLocal);
    Check(plan.statements[6].branch == ReadableBranch::kDeadReturn);
    const auto output = Print(closed);
    const auto read = output.find("return result;");
    Check(read != std::string::npos && read == output.rfind("return result;"));
  }
  {
    // The opposite arm has been lifted after the guard. Returning a
    // parameter must still bypass that arm and the following effect.
    auto lifted = local;
    for (unsigned parent : {2U,4U,5U}) lifted.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
    lifted.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    lifted.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
    std::get<IfStmt>(lifted.statements[2].statement).alternate = StmtId{8};
    lifted.children.insert(lifted.children.end(),{{9},{10},{12},{14}});
    lifted.statements.insert(lifted.statements.end(),{
        {BlockStmt{{4},6,2},{0}}, {DebuggerStmt{},{0}}, {IfStmt{{2},{11},{}},{0}},
        {BlockStmt{{5},8,1},{0}}, {IfStmt{{3},{13},{}},{0}},
        {BlockStmt{{6},9,1},{0}}, {DebuggerStmt{},{0}}});
    Inputs proof(lifted);
    proof.b.literals.resize(1);
    proof.b.scope_uses.resize(1);
    proof.b.scope_uses[0] = use;
    const auto plan = BuildReadableStatements(lifted,proof.b,proof.n,proof.l,nullptr);
    Check(plan.statements[2].branch == ReadableBranch::kEndThen);
    Check(plan.statements[4].branch == ReadableBranch::kReturnLocal && !plan.statements[4].omit_break);
    Check(plan.continuation[4] == StmtId{6} && plan.statements[6].branch != ReadableBranch::kDeadReturn);
    {
      // Both the short arm and a deeper joined predicate in the lifted
      // arm jump past the same effect to the same parameter read.
      auto nested = lifted;
      nested.children.push_back({15});
      nested.statements[13].statement = BlockStmt{{6},9,2};
      nested.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
      Inputs shared(nested);
      shared.b.literals.resize(1);
      shared.b.scope_uses = proof.b.scope_uses;
      const auto recover = [&] {
        return BuildReadableStatements(nested,shared.b,shared.n,shared.l,nullptr);
      };
      const auto decisions = recover();
      Check(decisions.statements[1].omit_label && decisions.statements[2].branch == ReadableBranch::kEndThen &&
            decisions.statements[4].branch == ReadableBranch::kReturnLocal &&
            decisions.statements[15].branch == ReadableBranch::kReturnLocal &&
            decisions.continuation[4] == StmtId{6} && decisions.continuation[15] == StmtId{6});
      const auto text = Print(nested);
      Check(text.find("exit") == std::string::npos && text.find("return result;") < text.find(" && ") &&
            text.find(" && ") < text.find("return result;",text.find(" && ")) &&
            text.find("return result;",text.find(" && ")) < text.rfind("debugger;") &&
            text.rfind("debugger;") < text.rfind("return result;"));
      shared.b.evaluations[1] = ExpressionEvaluation::kRequired;
      Check(recover().statements[15].branch != ReadableBranch::kReturnLocal);
      shared.b.evaluations[1] = ExpressionEvaluation::kInert;
      shared.b.scope_uses[0].closed_storage = false;
      Check(recover().statements[15].branch != ReadableBranch::kReturnLocal);
    }
    proof.b.scope_uses[0].writes = BindingScopeUse::Writes::kOne;
    Check(BuildReadableStatements(lifted,proof.b,proof.n,proof.l,nullptr).statements[4].branch !=
          ReadableBranch::kReturnLocal);
  }
  {
    auto scoped = local;
    scoped.names.insert(scoped.names.end(), {u"other",u"field"});
    scoped.symbols.push_back({{2},{1},BindingKind::kLocal,DeclarationKind::kLet,
                              NameEvidence::kSynthesized,{}});
    scoped.children = {{1},{6},{8},{2},{5},{3},{4}};
    scoped.statements[1].statement = BlockStmt{{2},2,3,LabelId{0}};
    scoped.statements[7].statement = BlockStmt{{3},5,2};
    scoped.statements.push_back({DeclarationStmt{{1},{}},{0}});
    scoped.expressions[0].expression = MemberExpr{{2},NameId{2}};
    scoped.expressions.push_back({SymbolExpr{{0}},{0}});
    Inputs proof(scoped);
    proof.b.literals.resize(2);
    proof.b.scope_uses.resize(2);
    proof.b.scope_uses[0] = use;
    const auto returns_parameter = [&] {
      return BuildReadableStatements(scoped,proof.b,proof.n,proof.l,nullptr).statements[4].branch ==
          ReadableBranch::kReturnLocal;
    };
    Check(returns_parameter());
    proof.b.replacements[2] = ExprId{1};
    Check(!returns_parameter());
    proof.b.replacements[2].reset();
    // The predicate cannot prove visibility across a binding inside
    // the selected arm.
    scoped.symbols[1].scope = ScopeId{3};
    scoped.symbols[1].name = NameId{0};
    scoped.children = {{1},{6},{2},{5},{8},{3},{4}};
    scoped.statements[1].statement = BlockStmt{{2},2,2,LabelId{0}};
    scoped.statements[7].statement = BlockStmt{{3},4,3};
    Check(!returns_parameter());
  }
  use.closed_storage = false;
  Check(direct() != ReadableBranch::kReturnLocal);
  auto projected = Inputs(t);
  projected.b.replacements[1] = ExprId{0};
  Check(BuildReadableStatements(t,projected.b,projected.n,projected.l,nullptr)
        .statements[4].branch != ReadableBranch::kReturnNull);
}
void CheckNestedChoice() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{1},{3}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}}};
  t.children = {{1},{2},{3},{4},{5},{6},{7},{9}};
  t.statements = {{BlockStmt{{1},0,1},{0}},
      {BlockStmt{{2},1,3,LabelId{0}},{0}}, {DebuggerStmt{},{0}},
      {BlockStmt{{3},4,3,LabelId{1}},{0}}, {DebuggerStmt{},{0}},
      {IfStmt{{0},{8},{}},{0}}, {DebuggerStmt{},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}, {BlockStmt{{4},7,1},{0}},
      {BreakStmt{{3},LabelId{1}},{0}}};
  Check(Plan(t).statements[3].branch == ReadableBranch::kChoiceElse);
  const auto text = Print(t);
  Check(text.find("exit") == std::string::npos);
  Check(text.find("debugger;") < text.find("if (!true)"));
  Check(text.find("if (!true)") < text.find("} else {"));
  Check(text.find("} else {") < text.rfind("debugger;"));
  auto direct = t;
  std::swap(direct.children[1],direct.children[2]);
  for (auto projected : {t,direct}) {
    // Both alternative discovery and the early shared-join path must
    // retire the physical break, never the trailing source position.
    projected.children.insert(projected.children.begin()+7,StmtId{10});
    projected.statements.push_back({ExpressionStmt{{0}},{0}});
    ++std::get<BlockStmt>(projected.statements[3].statement).child_count;
    ++std::get<BlockStmt>(projected.statements[8].statement).first_child;
    Inputs inputs(projected);
    inputs.b.omitted[10] = true;
    const auto recover = [&] {
      return BuildReadableStatements(projected,inputs.b,inputs.n,inputs.l,nullptr);
    };
    const auto choice = recover();
    Check(choice.statements[3].branch == ReadableBranch::kChoiceElse &&
          choice.statements[7].omit_break && !choice.statements[10].omit_break);
    inputs.l.initializer_owners[10] = StmtId{1};
    Check(recover().statements[3].branch != ReadableBranch::kChoiceElse);
  }
  const auto direct_text = Print(direct);
  Check(direct_text.find("matched") == std::string::npos);
  Check(direct_text.find("exit") == std::string::npos);
  Check(direct_text.find("if (!true)") < direct_text.find("debugger;"));
  Check(direct_text.find("debugger;") < direct_text.find("} else {"));
  Check(direct_text.find("} else {") < direct_text.rfind("debugger;"));
  {
    // The second guard already owns the tail of the outer block.
    // Keep its predicate and effect together in the first miss arm.
    auto guarded = t;
    guarded.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    guarded.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
    guarded.children = {{1},{2},{3},{10},{4},{5},{6},{7},{9},{12}};
    guarded.statements[1].statement = BlockStmt{{2},1,4,LabelId{0}};
    guarded.statements[3].statement = BlockStmt{{3},5,3,LabelId{1}};
    guarded.statements[8].statement = BlockStmt{{4},8,1};
    guarded.statements.push_back({IfStmt{{1},{11},{}},{0}});
    guarded.statements.push_back({BlockStmt{{5},9,1},{0}});
    guarded.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
    const auto plan = Plan(guarded);
    Check(plan.statements[3].branch == ReadableBranch::kChoiceElse &&
          plan.statements[10].branch == ReadableBranch::kGuardSuffix);
    const auto output = Print(guarded);
    Check(output.find("exit") == std::string::npos &&
          output.find("if (!true)") < output.find("} else {") &&
          output.find("} else {") < output.find("if (!false)") &&
          output.find("if (!false)") < output.rfind("debugger;"));
    guarded.capture_scope = ScopeId{2};
    Check(Plan(guarded).statements[3].branch != ReadableBranch::kChoiceElse);
  }
  // Two paths skip the same outer suffix. The early one also skips a
  // local effect, which must stay guarded inside the first alternative.
  auto shared_exit = t;
  shared_exit.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
  shared_exit.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
  shared_exit.children = {{1},{2},{3},{4},{5},{10},{6},{7},{9},{12}};
  shared_exit.statements[3].statement = BlockStmt{{3},4,4,LabelId{1}};
  shared_exit.statements[8].statement = BlockStmt{{4},8,1};
  shared_exit.statements.push_back({IfStmt{{1},{11},{}},{0}});
  shared_exit.statements.push_back({BlockStmt{{5},9,1},{0}});
  shared_exit.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
  // Either lookup can reach the same suffix. Only a miss executes
  // the intervening action and the second lookup.
  auto lookup = shared_exit;
  lookup.children = {{1},{3},{2},{4},{5},{6},{10},{7},{13},{9},{14},{12}};
  lookup.statements[3].statement = BlockStmt{{3},4,4,LabelId{1}};
  lookup.statements[8].statement = BlockStmt{{4},8,2};
  lookup.statements[11].statement = BlockStmt{{5},10,2};
  lookup.statements[12].statement = BreakStmt{{3},LabelId{1}};
  lookup.expressions.push_back({TreeLiteral{IntegerLiteral{1}},{0}});
  lookup.statements.push_back({ExpressionStmt{{2}},{0}});
  lookup.expressions.push_back({TreeLiteral{IntegerLiteral{2}},{0}});
  lookup.statements.push_back({ExpressionStmt{{3}},{0}});
  Inputs folded(lookup);
  folded.b.omitted[14] = true;
  Check(BuildReadableStatements(lookup,folded.b,folded.n,folded.l,nullptr)
        .statements[3].branch != ReadableBranch::kMatchBody);
  folded.b.omitted[13] = true;
  const auto match = BuildReadableStatements(lookup,folded.b,folded.n,folded.l,nullptr);
  Check(match.statements[3].branch == ReadableBranch::kMatchBody);
  Check(match.statements[5].branch == ReadableBranch::kMatchTest);
  Check(match.statements[10].branch == ReadableBranch::kMatchThen);

  auto adjacent = lookup;
  std::swap(adjacent.children[4],adjacent.children[5]);
  Inputs joined(adjacent);
  joined.b.omitted[13] = joined.b.omitted[14] = true;
  const auto chain = BuildReadableStatements(adjacent,joined.b,joined.n,joined.l,nullptr);
  Check(chain.statements[5].join_next && chain.statements[10].join_previous);
  Check(chain.statements[10].branch == ReadableBranch::kMatchThen);

  // A projected const may move under the retry guard only if its whole
  // reference interval stays there. Statement 2 follows 10 in source order.
  lookup.names = {u"item"};
  lookup.symbols = {{{1},{0},BindingKind::kCompilerTemporary,DeclarationKind::kLet,
                     NameEvidence::kSynthesized,{}}};
  lookup.expressions.push_back({AssignmentExpr{SymbolTarget{{0}},{2}},{0}});
  lookup.statements[6].statement = ExpressionStmt{{4}};
  lookup.expressions[1].expression = SymbolExpr{{0}};
  Inputs retry(lookup);
  retry.b.omitted[13] = retry.b.omitted[14] = true;
  retry.b.statements[6] = BindingInitializer{{0},{4},DeclarationKind::kConst};
  retry.b.scope_uses.resize(1);
  auto& use = retry.b.scope_uses[0];
  use.first = StmtId{6};
  use.last = StmtId{10};
  use.private_temporary = use.closed_storage = true;
  const auto can_split = [&] {
    return BuildReadableStatements(lookup,retry.b,retry.n,retry.l,nullptr)
        .statements[3].branch == ReadableBranch::kMatchBody;
  };
  Check(can_split());
  use.last = StmtId{2};
  Check(!can_split());
  use.last = StmtId{10};
  use.closed_storage = false;
  Check(!can_split());
  use.closed_storage = true;
  use.read_at_first = true;
  Check(!can_split());

  // A source const has a lexical owner even without a projected store.
  // Its whole lifetime must belong to the retry that evaluates it.
  use.read_at_first = false;
  use.private_temporary = false;
  retry.b.statements[6].reset();
  lookup.symbols[0].scope = ScopeId{3};
  lookup.symbols[0].kind = BindingKind::kLocal;
  lookup.symbols[0].declaration = DeclarationKind::kConst;
  lookup.statements[6].statement = DeclarationStmt{{0},ExprId{2}};
  retry.b.capture_uses_complete = true;
  Check(can_split());
  use.last = StmtId{2};
  Check(!can_split());
  use.last = StmtId{10};
  retry.b.capture_uses_complete = false;
  Check(!can_split());
  retry.b.capture_uses_complete = true;
  lookup.symbols[0].scope = ScopeId{1};
  Check(!can_split());
  const auto nested = Print(shared_exit);
  Check(nested.find("exit") == std::string::npos);
  const auto early = nested.find("if (!false)");
  Check(early < nested.find("debugger;",early));
  Check(nested.find("debugger;",early) < nested.find("} else {"));
  // A later guard belongs to the flat list. Preserve the prefix without
  // opening an anonymous block around the entire choice.
  auto late = Branch(0);
  late.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  late.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  late.labels = {{1}};
  late.expressions = t.expressions;
  late.children = {{1},{2},{3},{4},{6}};
  late.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,3,LabelId{0}},{0}},
      {DebuggerStmt{},{0}}, {IfStmt{{0},{5},{}},{0}}, {DebuggerStmt{},{0}},
      {BlockStmt{{3},4,1},{0}}, {BreakStmt{{1},LabelId{0}},{0}}};
  Check(Plan(late).statements[1].branch == ReadableBranch::kFlat);
  Check(Print(late).find("exit") == std::string::npos);
  {
    auto scoped = late;
    scoped.names = {u"prefix"};
    scoped.symbols = {{{2},{0},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}}};
    scoped.statements[2].statement = DeclarationStmt{{0},{}};
    scoped.children.insert(scoped.children.begin()+4,StmtId{7});
    scoped.statements.push_back({DebuggerStmt{},{0}});
    scoped.statements[5].statement = BlockStmt{{3},4,2};
    const auto kept = Plan(scoped);
    Check(kept.statements[3].branch == ReadableBranch::kElseSuffix);
    Check(kept.statements[1].omit_label && kept.statements[1].branch != ReadableBranch::kFlat);
    const auto printed = Print(scoped);
    Check(printed.find("exit") == std::string::npos && printed.find("let ") < printed.find("if ("));
    // A declaration in the suffix cannot change scope without first-use evidence.
    scoped.statements[2].statement = DebuggerStmt{};
    scoped.statements[4].statement = DeclarationStmt{{0},{}};
    Check(!Plan(scoped).statements[1].omit_label);
  }
  // An empty opposite arm must not prevent a local suffix guard.
  late.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  late.statements.push_back({BlockStmt{{4},5,0},{0}});
  late.statements[3].statement = IfStmt{{0},{7},StmtId{5}};
  const auto positive = Print(late);
  Check(positive.find("if (true)") != std::string::npos);
  Check(positive.find("exit") == std::string::npos);
  late.statements[3].statement = IfStmt{{0},{5},StmtId{7}};
  const auto negative = Print(late);
  Check(negative.find("if (!true)") != std::string::npos);
  Check(negative.find("exit") == std::string::npos);
  // Preserve a visible effect before the exit and keep the suffix exclusive.
  late.statements[3].statement = IfStmt{{0},{7},StmtId{5}};
  late.children.insert(late.children.begin()+4,StmtId{8});
  late.statements.push_back({DebuggerStmt{},{0}});
  late.statements[5].statement = BlockStmt{{3},4,2};
  late.statements[7].statement = BlockStmt{{4},6,0};
  const auto exclusive = Print(late);
  Check(exclusive.find("if (!true)") < exclusive.find("} else {"));
  Check(exclusive.find("} else {") < exclusive.rfind("debugger;"));
  Check(exclusive.find("exit") == std::string::npos);
  late.children.push_back({9});
  late.statements.push_back({DebuggerStmt{},{0}});
  late.statements[7].statement = BlockStmt{{4},6,1};
  Check(Plan(late).statements[3].branch != ReadableBranch::kElseSuffix);
  // A jump to the inner label reaches the suffix instead of skipping it.
  shared_exit.statements[12].statement = BreakStmt{{3},LabelId{1}};
  Check(Plan(shared_exit).statements[3].branch != ReadableBranch::kChoiceElse);
  auto prefix = t;
  prefix.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  prefix.children = {{1},{10},{2},{3},{4},{5},{6},{7},{9},{12}};
  prefix.statements[1].statement = BlockStmt{{2},1,4,LabelId{0}};
  prefix.statements[3].statement = BlockStmt{{3},5,3,LabelId{1}};
  prefix.statements[8].statement = BlockStmt{{4},8,1};
  prefix.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
  prefix.statements.push_back({IfStmt{{1},{11},{}},{0}});
  prefix.statements.push_back({BlockStmt{{5},9,1},{0}});
  prefix.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
  const auto guarded = Print(prefix);
  Check(guarded.find("exit") == std::string::npos);
  Check(guarded.find("if (!true)") < guarded.find("debugger;"));
  Check(guarded.find("debugger;") < guarded.rfind("if (!true)"));
  auto inverse = t;
  inverse.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
  inverse.statements.push_back({BlockStmt{{5},8,0},{0}});
  inverse.statements[5].statement = IfStmt{{0},{10},StmtId{8}};
  const auto flipped = Print(inverse);
  Check(flipped.find("if (true)") != std::string::npos);
  Check(flipped.find("} else {") != std::string::npos && flipped.find("exit") == std::string::npos);
  // A child-first label table folds the inner guard before its parent.
  // The final polarity and the wider choice must be independent of that order.
  inverse.labels = {{3},{1}};
  std::get<BlockStmt>(inverse.statements[1].statement).label = LabelId{1};
  std::get<BlockStmt>(inverse.statements[3].statement).label = LabelId{0};
  std::get<BreakStmt>(inverse.statements[7].statement).label = LabelId{1};
  std::get<BreakStmt>(inverse.statements[9].statement).label = LabelId{0};
  Check(Print(inverse) == flipped);
  auto scoped = t;
  scoped.names = {u"local"};
  scoped.symbols = {{{3},{0},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}}};
  Check(Plan(scoped).statements[3].branch != ReadableBranch::kChoiceElse);
  auto empty = t;
  empty.children = {{1},{2},{3},{4},{5},{7},{6},{9}};
  empty.statements[3].statement = BlockStmt{{3},4,2,LabelId{1}};
  empty.statements[8].statement = BlockStmt{{4},6,2};
  // An observable action on the taken edge forbids a bare predicate.
  Check(Plan(empty).statements[3].branch != ReadableBranch::kChoiceGate);
  empty.children = {{2},{3},{4},{5},{7},{9},{6},{1}};
  empty.statements[0].statement = BlockStmt{{1},6,2};
  empty.statements[1].statement = BlockStmt{{2},0,3,LabelId{0}};
  empty.statements[3].statement = BlockStmt{{3},3,2,LabelId{1}};
  empty.statements[8].statement = BlockStmt{{4},5,1};
  Check(Plan(empty).statements[3].branch == ReadableBranch::kChoiceGate);
  const auto gate = Print(empty);
  Check(gate.find("if (true)") != std::string::npos && gate.find("exit") == std::string::npos);

  // The first edge enters the suffix. A second test can bypass it, but
  // must run only when the first edge wasn't taken.
  auto pair = empty;
  pair.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
  pair.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
  pair.children[4] = StmtId{10};
  pair.children.push_back({7});
  pair.statements.push_back({IfStmt{{1},{11},{}},{0}});
  pair.statements.push_back({BlockStmt{{5},8,1},{0}});
  const auto disjunction = Print(pair);
  Check(disjunction.find("if ((true) || (!false)) {") != std::string::npos);
  Check(disjunction.find("exit") == std::string::npos);
  // Two inner hits and one outer miss. The second predicate is
  // already joined by the guard pass when the outer choice consumes it.
  auto grouped_hits = pair;
  grouped_hits.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
  grouped_hits.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
  grouped_hits.children = {{2},{3},{4},{5},{12},{10},{9},{6},{1},{7},{14}};
  grouped_hits.statements[0].statement = BlockStmt{{1},7,2};
  grouped_hits.statements[3].statement = BlockStmt{{3},3,3,LabelId{1}};
  grouped_hits.statements[8].statement = BlockStmt{{4},6,1};
  grouped_hits.statements[11].statement = BlockStmt{{5},9,1};
  grouped_hits.statements.push_back({IfStmt{{2},{13},{}},{0}});
  grouped_hits.statements.push_back({BlockStmt{{6},10,1},{0}});
  grouped_hits.statements.push_back({BreakStmt{{3},LabelId{1}},{0}});
  const auto combined = Print(grouped_hits);
  Check(combined.find("if ((true) || (false) || (!false)) {") != std::string::npos &&
        combined.find("exit") == std::string::npos);
  grouped_hits.statements[14].statement = BreakStmt{{1},LabelId{0}};
  Check(Plan(grouped_hits).statements[12].branch != ReadableBranch::kDisjunct);
  // With an independent terminal arm, preserve its effect and transfer.
  auto terminal = pair;
  terminal.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
  terminal.children.insert(terminal.children.end(),{StmtId{13},StmtId{14}});
  terminal.statements.push_back({BlockStmt{{6},9,2},{0}});
  terminal.statements.push_back({DebuggerStmt{},{0}});
  terminal.statements.push_back({ReturnStmt{},{0}});
  terminal.statements[10].statement = IfStmt{{1},{12},StmtId{11}};
  const auto kept = Print(terminal);
  Check(kept.find("exit") == std::string::npos && kept.find("if (false)") != std::string::npos);
  Check(kept.find("return;") < kept.find("} else {"));
  terminal.statements[10].statement = IfStmt{{1},{11},StmtId{12}};
  Check(Print(terminal).find("if (!false)") != std::string::npos);
  terminal.statements[14].statement = DebuggerStmt{};
  Check(Plan(terminal).statements[3].branch != ReadableBranch::kChoiceElse);

  // A common exit from both arms consumes two distinct transfers.
  terminal.statements[14].statement = BreakStmt{{1},LabelId{0}};
  Check(Plan(terminal).statements[10].branch == ReadableBranch::kInvert);
  const auto shared = Print(terminal);
  Check(shared.find("exit") == std::string::npos);
  Check(shared.find("if (!false)") < shared.find("} else {"));
  terminal.children.insert(terminal.children.begin()+8,StmtId{15});
  terminal.statements.push_back({DebuggerStmt{},{0}});
  terminal.statements[11].statement = BlockStmt{{5},8,2};
  terminal.statements[12].statement = BlockStmt{{6},10,2};
  const auto effects = Print(terminal);
  Check(effects.find("exit") == std::string::npos);
  Check(effects.find("} else {") < effects.rfind("} else {"));
  terminal.children.insert(terminal.children.begin()+8,StmtId{16});
  terminal.statements.push_back({DebuggerStmt{},{0}});
  terminal.statements[0].statement = BlockStmt{{1},6,3};
  terminal.statements[11].statement = BlockStmt{{5},9,2};
  terminal.statements[12].statement = BlockStmt{{6},11,2};
  const auto sibling = Print(terminal);
  Check(sibling.rfind("}\n",sibling.rfind("debugger;")) ==
        sibling.rfind('}',sibling.rfind("debugger;")));

  // Only an omitted origin may intervene between disjunction operands.
  auto gap = pair;
  gap.expressions.push_back({TreeLiteral{IntegerLiteral{1}},{0}});
  gap.statements.push_back({ExpressionStmt{{2}},{0}});
  gap.children = {{2},{3},{4},{5},{12},{10},{9},{6},{1},{7}};
  gap.statements[0].statement = BlockStmt{{1},7,2};
  gap.statements[3].statement = BlockStmt{{3},3,3,LabelId{1}};
  gap.statements[8].statement = BlockStmt{{4},6,1};
  gap.statements[11].statement = BlockStmt{{5},9,1};
  Check(Plan(gap).statements[10].branch != ReadableBranch::kNegatedDisjunct);
  Inputs hidden(gap);
  hidden.b.omitted[12] = true;
  Check(BuildReadableStatements(gap,hidden.b,hidden.n,hidden.l,nullptr)
        .statements[10].branch == ReadableBranch::kNegatedDisjunct);
  // An observable action before the second transfer cannot be elided.
  pair.children.insert(pair.children.end()-1,StmtId{12});
  pair.statements.push_back({DebuggerStmt{},{0}});
  pair.statements[11].statement = BlockStmt{{5},8,2};
  Check(Plan(pair).statements[10].branch != ReadableBranch::kNegatedDisjunct);
}
void CheckTrySuccessStore() {
  auto t = Branch(0);
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  t.scopes.push_back({ScopeKind::kCatch,ScopeId{2}});
  t.names = {u"result",u"error",u"sentinel"};
  t.symbols = {{{1},{0},BindingKind::kCompilerTemporary,DeclarationKind::kLet,
                 NameEvidence::kSynthesized,TemporaryReason::kMultipleUses},
               {{4},{1},BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,
                 NameEvidence::kSynthesized,{}},
               {{1},{2},BindingKind::kCompilerTemporary,DeclarationKind::kConst,
                 NameEvidence::kSynthesized,TemporaryReason::kInternalSentinel}};
  t.hole = SymbolId{2};
  t.labels = {{1}};
  t.expressions = {{EmptyObjectExpr{},{0}}, {SymbolExpr{{2}},{0}},
                   {AssignmentExpr{SymbolTarget{{0}},{1}},{0}}};
  t.children = {{9},{10},{1},{2},{8},{5},{6},{7}};
  t.statements = {{BlockStmt{{1},0,3},{0}}, {BlockStmt{{2},3,2,LabelId{0}},{0}},
      {TryStmt{{3},CatchClause{{1},{4}},{}},{0}}, {BlockStmt{{3},5,1},{0}},
      {BlockStmt{{4},6,2},{0}}, {DebuggerStmt{},{0}}, {DebuggerStmt{},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}, {ExpressionStmt{{2}},{0}},
      {DeclarationStmt{{2},ExprId{0}},{0}}, {DeclarationStmt{{0},{}},{0}}};
  Inputs in(t);
  in.b.scope_uses.resize(3);
  auto& use = in.b.scope_uses[0];
  use.declaration = StmtId{10};
  use.private_temporary = use.closed_storage = true;
  const auto plan = [&] { return BuildReadableStatements(t,in.b,in.n,in.l,nullptr); };
  const auto ok = plan();
  Check(ok.statements[1].omit_label && ok.statements[7].omit_break);
  Check(ok.statements[2].branch == ReadableBranch::kTrySuccess &&
        ok.continuation[2] == StmtId{8} && ok.statements[8].branch == ReadableBranch::kMoved);
  {
    auto wrapped = t;
    wrapped.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    wrapped.scopes[3].parent = wrapped.scopes[4].parent = ScopeId{5};
    wrapped.labels.push_back({11});
    wrapped.children = {{9},{10},{1},{11},{8},{6},{7},{2},{5},{12}};
    wrapped.statements[3].statement = BlockStmt{{3},8,2};
    wrapped.statements[4].statement = BlockStmt{{4},5,2};
    wrapped.statements.push_back({BlockStmt{{5},7,1,LabelId{1}},{0}});
    wrapped.statements.push_back({BreakStmt{{11},LabelId{1}},{0}});
    const auto check = [&] {
      Inputs input(wrapped);
      input.b.scope_uses = in.b.scope_uses;
      return BuildReadableStatements(wrapped,input.b,input.n,input.l,nullptr);
    };
    const auto success = check();
    Check(success.statements[2].branch == ReadableBranch::kTrySuccess &&
          success.statements[12].omit_break && success.statements[7].omit_break);
    // An effect after the try must still precede the success assignment.
    wrapped.children.insert(wrapped.children.begin()+8,StmtId{13});
    wrapped.statements.push_back({DebuggerStmt{},{0}});
    wrapped.statements[11].statement = BlockStmt{{5},7,2,LabelId{1}};
    wrapped.statements[3].statement = BlockStmt{{3},9,2};
    Check(check().statements[2].branch != ReadableBranch::kTrySuccess);
  }
  {
    // Projected boundaries can separate the try, handler exit and
    // success store. A competing loop projection still owns its site.
    auto projected = t;
    projected.children = {{9},{10},{1},{2},{11},{8},{12},{5},{6},{7},{13}};
    projected.statements[1].statement = BlockStmt{{2},3,4,LabelId{0}};
    projected.statements[3].statement = BlockStmt{{3},7,1};
    projected.statements[4].statement = BlockStmt{{4},8,3};
    for (unsigned i = 0; i < 3; ++i) {
      const ExprId literal{static_cast<unsigned>(projected.expressions.size())};
      projected.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
      projected.statements.push_back({ExpressionStmt{literal},{0}});
    }
    Inputs input(projected);
    input.b.scope_uses = in.b.scope_uses;
    const auto transfer = [&] {
      return BuildReadableStatements(projected,input.b,input.n,input.l,nullptr);
    };
    input.b.omitted[11] = input.b.omitted[12] = input.b.omitted[13] = true;
    const auto moved = transfer();
    Check(moved.statements[2].branch == ReadableBranch::kTrySuccess &&
          moved.statements[1].omit_label && moved.statements[7].omit_break);
    for (auto i : {11U,12U,13U}) {
      input.l.initializer_owners[i] = StmtId{1};
      Check(transfer().statements[2].branch != ReadableBranch::kTrySuccess);
      input.l.initializer_owners[i].reset();
      input.b.omitted[i] = false;
      Check(transfer().statements[2].branch != ReadableBranch::kTrySuccess);
      input.b.omitted[i] = true;
    }
  }
  {
    // Both handler arms skip the normal store. Each must retain its
    // prefix. Replacing one jump with a throw preserves the partition,
    // whereas falling through makes the store observable in the catch.
    auto split = t;
    for (unsigned i = 0; i < 2; ++i) split.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    split.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    split.expressions.push_back({SymbolExpr{{1}},{0}});
    split.children = {{9},{10},{1},{2},{8},{5},{11},{6},{7},{14},{15}};
    split.statements[4].statement = BlockStmt{{4},6,1};
    split.statements.insert(split.statements.end(),{
        {IfStmt{{3},{12},StmtId{13}},{0}}, {BlockStmt{{5},7,2},{0}},
        {BlockStmt{{6},9,2},{0}}, {DebuggerStmt{},{0}}, {BreakStmt{{1},LabelId{0}},{0}}});
    Inputs input(split);
    input.b.scope_uses = in.b.scope_uses;
    const auto transfer = [&] {
      return BuildReadableStatements(split,input.b,input.n,input.l,nullptr);
    };
    const auto both = transfer();
    Check(both.statements[2].branch == ReadableBranch::kTrySuccess && both.statements[1].omit_label &&
          both.statements[7].omit_break && both.statements[15].omit_break);
    {
      // The decision and both transfers have distinct binding boundaries.
      // The transaction owns the jumps, never the trailing expressions.
      auto projected = split;
      projected.children = {{9},{10},{1},{2},{8},{5},{11},{16},{6},{7},{17},{14},{15},{18}};
      projected.statements[4].statement = BlockStmt{{4},6,2};
      projected.statements[12].statement = BlockStmt{{5},8,3};
      projected.statements[13].statement = BlockStmt{{6},11,3};
      for (unsigned i = 0; i < 3; ++i) {
        const ExprId literal{static_cast<unsigned>(projected.expressions.size())};
        projected.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
        projected.statements.push_back({ExpressionStmt{literal},{0}});
      }
      Inputs view(projected);
      view.b.scope_uses = in.b.scope_uses;
      view.b.omitted[16] = view.b.omitted[17] = view.b.omitted[18] = true;
      const auto recover = [&] {
        return BuildReadableStatements(projected,view.b,view.n,view.l,nullptr);
      };
      const auto closed = recover();
      Check(closed.statements[2].branch == ReadableBranch::kTrySuccess &&
            closed.statements[7].omit_break && closed.statements[15].omit_break &&
            !closed.statements[17].omit_break && !closed.statements[18].omit_break);
      for (auto site : {16U,17U,18U}) {
        view.l.initializer_owners[site] = StmtId{1};
        const auto open = recover();
        Check(open.statements[2].branch != ReadableBranch::kTrySuccess &&
              !open.statements[7].omit_break && !open.statements[15].omit_break);
        view.l.initializer_owners[site].reset();
      }
    }
    split.statements[15].statement = ThrowStmt{{4}};
    const auto abrupt = transfer();
    Check(abrupt.statements[2].branch == ReadableBranch::kTrySuccess &&
          abrupt.statements[7].omit_break && !abrupt.statements[15].omit_break);
    split.statements[15].statement = DebuggerStmt{};
    Check(transfer().statements[2].branch != ReadableBranch::kTrySuccess);
  }
  use.closed_storage = false;
  Check(plan().statements[2].branch != ReadableBranch::kTrySuccess);
  use.closed_storage = true;
  t.expressions[1].expression = SymbolExpr{{0}};
  Check(plan().statements[2].branch != ReadableBranch::kTrySuccess);
  t.expressions[1].expression = TreeLiteral{BooleanLiteral{true}};
  Check(plan().statements[2].branch == ReadableBranch::kTrySuccess);
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  t.statements.push_back({BlockStmt{{5},8,0},{0}});
  std::get<TryStmt>(t.statements[2].statement).finalizer = StmtId{11};
  Inputs cleanup(t);
  cleanup.b.scope_uses = in.b.scope_uses;
  Check(BuildReadableStatements(t,cleanup.b,cleanup.n,cleanup.l,nullptr).statements[2].branch !=
        ReadableBranch::kTrySuccess);
}
void CheckProtectedGuardLists() {
  auto t = Branch(0);
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  t.scopes.push_back({ScopeKind::kCatch,ScopeId{2}});
  for (unsigned i=0;i<2;++i) t.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
  t.names = {u"error"};
  t.symbols = {{{4},{0},BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,
                NameEvidence::kSynthesized,{}}};
  t.labels = {{1}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}}};
  t.children = {{1},{2},{5},{6},{7},{10},{11}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,1,LabelId{0}},{0}},
      {TryStmt{{3},CatchClause{{0},{4}},{}},{0}}, {BlockStmt{{3},2,3},{0}},
      {BlockStmt{{4},5,0},{0}}, {IfStmt{{0},{8},{}},{0}}, {IfStmt{{1},{9},{}},{0}},
      {DebuggerStmt{},{0}}, {BlockStmt{{5},5,1},{0}}, {BlockStmt{{6},6,1},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}, {BreakStmt{{1},LabelId{0}},{0}}};
  const auto plan = Plan(t);
  Check(plan.statements[1].omit_label && plan.statements[5].join_next &&
        plan.statements[6].join_previous);
  const auto text = Print(t);
  Check(text.find("exit") == std::string::npos && text.find("try {") < text.find(" && ") &&
        text.find(" && ") < text.find("debugger;") && text.find("debugger;") < text.find("catch") &&
        text.find("catch") != std::string::npos);
  {
    // The loop and all its initializer roots stay between two guards.
    // Omission of one root does not make the two guards adjacent.
    auto entry = t;
    entry.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    entry.children = {{1},{2},{5},{12},{13},{14},{6},{7},{10},{11},{16}};
    entry.statements[3].statement = BlockStmt{{3},2,6};
    entry.statements[4].statement = BlockStmt{{4},8,0};
    entry.statements[8].statement = BlockStmt{{5},8,1};
    entry.statements[9].statement = BlockStmt{{6},9,1};
    for (unsigned i = 0; i < 2; ++i) {
      const ExprId value{static_cast<unsigned>(entry.expressions.size())};
      entry.expressions.push_back({TreeLiteral{IntegerLiteral{1}},{0}});
      entry.statements.push_back({ExpressionStmt{value},{0}});
    }
    entry.statements.push_back({LoopStmt{{15},{}},{0}});
    entry.statements.push_back({BlockStmt{{7},10,1},{0}});
    entry.statements.push_back({BreakStmt{{14},{}},{0}});
    Inputs projected(entry);
    auto& loops = projected.l;
    loops.conditions.resize(entry.statements.size());
    loops.initializers.resize(entry.statements.size());
    loops.conditions[14] = LoopConditionSyntax{1,{},StmtId{15}};
    loops.initializer_owners[12] = loops.initializer_owners[13] = StmtId{14};
    loops.initializers[14] = LoopInitializerSyntax{0,2};
    loops.initializer_roots = {{{12},{{3},1}},{{13},{{3},2}}};
    projected.b.omitted[12] = true;
    const auto layout = [&] {
      return BuildReadableStatements(entry,projected.b,projected.n,loops,nullptr);
    };
    const auto kept = layout();
    Check(kept.statements[1].omit_label && !kept.statements[5].join_next &&
          !kept.statements[6].join_previous);
    loops.initializer_roots[1].boundary.index = 3;
    Check(!layout().statements[1].omit_label);
    loops.initializer_roots[1].boundary.index = 2;
    loops.initializer_owners[13].reset();
    Check(!layout().statements[1].omit_label);
    loops.initializer_owners[13] = StmtId{14};
    loops.initializers[14]->end = 1;
    Check(!layout().statements[1].omit_label);
    // The initializer planner may carry a suffix through nested
    // unbound blocks. Neither a capture nor an intervening operation
    // may be crossed while proving the path to the owning loop.
    loops.initializers[14]->end = 2;
    entry.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    entry.scopes.push_back({ScopeKind::kBlock,ScopeId{8}});
    entry.scopes[7].parent = ScopeId{9};
    entry.children = {{1},{2},{5},{12},{17},{6},{7},{10},{11},{16},{13},{18},{14},{19}};
    entry.statements[3].statement = BlockStmt{{3},2,5};
    entry.statements[4].statement = BlockStmt{{4},7,0};
    entry.statements[8].statement = BlockStmt{{5},7,1};
    entry.statements[9].statement = BlockStmt{{6},8,1};
    entry.statements[15].statement = BlockStmt{{7},9,1};
    entry.statements.push_back({BlockStmt{{8},10,2},{0}});
    entry.statements.push_back({BlockStmt{{9},12,2},{0}});
    entry.statements.push_back({DebuggerStmt{},{0}});
    Inputs nested(entry);
    nested.b.omitted[12] = true;
    nested.l.conditions.resize(entry.statements.size());
    nested.l.initializers.resize(entry.statements.size());
    nested.l.conditions[14] = loops.conditions[14];
    nested.l.initializers[14] = loops.initializers[14];
    nested.l.initializer_owners[12] = nested.l.initializer_owners[13] = StmtId{14};
    nested.l.initializer_roots = {{{12},{{3},1}},{{13},{{17},0}}};
    const auto enclosed = [&] {
      return BuildReadableStatements(entry,nested.b,nested.n,nested.l,nullptr);
    };
    const auto wrapped = enclosed();
    Check(wrapped.statements[1].omit_label && !wrapped.statements[5].join_next &&
          !wrapped.statements[6].join_previous);
    entry.capture_scope = ScopeId{8};
    Check(!enclosed().statements[1].omit_label);
    entry.capture_scope.reset();
    std::swap(entry.children[12],entry.children[13]);
    Check(!enclosed().statements[1].omit_label);
  }
  {
    // The same deep tree either precedes the guard list or belongs to
    // the suffix beneath both guards. Only the latter adds two levels.
    for (bool prefix : {true,false}) {
      auto ordered = t;
      ordered.children = {{1},{2},{12},{5},{13},{6},{7},{10},{11}};
      ordered.statements[3].statement = BlockStmt{{3},2,5};
      ordered.statements[4].statement = BlockStmt{{4},7,0};
      ordered.statements[8].statement = BlockStmt{{5},7,1};
      ordered.statements[9].statement = BlockStmt{{6},8,1};
      ordered.statements.push_back({IfStmt{{2},{14},{}},{0}});
      ordered.statements.push_back({DebuggerStmt{},{0}});
      for (unsigned i=0; i<5; ++i) {
        ordered.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
        ordered.scopes.push_back({ScopeKind::kBlock,ScopeId{i ? 6+i : 3}});
        ordered.statements.push_back({BlockStmt{{7+i},9+i,1},{0}});
        ordered.children.push_back({15+2*i});
        if (i == 4) ordered.statements.push_back({DebuggerStmt{},{0}});
        else ordered.statements.push_back({IfStmt{{3+i},{16+2*i},{}},{0}});
      }
      if (!prefix) std::swap(ordered.children[2],ordered.children[6]);
      const auto layout = Plan(ordered);
      Check(layout.statements[1].omit_label == prefix);
#ifdef ABCD_TRACE_EXIT_RECOVERY
      if (!prefix) {
        const auto& failure = layout.exit_evidence[0].guard_list;
        Check(failure.reason == "depth" && failure.witness == StmtId{3});
      }
#endif
      if (prefix) {
        const auto output = Print(ordered);
        Check(output.find("exit") == std::string::npos &&
              output.find("debugger;") < output.rfind("debugger;"));
      }
    }
  }
  {
    // The outer guards skip try entirely. Do not merge predicates from
    // opposite sides of the exception boundary into a single expression.
    auto shared = t;
    for (unsigned i=0; i<2; ++i) shared.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    shared.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
    shared.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    shared.children = {{1},{12},{13},{2},{5},{6},{7},{10},{11},{16},{17}};
    shared.statements[1].statement = BlockStmt{{2},1,3,LabelId{0}};
    shared.statements[3].statement = BlockStmt{{3},4,3};
    shared.statements[4].statement = BlockStmt{{4},7,0};
    shared.statements[8].statement = BlockStmt{{5},7,1};
    shared.statements[9].statement = BlockStmt{{6},8,1};
    shared.statements.insert(shared.statements.end(),{
        {IfStmt{{2},{14},{}},{0}}, {IfStmt{{3},{15},{}},{0}},
        {BlockStmt{{7},9,1},{0}}, {BlockStmt{{8},10,1},{0}},
        {BreakStmt{{1},LabelId{0}},{0}}, {BreakStmt{{1},LabelId{0}},{0}}});
    const auto joined = Plan(shared);
    Check(joined.statements[1].omit_label && joined.statements[12].join_next &&
          joined.statements[13].join_previous && !joined.statements[13].join_next &&
          !joined.statements[5].join_previous && joined.statements[5].join_next);
    const auto source = Print(shared);
    Check(source.find("exit") == std::string::npos && source.find(" && ") < source.find("try {") &&
          source.find("try {") < source.rfind(" && ") && source.rfind(" && ") < source.find("catch") &&
          source.find("catch") != std::string::npos);
    shared.children.insert(shared.children.begin()+10,StmtId{18});
    shared.statements.push_back({DebuggerStmt{},{0}});
    shared.statements[15].statement = BlockStmt{{8},10,2};
    const auto action = Plan(shared);
    Check(action.statements[1].omit_label && !action.statements[12].join_next &&
          action.statements[13].branch == ReadableBranch::kElseSuffix && action.statements[17].omit_break);
  }
  {
    // Projected boundaries after the try and after the hit cannot
    // acquire the guard's transfer. A retained effect before the hit
    // stays in its arm and only the actual jump is retired.
    auto projected = t;
    projected.children = {{1},{2},{12},{5},{6},{7},{13},{10},{14},{11},{15}};
    projected.statements[1].statement = BlockStmt{{2},1,2,LabelId{0}};
    projected.statements[3].statement = BlockStmt{{3},3,3};
    projected.statements[4].statement = BlockStmt{{4},6,0};
    projected.statements[8].statement = BlockStmt{{5},6,3};
    projected.statements[9].statement = BlockStmt{{6},9,2};
    for (unsigned i = 0; i < 4; ++i) {
      const ExprId literal{static_cast<unsigned>(projected.expressions.size())};
      projected.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
      projected.statements.push_back({ExpressionStmt{literal},{0}});
    }
    Inputs view(projected);
    for (unsigned i = 12; i <= 15; ++i) view.b.omitted[i] = true;
    const auto recover = [&] {
      return BuildReadableStatements(projected,view.b,view.n,view.l,nullptr);
    };
    const auto linked = recover();
    Check(linked.statements[1].omit_label && linked.statements[5].join_next &&
          linked.statements[6].join_previous);
    view.b.omitted[13] = false;
    const auto populated = recover();
    Check(populated.statements[1].omit_label && populated.statements[10].omit_break &&
          !populated.statements[14].omit_break && !populated.statements[5].join_next);
    view.l.initializer_owners[14] = StmtId{1};
    const auto owned = recover();
    Check(!owned.statements[1].omit_label && !owned.statements[10].omit_break);
  }
  auto handler = t;
  handler.statements[3].statement = BlockStmt{{3},2,0};
  handler.statements[4].statement = BlockStmt{{4},2,3};
  handler.scopes[5].parent = ScopeId{4};
  handler.scopes[6].parent = ScopeId{4};
  const auto caught = Print(handler);
  Check(caught.find("exit") == std::string::npos && caught.find("catch") < caught.find(" && ") &&
        caught.find(" && ") < caught.find("debugger;") && caught.find("debugger;") != std::string::npos);
  // The two paths can share a target but never a short-circuit condition.
  auto both = t;
  both.children = {{1},{2},{5},{7},{6},{12},{10},{11}};
  both.statements[3].statement = BlockStmt{{3},2,2};
  both.statements[4].statement = BlockStmt{{4},4,2};
  both.statements[8].statement = BlockStmt{{5},6,1};
  both.statements[9].statement = BlockStmt{{6},7,1};
  both.statements.push_back({DebuggerStmt{},{0}});
  both.scopes[6].parent = ScopeId{4};
  const auto separate = Plan(both);
  Check(separate.statements[1].omit_label && !separate.statements[5].join_next &&
        !separate.statements[6].join_previous);
  const auto branches = Print(both);
  Check(branches.find("exit") == std::string::npos && branches.find("if (") < branches.find("catch") &&
        branches.find("catch") < branches.rfind("if (") && branches.find(" && ") == std::string::npos);
  // Two effectful taken arms and one common fallback in a protected
  // list form an else-if ladder. A statement between the tests must
  // still execute on the first miss and cannot be crossed by a link.
  auto actions = t;
  actions.children = {{1},{2},{5},{6},{7},{12},{10},{13},{11}};
  actions.statements.push_back({DebuggerStmt{},{0}});
  actions.statements.push_back({DebuggerStmt{},{0}});
  actions.statements[8].statement = BlockStmt{{5},5,2};
  actions.statements[9].statement = BlockStmt{{6},7,2};
  const auto ladder = Plan(actions);
  Check(ladder.statements[1].omit_label && ladder.statements[5].branch == ReadableBranch::kElseLink &&
        ladder.statements[6].branch == ReadableBranch::kElseSuffix);
  const auto linked = Print(actions);
  Check(linked.find("exit") == std::string::npos && linked.find("try {") < linked.find("} else if (") &&
        linked.find("} else if (") < linked.find("} else {") && linked.find("} else {") < linked.find("catch"));
  actions.children.insert(actions.children.begin()+3,StmtId{14});
  actions.statements.push_back({DebuggerStmt{},{0}});
  actions.statements[3].statement = BlockStmt{{3},2,4};
  actions.statements[4].statement = BlockStmt{{4},6,0};
  actions.statements[8].statement = BlockStmt{{5},6,2};
  actions.statements[9].statement = BlockStmt{{6},8,2};
  Check(Plan(actions).statements[5].branch != ReadableBranch::kElseLink);
  Check(Print(actions).find("} else if (") == std::string::npos);
  auto effect = t;
  effect.children.insert(effect.children.begin()+6,StmtId{12});
  effect.statements.push_back({DebuggerStmt{},{0}});
  effect.statements[9].statement = BlockStmt{{6},6,2};
  const auto parts = Plan(effect);
  Check(parts.statements[1].omit_label && !parts.statements[5].join_next &&
        parts.statements[6].branch == ReadableBranch::kElseSuffix && parts.statements[11].omit_break);
  const auto exclusive = Print(effect);
  Check(exclusive.find("debugger;") < exclusive.find("} else {") &&
        exclusive.find("} else {") < exclusive.rfind("debugger;") &&
        exclusive.rfind("debugger;") < exclusive.find("catch"));
  // A decision inside the retained arm must not move into the fallback.
  auto decision = effect;
  decision.scopes.push_back({ScopeKind::kBlock,ScopeId{6}});
  decision.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
  decision.statements[12].statement = IfStmt{{2},{13},{}};
  decision.statements.push_back({BlockStmt{{7},8,1},{0}});
  decision.statements.push_back({DebuggerStmt{},{0}});
  decision.children.push_back({14});
  const auto kept = Plan(decision);
  Check(kept.statements[1].omit_label && kept.statements[11].omit_break &&
        kept.statements[6].branch == ReadableBranch::kElseSuffix);
  const auto nested = Print(decision);
  Check(nested.find("exit") == std::string::npos && nested.find("debugger;") < nested.find("} else {") &&
        nested.find("} else {") < nested.rfind("debugger;") && nested.rfind("debugger;") < nested.find("catch"));
  // A later sibling on normal completion must still be skipped by both jumps.
  auto after = t;
  after.children = {{1},{2},{12},{5},{6},{7},{10},{11}};
  after.statements[1].statement = BlockStmt{{2},1,2,LabelId{0}};
  after.statements[3].statement = BlockStmt{{3},3,3};
  after.statements[8].statement = BlockStmt{{5},6,1};
  after.statements[9].statement = BlockStmt{{6},7,1};
  after.statements.push_back({DebuggerStmt{},{0}});
  Check(!Plan(after).statements[5].join_next);
  auto cleanup = t;
  cleanup.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  cleanup.children.push_back({13});
  cleanup.statements[2].statement = TryStmt{{3},CatchClause{{0},{4}},StmtId{12}};
  cleanup.statements.push_back({BlockStmt{{7},7,1},{0}});
  cleanup.statements.push_back({DebuggerStmt{},{0}});
  // Both exits run the same finalizer. Keep the guards inside try.
  const auto guarded = Print(cleanup);
  Check(guarded.find("exit") == std::string::npos && guarded.find("try {") < guarded.find(" && ") &&
        guarded.find(" && ") < guarded.find("debugger;") && guarded.find("debugger;") < guarded.find("catch") &&
        guarded.find("catch") < guarded.find("finally") && guarded.find("finally") < guarded.rfind("debugger;"));
  {
    // The handler exits directly. Both conditional exits and the
    // handler must be retired together without bypassing cleanup.
    auto direct = cleanup;
    direct.children.push_back({14});
    direct.statements[4].statement = BlockStmt{{4},8,1};
    direct.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
    const auto selected = Plan(direct);
    Check(selected.statements[1].omit_label && selected.statements[14].omit_break &&
          selected.statements[5].join_next && selected.statements[6].join_previous);
    const auto output = Print(direct);
    Check(output.find("exit") == std::string::npos && output.find(" && ") < output.find("catch") &&
          output.find("catch") < output.find("finally") && output.find("finally") < output.rfind("debugger;"));

    // A separate live edge in finally must veto the complete proposal.
    direct.statements[13].statement = BreakStmt{{1},LabelId{0}};
    const auto retained = Plan(direct);
    Check(!retained.statements[1].omit_label && !retained.statements[14].omit_break &&
          !retained.statements[13].omit_break && !retained.statements[5].join_next);
  }
  {
    // Two live labels have one continuation. The direct inner plan
    // could consume just the second guard, but that would split the
    // joint short circuit. Exercise both physical label orders.
    auto paired = cleanup;
    paired.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    for (unsigned i : {3U,4U,7U}) paired.scopes[i].parent = ScopeId{8};
    paired.labels.push_back({14});
    paired.children[1] = {14};
    paired.children.push_back({2});
    paired.statements.push_back({BlockStmt{{8},8,1,LabelId{1}},{0}});
    paired.statements[11].statement = BreakStmt{{14},LabelId{1}};
    for (unsigned i = 0; i < 2; ++i) {
      const auto together = Plan(paired);
      Check(together.statements[1].omit_label && together.statements[14].omit_label &&
            together.statements[5].join_next && together.statements[6].join_previous);
      const auto code = Print(paired);
      Check(code.find("exit") == std::string::npos && code.find("try {") < code.find(" && ") &&
            code.find(" && ") < code.find("catch") && code.find("catch") < code.find("finally") &&
            code.find("finally") < code.rfind("debugger;"));
      std::swap(paired.labels[0],paired.labels[1]);
      std::swap(std::get<BlockStmt>(paired.statements[1].statement).label,
                std::get<BlockStmt>(paired.statements[14].statement).label);
      std::swap(std::get<BreakStmt>(paired.statements[10].statement).label,
                std::get<BreakStmt>(paired.statements[11].statement).label);
    }
    {
      // A third label shares the lexical end but has no tests in
      // this list. Its overriding completion cannot invalidate the
      // two independent guards inside the protected body.
      auto partial = paired;
      partial.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
      partial.scopes[2].parent = ScopeId{9};
      partial.scopes.push_back({ScopeKind::kBlock,ScopeId{7}});
      partial.labels.push_back({15});
      partial.children[0] = {15};
      partial.children.insert(partial.children.end(),{{1},{17}});
      partial.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
      partial.statements[13].statement = IfStmt{{2},{16},{}};
      partial.statements.insert(partial.statements.end(),{
          {BlockStmt{{9},9,1,LabelId{2}},{0}}, {BlockStmt{{10},10,1},{0}},
          {BreakStmt{{15},LabelId{2}},{0}}});
      const auto selected = Plan(partial);
      Check(selected.statements[1].omit_label && selected.statements[14].omit_label &&
            selected.statements[5].join_next && selected.statements[6].join_previous);
      Check(!selected.statements[15].omit_label && !selected.statements[17].omit_break);
#ifdef ABCD_TRACE_EXIT_RECOVERY
      Check(selected.exit_evidence.size() == 3);
      const auto& retained = selected.exit_evidence[2];
      Check(retained.group == StmtId{15} && retained.required == 1 &&
            retained.joint == 0 && retained.remaining == 1);
      for (unsigned i : {0U,1U})
        Check(selected.exit_evidence[i].joint == 1 && !selected.exit_evidence[i].remaining);
#endif
      const auto source = Print(partial);
      Check(source.find(" && ") < source.find("finally") &&
            source.find("finally") < source.find("break exit") &&
            source.find("break exit") != std::string::npos);
    }
    // A finalizer exit invalidates the union. Retain the independent
    // plan for the inner guard and the overriding outer transfer.
    paired.statements[13].statement = BreakStmt{{1},LabelId{0}};
    const auto separate = Plan(paired);
    Check(!separate.statements[1].omit_label && separate.statements[14].omit_label &&
          !separate.statements[5].join_next && !separate.statements[13].omit_break);
  }
  {
    // The guard at 15 already consumed its own label. Its protected
    // suffix still completes at the outer target in either label order.
    auto nested = cleanup;
    nested.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    nested.scopes.push_back({ScopeKind::kBlock,ScopeId{8}});
    for (unsigned i : {3U,4U,7U}) nested.scopes[i].parent = ScopeId{8};
    nested.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    nested.labels.push_back({14});
    nested.children[1] = {14};
    nested.children.insert(nested.children.end(),{{15},{2},{17}});
    nested.statements.insert(nested.statements.end(),{
        {BlockStmt{{8},8,2,LabelId{1}},{0}}, {IfStmt{{2},{16},{}},{0}},
        {BlockStmt{{9},10,1},{0}}, {BreakStmt{{14},LabelId{1}},{0}}});
    for (unsigned i = 0; i < 2; ++i) {
      const auto joined = Plan(nested);
      Check(joined.statements[1].omit_label && joined.statements[14].omit_label &&
            joined.statements[5].join_next && joined.statements[6].join_previous);
      std::swap(nested.labels[0],nested.labels[1]);
      std::swap(std::get<BlockStmt>(nested.statements[1].statement).label,
                std::get<BlockStmt>(nested.statements[14].statement).label);
      for (unsigned edge : {10U,11U,17U}) {
        auto& jump = std::get<BreakStmt>(nested.statements[edge].statement);
        jump.label = std::get<BlockStmt>(nested.statements[jump.target.value].statement).label;
      }
    }
  }
  // A break *inside* finally overrides a pending exception. Do not
  // replace the jump with normal completion or partially join the rest.
  cleanup.statements[13].statement = BreakStmt{{1},LabelId{0}};
  cleanup.statements[7].statement = ThrowStmt{{2}};
  cleanup.expressions.push_back({TreeLiteral{IntegerLiteral{17}},{0}});
  const auto pending = Plan(cleanup);
  Check(!pending.statements[1].omit_label && !pending.statements[13].omit_break &&
        !pending.statements[5].join_next);
}
void CheckProtectedChoice() {
  // L: { if (P) { try { work(); } catch (e) { { if (Q) {
  // recover(); break L; } throw e; } } break L; } fallback(); }
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U}) t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.scopes.push_back({ScopeKind::kCatch,ScopeId{3}});
  for (unsigned parent : {5U,6U}) t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.names = {u"error"};
  t.symbols = {{{5},{0},BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,
                NameEvidence::kSynthesized,{}}};
  t.labels = {{1}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}}, {TreeLiteral{BooleanLiteral{false}},{0}},
                   {SymbolExpr{{0}},{0}}};
  t.children = {{1},{2},{3},{5},{6},{9},{10},{11},{12},{14},{15}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,2,LabelId{0}},{0}},
      {IfStmt{{0},{4},{}},{0}}, {DebuggerStmt{},{0}}, {BlockStmt{{3},3,2},{0}},
      {TryStmt{{7},CatchClause{{0},{8}},{}},{0}}, {BreakStmt{{1},LabelId{0}},{0}},
      {BlockStmt{{4},5,1},{0}}, {BlockStmt{{5},6,1},{0}}, {DebuggerStmt{},{0}},
      {BlockStmt{{6},7,2},{0}}, {IfStmt{{1},{13},{}},{0}}, {ThrowStmt{{2}},{0}},
      {BlockStmt{{7},9,2},{0}}, {DebuggerStmt{},{0}}, {BreakStmt{{1},LabelId{0}},{0}}};
  const auto recovered = Plan(t);
  Check(recovered.statements[1].omit_label && recovered.statements[6].omit_break &&
        recovered.statements[15].omit_break && recovered.statements[2].branch == ReadableBranch::kElseSuffix &&
        recovered.statements[11].branch == ReadableBranch::kElseSuffix);
  const auto text = Print(t);
  const auto action = text.find("debugger;",text.find("catch"));
  Check(text.find("exit") == std::string::npos && text.find("try {") < text.find("catch") &&
        text.find("catch") < action && action < text.find("} else {") &&
        text.find("} else {") < text.find("throw ") && text.find("throw ") < text.rfind("} else {") &&
        text.rfind("} else {") < text.rfind("debugger;"));
  // An effect between the try and the outer transfer cannot run on recovery.
  t.children = {{1},{2},{3},{5},{16},{6},{9},{10},{11},{12},{14},{15}};
  t.statements[4].statement = BlockStmt{{3},3,3};
  t.statements[7].statement = BlockStmt{{4},6,1};
  t.statements[8].statement = BlockStmt{{5},7,1};
  t.statements[10].statement = BlockStmt{{6},8,2};
  t.statements[13].statement = BlockStmt{{7},10,2};
  t.statements.push_back({DebuggerStmt{},{0}});
  const auto separate = Plan(t);
  Check(!separate.statements[1].omit_label && !separate.statements[15].omit_break);
}
void CheckJoinedExitPredicates() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U}) t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{1}};
  t.children = {{1},{2},{3},{5},{7},{8}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,2,LabelId{0}},{0}},
      {IfStmt{{0},{4},{}},{0}}, {DebuggerStmt{},{0}}, {BlockStmt{{3},3,1},{0}},
      {IfStmt{{1},{6},{}},{0}}, {BlockStmt{{4},4,2},{0}}, {DebuggerStmt{},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}};
  {
    // Only when the gate is taken may either of the two exit predicates
    // execute. The second predicate is skipped on a first hit.
    auto group = t;
    group.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    group.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    group.children = {{1},{2},{3},{5},{7},{8},{10}};
    group.statements[4].statement = BlockStmt{{3},3,2};
    group.statements[6].statement = BlockStmt{{4},5,1};
    group.statements[7].statement = IfStmt{{2},{9},{}};
    group.statements.push_back({BlockStmt{{5},6,1},{0}});
    group.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
    const auto joined = Plan(group);
    Check(joined.statements[1].omit_label && joined.statements[2].branch == ReadableBranch::kGuardGroup);
    Check(joined.statements[8].omit_break && joined.statements[10].omit_break);
    const auto text = Print(group);
    Check(text.find("if (!((true) && ((false) || (true)))) {") != std::string::npos);
    Check(text.find("exit") == std::string::npos && text.find("debugger;") != std::string::npos &&
          text.find("debugger;") == text.rfind("debugger;"));
    {
      // Three source positions survive on the cursor but only the
      // original decisions can introduce a disjunction separator.
      auto projected = group;
      projected.children = {{1},{2},{3},{11},{5},{12},{7},{13},{8},{10}};
      projected.statements[4].statement = BlockStmt{{3},3,5};
      projected.statements[6].statement = BlockStmt{{4},8,1};
      projected.statements[9].statement = BlockStmt{{5},9,1};
      for (unsigned i = 0; i < 3; ++i) {
        const ExprId literal{static_cast<unsigned>(projected.expressions.size())};
        projected.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
        projected.statements.push_back({ExpressionStmt{literal},{0}});
      }
      Inputs view(projected);
      view.b.omitted[11] = view.b.omitted[12] = view.b.omitted[13] = true;
      const auto recover = [&] {
        return BuildReadableStatements(projected,view.b,view.n,view.l,nullptr);
      };
      const auto result = recover();
      Check(result.statements[1].omit_label &&
            result.statements[2].branch == ReadableBranch::kGuardGroup &&
            !result.statements[5].join_previous && result.statements[7].join_previous &&
            result.statements[8].omit_break && result.statements[10].omit_break);
      for (auto site : {11U,12U,13U}) {
        view.l.initializer_owners[site] = StmtId{1};
        Check(recover().statements[2].branch != ReadableBranch::kGuardGroup);
        view.l.initializer_owners[site].reset();
        view.b.omitted[site] = false;
        Check(recover().statements[2].branch != ReadableBranch::kGuardGroup);
        view.b.omitted[site] = true;
      }
    }
    auto prefix = group;
    prefix.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    prefix.scopes[3].parent = ScopeId{6};
    prefix.children.push_back({2});
    prefix.children[1] = StmtId{11};
    prefix.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
    prefix.statements.push_back({IfStmt{{3},{12},{}},{0}});
    prefix.statements.push_back({BlockStmt{{6},7,1},{0}});
    const auto longer = Print(prefix);
    Check(longer.find("if (!((false) && (true) && ((false) || (true)))) {") != std::string::npos);
    Check(longer.find("exit") == std::string::npos && longer.find("debugger;") != std::string::npos);
    // The head and the last gate can independently select their false
    // arms. Only the selected leaf owns the disjunction, even when the
    // outer action was projected from the opposite edge.
    for (unsigned mask = 0; mask < 4; ++mask) {
      auto gates = prefix;
      gates.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
      gates.scopes.push_back({ScopeKind::kBlock,ScopeId{6}});
      gates.statements.push_back({BlockStmt{{7},0,0},{0}});
      gates.statements.push_back({BlockStmt{{8},0,0},{0}});
      gates.statements[11].statement = (mask & 1) ? IfStmt{{3},{13},StmtId{12}} :
          IfStmt{{3},{12},StmtId{13}};
      gates.statements[2].statement = (mask & 2) ? IfStmt{{0},{14},StmtId{4}} :
          IfStmt{{0},{4},StmtId{14}};
      const auto plan = Plan(gates);
      Check(plan.statements[1].omit_label &&
            plan.statements[11].branch == ReadableBranch::kNegatedChain &&
            plan.statements[2].branch == ReadableBranch::kGuardGroup &&
            plan.statements[11].exit_in_alternate == bool(mask & 1) &&
            plan.statements[2].exit_in_alternate == bool(mask & 2) &&
            plan.statements[8].omit_break && plan.statements[10].omit_break);
      const auto rendered = Print(gates);
      Check(rendered.find("exit") == std::string::npos &&
            rendered.find(" && ((false) || (true))") != std::string::npos &&
            rendered.find("debugger;") != std::string::npos &&
            rendered.find("debugger;") == rendered.rfind("debugger;"));
      gates.children.push_back({15});
      gates.statements.push_back({DebuggerStmt{},{0}});
      gates.statements[14].statement = BlockStmt{{8},8,1};
      Check(Plan(gates).statements[2].branch != ReadableBranch::kGuardGroup);
    }
    // A hit skips the closed tail AND the fallback. Keep the effect
    // before the guards in the taken arm. Only a miss of the outer
    // condition reaches the fallback. Check a joined outer gate too.
    for (bool joined_head : {false,true}) {
      auto closed = joined_head ? prefix : group;
      const auto first = static_cast<unsigned>(closed.statements.size());
      const auto value = static_cast<unsigned>(closed.expressions.size());
      closed.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
      closed.statements.push_back({DebuggerStmt{},{0}});
      closed.statements.push_back({ThrowStmt{{value}},{0}});
      closed.children = {{1},{joined_head ? 11U : 2U},{3},{first},{5},{7},{first+1},{8},{10}};
      closed.statements[4].statement = BlockStmt{{3},3,4};
      closed.statements[6].statement = BlockStmt{{4},7,1};
      closed.statements[9].statement = BlockStmt{{5},8,1};
      if (joined_head) {
        closed.children.push_back({2});
        closed.statements[12].statement = BlockStmt{{6},9,1};
      }
      const auto head = joined_head ? 11U : 2U;
      const auto result = Plan(closed);
      Check(result.statements[1].omit_label && result.statements[head].branch == ReadableBranch::kElseSuffix &&
            result.statements[5].join_next && result.statements[7].join_previous);
      const auto output = Print(closed);
      Check(output.find("exit") == std::string::npos &&
            output.find("debugger;") < output.rfind(" && ") &&
            output.rfind(" && ") < output.find("throw ") &&
            output.find("throw ") < output.find("} else {") &&
            output.find("} else {") < output.rfind("debugger;"));
      auto mixed = closed;
      const auto empty = static_cast<unsigned>(mixed.statements.size());
      const auto scope = static_cast<unsigned>(mixed.scopes.size());
      mixed.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
      mixed.statements.push_back({BlockStmt{{scope},0,0},{0}});
      mixed.statements[7].statement = IfStmt{{2},{empty},StmtId{9}};
      const auto reversed = Plan(mixed);
      Check(reversed.statements[1].omit_label && reversed.statements[5].join_next &&
            !reversed.statements[5].exit_in_alternate && reversed.statements[7].join_previous &&
            reversed.statements[7].exit_in_alternate);
      const auto condition = Print(mixed);
      Check(condition.find("exit") == std::string::npos &&
            condition.find(" && (true)) {") != std::string::npos);
      if (joined_head) {
        // Both gates are projected, with the final action on a false
        // edge. The partition must not retire its unrelated throw.
        mixed.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
        mixed.scopes.push_back({ScopeKind::kBlock,ScopeId{6}});
        mixed.statements.push_back({BlockStmt{{scope+1},0,0},{0}});
        mixed.statements.push_back({BlockStmt{{scope+2},0,0},{0}});
        mixed.statements[11].statement = IfStmt{{3},{12},StmtId{empty+1}};
        mixed.statements[2].statement = IfStmt{{0},{empty+2},StmtId{4}};
        const auto staged = Plan(mixed);
        Check(staged.statements[1].omit_label && staged.statements[11].join_next &&
              !staged.statements[11].exit_in_alternate && staged.statements[2].join_previous &&
              staged.statements[2].exit_in_alternate && !staged.statements[first+1].omit_break);
        const auto emitted = Print(mixed);
        Check(emitted.find("exit") == std::string::npos &&
              emitted.find(" && ") < emitted.find("debugger;") &&
              emitted.find("debugger;") < emitted.rfind(" && ") &&
              emitted.rfind(" && ") < emitted.find("throw ") &&
              emitted.find("throw ") < emitted.find("} else {"));
        mixed.statements[first+1].statement = DebuggerStmt{};
        const auto rejected = Plan(mixed);
        Check(!rejected.statements[1].omit_label && !rejected.statements[11].join_next &&
              !rejected.statements[2].join_previous && !rejected.statements[5].join_next);
      }
      closed.statements[first+1].statement = DebuggerStmt{};
      const auto open = Plan(closed);
      Check(!open.statements[1].omit_label && !open.statements[5].join_next &&
            !open.statements[7].join_previous);
    }
    // An OR of ANDs can itself contain an OR. The right sibling remains
    // reachable both on a false gate and on two failed inner tests.
    auto nested = group;
    nested.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    nested.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    nested.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    nested.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
    nested.children = {{1},{2},{3},{5},{7},{11},{12},{10},{8},{15}};
    nested.statements[6].statement = BlockStmt{{4},5,2};
    nested.statements[9].statement = BlockStmt{{5},7,1};
    nested.statements.insert(nested.statements.end(), {
        {IfStmt{{3},{13},{}},{0}}, {IfStmt{{4},{14},{}},{0}},
        {BlockStmt{{6},8,1},{0}}, {BlockStmt{{7},9,1},{0}},
        {BreakStmt{{1},LabelId{0}},{0}}});
    const auto region = Plan(nested);
    Check(region.statements[1].omit_label && region.statements[5].branch == ReadableBranch::kPredicateTerm);
    for (auto jump : {8U,10U,15U}) Check(region.statements[jump].omit_break);
    const auto mixed = Print(nested);
    Check(mixed.find("if (!((true) && ((false) && ((true) || (false)) || (true)))) {") != std::string::npos);
    Check(mixed.find("exit") == std::string::npos && mixed.find("debugger;") != std::string::npos);
    auto inverse = nested;
    inverse.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    inverse.statements.push_back({BlockStmt{{8},10,0},{0}});
    inverse.statements[5].statement = IfStmt{{1},{16},StmtId{6}};
    const auto polarity = Plan(inverse);
    Check(polarity.statements[1].omit_label && polarity.statements[5].exit_in_alternate &&
          polarity.statements[5].branch == ReadableBranch::kPredicateTerm);
    const auto reversed = Print(inverse);
    Check(reversed.find("exit") == std::string::npos && reversed.find("else") == std::string::npos &&
          reversed.find(" && ((true) || (false)) || (true)") != std::string::npos);
    // Reject the entire region even if only the last visited leaf has
    // an observable action. No staged sibling may leak into the plan.
    nested.children.push_back({15});
    nested.children[9] = StmtId{16};
    nested.statements.push_back({DebuggerStmt{},{0}});
    nested.statements[14].statement = BlockStmt{{7},9,2};
    const auto rejected = Plan(nested);
    Check(rejected.statements[5].branch != ReadableBranch::kPredicateTerm &&
          rejected.statements[2].branch != ReadableBranch::kGuardGroup);
    // A side effect in a hit arm cannot disappear into a predicate.
    group.children.push_back({10});
    group.children[6] = StmtId{11};
    group.statements.push_back({DebuggerStmt{},{0}});
    group.statements[9].statement = BlockStmt{{5},6,2};
    Check(Plan(group).statements[2].branch != ReadableBranch::kGuardGroup);
  }
  {
    // The outer arm always skips the final action. Its inner decision
    // selects one of two actions before reaching that same destination.
    auto split = t;
    split.children = {{1},{2},{3},{5},{9},{10},{7},{8}};
    split.statements[4].statement = BlockStmt{{3},3,3};
    split.statements[6].statement = BlockStmt{{4},6,2};
    split.statements.push_back({DebuggerStmt{},{0}});
    split.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
    const auto plan = Plan(split);
    Check(plan.statements[1].omit_label && plan.statements[8].omit_break &&
          plan.statements[10].omit_break);
    Check(plan.statements[2].branch == ReadableBranch::kElseSuffix &&
          plan.statements[5].branch == ReadableBranch::kElseSuffix);
    const auto text = Print(split);
    const auto first = text.find("} else {");
    const auto second = text.rfind("} else {");
    Check(text.find("exit") == std::string::npos && first < second);
    Check(text.find("debugger;") < first && text.find("debugger;",first) < second &&
          text.rfind("debugger;") > second);
    auto local = split;
    local.names = {u"temporary"};
    local.symbols = {{{3},{0},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}}};
    local.children = {{1},{2},{3},{11},{5},{9},{10},{7},{8}};
    local.statements.push_back({DeclarationStmt{{0},{}},{0}});
    local.statements[4].statement = BlockStmt{{3},3,4};
    local.statements[6].statement = BlockStmt{{4},7,2};
    const auto scoped = Print(local);
    Check(scoped.find("exit") == std::string::npos && scoped.find("if (true)") < scoped.find("let ") &&
          scoped.find("let ") < scoped.find("if (false)"));
    // With normal fallthrough the outer arm can still reach the final
    // action. Putting that action in an outer else would lose this path.
    split.statements[10].statement = DebuggerStmt{};
    Check(Plan(split).statements[2].branch != ReadableBranch::kElseSuffix);
  }
  const auto action = Print(t);
  Check(action.find("exit") == std::string::npos && action.find(" && ") != std::string::npos);
  Check(action.find("debugger;") < action.find("} else {"));
  Check(action.rfind("debugger;") > action.find("} else {"));
  auto skip = t;
  skip.children.pop_back();
  skip.statements.pop_back();
  skip.statements[6].statement = BlockStmt{{4},4,1};
  skip.statements[7].statement = BreakStmt{{1},LabelId{0}};
  const auto inverse = Print(skip);
  Check(inverse.find("if (!((true) && (false))) {") != std::string::npos);
  Check(inverse.find("exit") == std::string::npos && inverse.find("else") == std::string::npos);
  // An empty original arm is still a real miss edge. Choose both
  // polarities independently, with and without an action before the hit.
  for (unsigned mask = 0; mask < 8; ++mask) {
    const bool populated = mask & 4;
    auto projected = populated ? t : skip;
    const auto empty = static_cast<unsigned>(projected.statements.size());
    projected.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    projected.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    projected.statements.push_back({BlockStmt{{5},0,0},{0}});
    projected.statements.push_back({BlockStmt{{6},0,0},{0}});
    projected.statements[2].statement = (mask & 1) ? IfStmt{{0},{empty},StmtId{4}} :
        IfStmt{{0},{4},StmtId{empty}};
    projected.statements[5].statement = (mask & 2) ? IfStmt{{1},{empty+1},StmtId{6}} :
        IfStmt{{1},{6},StmtId{empty+1}};
    const auto plan = Plan(projected);
    Check(plan.statements[1].omit_label && plan.statements[2].join_next &&
          plan.statements[5].join_previous &&
          plan.statements[2].exit_in_alternate == bool(mask & 1) &&
          plan.statements[5].exit_in_alternate == bool(mask & 2));
    const auto code = Print(projected);
    Check(code.find("exit") == std::string::npos && code.find(" && ") != std::string::npos &&
          (code.find("} else {") != std::string::npos) == populated &&
          code.find("debugger;") != std::string::npos &&
          (code.find("debugger;") != code.rfind("debugger;")) == populated);
    // A miss with its own action cannot disappear into a conjunction.
    projected.statements[empty+1].statement = BlockStmt{{6},
        static_cast<unsigned>(projected.children.size()),1};
    projected.children.push_back({empty+2});
    projected.statements.push_back({DebuggerStmt{},{0}});
    Check(!Plan(projected).statements[2].join_next);
  }
  // On a true outer test the inner decision either returns or skips the
  // outer suffix. If its other arm falls through the transformation is invalid.
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
  t.statements[5].statement = IfStmt{{1},{6},StmtId{9}};
  t.statements[6].statement = BlockStmt{{4},4,1};
  t.statements[7].statement = ReturnStmt{};
  t.statements.push_back({BlockStmt{{5},5,1},{0}});
  const auto terminal = Plan(t);
  Check(terminal.statements[2].branch == ReadableBranch::kElseSuffix);
  Check(terminal.statements[5].branch == ReadableBranch::kDropElse);
  Check(Print(t).find("exit") == std::string::npos);
  {
    // A declaration before the final decision stays inside its own arm.
    // Retain the enclosing block even when an effect precedes its binding.
    auto local = t;
    local.names = {u"outerItem",u"innerItem"};
    local.symbols = {{{2},{0},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}},
                     {{3},{1},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}}};
    local.children = {{1},{10},{11},{2},{3},{12},{5},{7},{8}};
    local.statements[1].statement = BlockStmt{{2},1,4,LabelId{0}};
    local.statements[4].statement = BlockStmt{{3},5,2};
    local.statements[6].statement = BlockStmt{{4},7,1};
    local.statements[9].statement = BlockStmt{{5},8,1};
    local.statements.insert(local.statements.end(),{
        {DebuggerStmt{},{0}}, {DeclarationStmt{{0},{}},{0}}, {DeclarationStmt{{1},{}},{0}}});
    const auto scoped = Plan(local);
    Check(scoped.statements[1].omit_label && scoped.statements[1].branch != ReadableBranch::kFlat &&
          scoped.statements[2].branch == ReadableBranch::kElseSuffix);
    const auto emitted = Print(local);
    Check(emitted.find("exit") == std::string::npos &&
          emitted.find("debugger;") < emitted.find("let ") && emitted.find("let ") < emitted.find("if (true)") &&
          emitted.find("if (true)") < emitted.rfind("let ") && emitted.rfind("let ") < emitted.find("if (false)"));
    // Moving an unproved declaration to the fallback is not allowed.
    local.children = {{1},{10},{2},{11},{3},{12},{5},{7},{8}};
    Check(Plan(local).statements[2].branch != ReadableBranch::kElseSuffix);
  }
  t.statements[7].statement = DebuggerStmt{};
  Check(Plan(t).statements[2].branch != ReadableBranch::kElseSuffix);
  // Both paths skip the suffix, but only one performs an action.
  t.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
  t.children = {{1},{2},{3},{5},{7},{10},{8}};
  t.statements[6].statement = BlockStmt{{4},4,2};
  t.statements[9].statement = BlockStmt{{5},6,1};
  const auto both = Plan(t);
  Check(both.statements[1].omit_label && both.statements[10].omit_break &&
        both.statements[8].omit_break);
  Check(both.statements[5].branch == ReadableBranch::kDropElse);
  Check(Print(t).find("exit") == std::string::npos);
  // Preserve the populated arm when its sibling returns independently.
  t.statements[8].statement = ReturnStmt{};
  const auto mixed = Print(t);
  Check(mixed.find("exit") == std::string::npos && mixed.find("debugger;") < mixed.find("return;") &&
        mixed.find("return;") < mixed.rfind("debugger;"));
  // A deeper decision shares the exit but retains a separate abrupt
  // path. Both effects stay ahead of the outer alternative.
  t.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
  t.expressions.push_back({TreeLiteral{IntegerLiteral{23}},{0}});
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{5}});
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{5}});
  t.statements[8].statement = IfStmt{{2},{11},StmtId{12}};
  t.children.insert(t.children.end(),{{13},{14},{15}});
  t.statements.insert(t.statements.end(),{
      {BlockStmt{{6},7,1},{0}}, {BlockStmt{{7},8,2},{0}},
      {ThrowStmt{{3}},{0}}, {DebuggerStmt{},{0}}, {BreakStmt{{1},LabelId{0}},{0}}});
  const auto deep = Plan(t);
  Check(deep.statements[1].omit_label && deep.statements[10].omit_break &&
        deep.statements[15].omit_break);
  const auto code = Print(t);
  const auto effect = code.find("debugger;",code.find("throw 23;"));
  Check(code.find("exit") == std::string::npos && code.find("debugger;") < code.find("throw 23;") &&
        effect < code.rfind("debugger;"));
  // A single falling-through leaf invalidates both pending omissions.
  t.statements[13].statement = DebuggerStmt{};
  const auto rejected = Plan(t);
  Check(!rejected.statements[1].omit_label && !rejected.statements[10].omit_break &&
        !rejected.statements[15].omit_break);
}
void CheckSharedSearchResult() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U,4U,5U,5U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.names = {u"items",u"result"};
  t.symbols = {{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kSynthesized,{}},
               {{1},{1},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}}};
  t.parameters.push_back({{0},{}});
  t.labels = {{2},{4},{6}};
  t.expressions = {{SymbolExpr{{0}},{0}}, {SymbolExpr{{0}},{0}},
      {TreeLiteral{BooleanLiteral{false}},{0}}, {TreeLiteral{BooleanLiteral{true}},{0}},
      {AssignmentExpr{SymbolTarget{{1}},{3}},{0}}, {TreeLiteral{NullLiteral{}},{0}},
      {AssignmentExpr{SymbolTarget{{1}},{5}},{0}}, {TreeLiteral{NullLiteral{}},{0}},
      {AssignmentExpr{SymbolTarget{{1}},{7}},{0}}, {SymbolExpr{{1}},{0}}};
  t.children = {{1},{2},{3},{4},{5},{6},{7},{8},{9},{10},{11},{13},{14},{17},{18}};
  t.statements = {{BlockStmt{{1},0,3},{0}}, {DeclarationStmt{{1},{}},{0}},
      {BlockStmt{{2},3,2,LabelId{0}},{0}}, {ReturnStmt{ExprId{9}},{0}},
      {BlockStmt{{3},5,3,LabelId{1}},{0}}, {ExpressionStmt{{8}},{0}},
      {BlockStmt{{4},8,3,LabelId{2}},{0}}, {ExpressionStmt{{6}},{0}},
      {BreakStmt{{2},LabelId{0}},{0}}, {ForOfStmt{{0},{0},{12},ForOfBinding::kAssignment,{}},{0}},
      {ExpressionStmt{{4}},{0}}, {BreakStmt{{2},LabelId{0}},{0}}, {BlockStmt{{5},11,2},{0}},
      {IfStmt{{1},{15},{}},{0}}, {IfStmt{{2},{16},{}},{0}}, {BlockStmt{{6},13,1},{0}},
      {BlockStmt{{7},14,1},{0}}, {BreakStmt{{6},LabelId{2}},{0}}, {BreakStmt{{4},LabelId{1}},{0}}};
  const auto plan = Plan(t);
  Check(plan.statements[2].omit_label && plan.statements[4].omit_label && plan.statements[6].omit_label);
  Check(plan.statements[17].branch == ReadableBranch::kMatchBreak &&
        plan.statements[18].branch == ReadableBranch::kMatchBreak);
  Check(plan.statements[13].join_next && plan.statements[14].join_previous);
  Check(plan.statements[7].branch == ReadableBranch::kSharedStore &&
        plan.statements[8].omit_break && plan.statements[11].omit_break);
  const auto text = Print(t);
  const auto store = text.find(" = null;");
  Check(text.find("exit") == std::string::npos && text.find(" || ") < text.find("break;") &&
        text.find("break;") == text.rfind("break;") && text.rfind("break;") < text.find("if (!matched") &&
        text.find("if (!matched") < text.find("} else {") && text.find("} else {") < store &&
        text.find("if (matched") == std::string::npos &&
        store == text.rfind(" = null;") && store < text.find("return "));
  {
    // Two hits share one destination. Exhaustion and success must both
    // read/write their result after the iterator closes.
    auto one = t;
    one.labels = {{2},{4}};
    one.scopes.resize(7);
    one.scopes[6].parent = ScopeId{4};
    one.expressions.erase(one.expressions.begin()+7,one.expressions.begin()+9);
    one.children = {{1},{2},{3},{4},{5},{6},{7},{8},{10},{11},{14},{15}};
    one.statements = {t.statements[0],t.statements[1],t.statements[2],{ReturnStmt{ExprId{7}},{0}},
        t.statements[4],t.statements[7],{ForOfStmt{{0},{0},{9},ForOfBinding::kAssignment,{}},{0}},
        t.statements[10],t.statements[11],{BlockStmt{{4},8,2},{0}},
        {IfStmt{{1},{12},{}},{0}},{IfStmt{{2},{13},{}},{0}},
        {BlockStmt{{5},10,1},{0}},{BlockStmt{{6},11,1},{0}},t.statements[18],t.statements[18]};
    const auto p = Plan(one);
    Check(p.statements[2].omit_label && p.statements[4].omit_label &&
          p.statements[6].branch == ReadableBranch::kSearchMiss &&
          p.statements[14].branch == ReadableBranch::kMatchBreak &&
          p.statements[15].branch == ReadableBranch::kMatchBreak);
    const auto printed = Print(one);
    Check(printed.find("exit") == std::string::npos && printed.find(" || ") < printed.find("break;") &&
          printed.find("break;") < printed.find("if (!matched") &&
          printed.find("if (!matched") < printed.rfind(" = true;") &&
          printed.rfind(" = true;") < printed.find("} else {") &&
          printed.find("} else {") < printed.find(" = null;") && printed.find(" = null;") < printed.find("return "));
    // A transfer to the outer continuation must not become a hit.
    one.statements[15] = t.statements[11];
    Check(Plan(one).statements[15].branch != ReadableBranch::kMatchBreak);
  }
  {
    // Required reads remain after iterator close, including paths on
    // which close mutates the item. Neither hit can use a lexical item
    // or a different value projection as a substitute.
    auto assigned = t;
    assigned.names.push_back(u"item");
    assigned.symbols.push_back({{1},{2},BindingKind::kCompilerTemporary,
        DeclarationKind::kLet,NameEvidence::kSynthesized,{}});
    auto& loop = std::get<ForOfStmt>(assigned.statements[9].statement);
    loop.target = SymbolId{2};
    for (auto id : {5,7}) assigned.expressions[id].expression = SymbolExpr{{2}};
    Inputs input(assigned);
    input.b.literals.resize(3);
    for (auto id : {5,7}) input.b.evaluations[id] = ExpressionEvaluation::kRequired;
    const auto shares = [&] {
      const auto p = BuildReadableStatements(assigned,input.b,input.n,input.l,nullptr);
      return p.statements[7].branch == ReadableBranch::kSharedStore &&
          p.statements[5].branch == ReadableBranch::kKeep &&
          p.statements[17].branch == ReadableBranch::kMatchBreak;
    };
    Check(shares());
    loop.binding = ForOfBinding::kPerIterationLet;
    Check(!shares());
    loop.binding = ForOfBinding::kAssignment;
    loop.target = SymbolId{0};
    Check(!shares());
    loop.target = SymbolId{2};
    input.b.read_sources.resize(assigned.expressions.size());
    input.b.read_sources[5] = SymbolId{0};
    Check(!shares());
    input.b.read_sources[5].reset();
    assigned.statements[9].statement = ForInStmt{{0},{2},{12}};
    Check(shares());
    std::get<ForInStmt>(assigned.statements[9].statement).binding = ForInBinding::kPerIterationLet;
    Check(!shares());
  }
  {
    // A failed predicate exits to one of two identical store/return
    // sequences. Exhaustion still returns a different value.
    auto completed = t;
    completed.labels = {{4},{6}};
    completed.children = {{1},{2},{4},{5},{3},{6},{7},{8},{9},{10},{11},{13},{14},{17},{18}};
    completed.expressions[5].expression = TreeLiteral{BooleanLiteral{false}};
    completed.expressions[7].expression = TreeLiteral{BooleanLiteral{false}};
    completed.expressions.push_back({SymbolExpr{{1}},{0}});
    completed.expressions.push_back({SymbolExpr{{1}},{0}});
    completed.statements[0].statement = BlockStmt{{1},0,2};
    completed.statements[2].statement = BlockStmt{{2},2,3};
    completed.statements[4].statement = BlockStmt{{3},5,3,LabelId{0}};
    completed.statements[6].statement = BlockStmt{{4},8,3,LabelId{1}};
    completed.statements[8].statement = ReturnStmt{ExprId{10}};
    completed.statements[11].statement = ReturnStmt{ExprId{11}};
    completed.statements[17].statement = BreakStmt{{6},LabelId{1}};
    completed.statements[18].statement = BreakStmt{{4},LabelId{0}};
    const auto joined = Plan(completed);
    Check(joined.statements[4].omit_label && joined.statements[6].omit_label &&
          joined.statements[7].branch == ReadableBranch::kSharedStore &&
          joined.statements[8].branch == ReadableBranch::kDeadReturn &&
          joined.statements[11].branch != ReadableBranch::kDeadReturn);
    Check(joined.statements[13].join_next && joined.statements[14].join_previous);
    const auto code = Print(completed);
    Check(code.find("exit") == std::string::npos && code.find("for (") < code.find("break;") &&
          code.rfind("break;") < code.find("if (!matched") && code.find("if (!matched") < code.find("return ") &&
          code.find("return ") < code.rfind("return ") && code.rfind("return ") != std::string::npos);
    Inputs projected(completed);
    projected.b.read_sources.resize(completed.expressions.size());
    projected.b.read_sources[10] = SymbolId{0};
    Check(BuildReadableStatements(completed,projected.b,projected.n,projected.l,nullptr)
          .statements[7].branch != ReadableBranch::kSharedStore);
    completed.expressions[10].expression = SymbolExpr{{0}};
    Check(Plan(completed).statements[7].branch != ReadableBranch::kSharedStore);
    completed.expressions[10].expression = SymbolExpr{{1}};
    completed.expressions[7].expression = TreeLiteral{BooleanLiteral{true}};
    Check(Plan(completed).statements[8].branch != ReadableBranch::kDeadReturn);
  }
  {
    // With direct literals there are no stores to fold. The retained
    // failure return must still execute after the loop closes.
    auto literal = Branch(0);
    literal.names = {u"item"};
    literal.symbols = {{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,
                        NameEvidence::kSynthesized,{}}};
    literal.parameters.push_back({{0}});
    for (unsigned parent : {1U,2U,3U,4U,4U})
      literal.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
    literal.labels = {{1},{3}};
    literal.expressions = {{SymbolExpr{{0}},{0}}, {SymbolExpr{{0}},{0}},
        {TreeLiteral{BooleanLiteral{false}},{0}}, {TreeLiteral{IntegerLiteral{101}},{0}},
        {TreeLiteral{IntegerLiteral{202}},{0}}, {TreeLiteral{IntegerLiteral{202}},{0}}};
    literal.children = {{1},{2},{3},{4},{5},{6},{8},{9},{12},{13}};
    literal.statements = {{BlockStmt{{1},0,2},{0}}, {BlockStmt{{2},2,2,LabelId{0}},{0}},
        {ReturnStmt{ExprId{5}},{0}}, {BlockStmt{{3},4,2,LabelId{1}},{0}},
        {ReturnStmt{ExprId{4}},{0}}, {ForOfStmt{{0},{0},{7},ForOfBinding::kAssignment,{}},{0}},
        {ReturnStmt{ExprId{3}},{0}}, {BlockStmt{{4},6,2},{0}}, {IfStmt{{1},{10},{}},{0}},
        {IfStmt{{2},{11},{}},{0}}, {BlockStmt{{5},8,1},{0}}, {BlockStmt{{6},9,1},{0}},
        {BreakStmt{{3},LabelId{1}},{0}}, {BreakStmt{{1},LabelId{0}},{0}}};
    const auto code = Print(literal);
    Check(code.find("exit") == std::string::npos && code.find(" || ") < code.find("break;") &&
          code.find("break;") == code.rfind("break;") && code.find("break;") < code.find("if (!matched") &&
          code.find("if (!matched") < code.find("return 101;") && code.find("return 101;") < code.find("return 202;") &&
          code.find("return 202;") != std::string::npos && code.find("return 202;") == code.rfind("return 202;"));
    literal.expressions[5].expression = TreeLiteral{IntegerLiteral{203}};
    Check(Plan(literal).statements[4].branch != ReadableBranch::kDeadReturn);
  }
  {
    // Three distinct destinations share the same post-close store. Their
    // label IDs deliberately do not follow the lexical nesting order.
    auto chain = t;
    chain.labels.push_back({19});
    chain.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    chain.scopes[3].parent = ScopeId{8};
    chain.scopes.push_back({ScopeKind::kBlock,ScopeId{5}});
    chain.expressions.push_back({TreeLiteral{NullLiteral{}},{0}});
    chain.expressions.push_back({AssignmentExpr{SymbolTarget{{1}},{10}},{0}});
    chain.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    chain.children = {{1},{2},{3},{19},{5},{6},{7},{8},{9},{10},{11},{13},{14},{22},
                      {17},{18},{4},{20},{21},{24}};
    chain.statements[12].statement = BlockStmt{{5},11,3};
    chain.statements[15].statement = BlockStmt{{6},14,1};
    chain.statements[16].statement = BlockStmt{{7},15,1};
    chain.statements.insert(chain.statements.end(),{
        {BlockStmt{{8},16,3,LabelId{3}},{0}}, {ExpressionStmt{{11}},{0}},
        {BreakStmt{{2},LabelId{0}},{0}}, {IfStmt{{12},{23},{}},{0}},
        {BlockStmt{{9},19,1},{0}}, {BreakStmt{{19},LabelId{3}},{0}}});
    const auto joined = Plan(chain);
    for (auto label : chain.labels) Check(joined.statements[label.value].omit_label);
    Check(joined.statements[7].branch == ReadableBranch::kSharedStore &&
          joined.statements[20].branch == ReadableBranch::kSharedStore);
    Check(joined.statements[13].join_next && joined.statements[14].join_previous &&
          joined.statements[14].join_next && joined.statements[22].join_previous);
    const auto single = Print(chain);
    Check(single.find("break;") != std::string::npos && single.find("break;") == single.rfind("break;"));
    Check(single.find("exit") == std::string::npos && single.find(" = null;") != std::string::npos &&
          single.find(" = null;") == single.rfind(" = null;"));
    chain.expressions[10].expression = TreeLiteral{IntegerLiteral{7}};
    Check(Plan(chain).statements[2].branch != ReadableBranch::kMatchScope);
  }
  {
    // Two references to the inner label and a third to its parent.
    // All three conditions reach the same post-loop value.
    auto multi = t;
    multi.scopes.push_back({ScopeKind::kBlock,ScopeId{5}});
    multi.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    multi.children.insert(multi.children.begin()+13,StmtId{19});
    multi.children.push_back({21});
    multi.statements[12].statement = BlockStmt{{5},11,3};
    multi.statements[15].statement = BlockStmt{{6},14,1};
    multi.statements[16].statement = BlockStmt{{7},15,1};
    multi.statements.insert(multi.statements.end(),{
        {IfStmt{{10},{20},{}},{0}}, {BlockStmt{{8},16,1},{0}}, {BreakStmt{{6},LabelId{2}},{0}}});
    const auto combined = Plan(multi);
    for (auto label : multi.labels) Check(combined.statements[label.value].omit_label);
    Check(combined.statements[17].branch == ReadableBranch::kMatchBreak &&
          combined.statements[18].branch == ReadableBranch::kMatchBreak &&
          combined.statements[21].branch == ReadableBranch::kMatchBreak);
    const auto all = Print(multi);
    Check(all.find("exit") == std::string::npos && all.find(" || ") < all.rfind(" || ") &&
          all.find("break;") != std::string::npos && all.find("break;") == all.rfind("break;"));
    auto values = multi;
    values.expressions[3].expression = TreeLiteral{IntegerLiteral{33}};
    values.expressions[5].expression = TreeLiteral{IntegerLiteral{11}};
    values.expressions[7].expression = TreeLiteral{IntegerLiteral{22}};
    // A, B, A cannot share one occurrence of A without reordering B.
    Check(Plan(values).statements[2].branch != ReadableBranch::kSelectionScope);
    values.children[12] = StmtId{19};
    values.children[13] = StmtId{14};
    const auto selected = Plan(values);
    Check(selected.statements[2].branch == ReadableBranch::kSelectionScope &&
          selected.statements[13].join_next && selected.statements[19].join_previous &&
          !selected.statements[19].join_next && !selected.statements[14].join_previous);
    const auto choices = Print(values);
    Check(choices.find("exit") == std::string::npos && choices.find(" || ") < choices.find(" = 11;") &&
          choices.find(" = 11;") == choices.rfind(" = 11;") && choices.find(" = 11;") < choices.find(" = 22;") &&
          choices.find(" = 22;") < choices.find(" ?? 33;") && choices.find(" ?? 33;") != std::string::npos);
    // One extra loop on just one path prevents publishing the whole group.
    multi.scopes.push_back({ScopeKind::kBlock,ScopeId{8}});
    multi.children[16] = StmtId{22};
    multi.children.push_back({21});
    multi.statements.push_back({LoopStmt{{23},{}},{0}});
    multi.statements.push_back({BlockStmt{{9},17,1},{0}});
    const auto mixed = Plan(multi);
    Check(mixed.statements[2].branch != ReadableBranch::kMatchScope &&
          mixed.statements[21].branch != ReadableBranch::kMatchBreak);
  }
  {
    auto choice = t;
    choice.texts = {u"unknown",u"wifi",u""};
    choice.expressions[3].expression = TreeLiteral{TextId{0}};
    choice.expressions[5].expression = TreeLiteral{TextId{1}};
    choice.expressions[7].expression = TreeLiteral{TextId{2}};
    {
      // Two sibling loops select distinct literals. An empty string is
      // a real hit, so a truthiness check would incorrectly keep searching.
      auto siblings = choice;
      siblings.scopes.push_back({ScopeKind::kBlock,ScopeId{5}});
      siblings.scopes.push_back({ScopeKind::kBlock,ScopeId{5}});
      siblings.scopes[6].parent = ScopeId{8};
      siblings.scopes[7].parent = ScopeId{9};
      siblings.expressions.push_back({SymbolExpr{{0}},{0}});
      siblings.expressions.push_back({SymbolExpr{{0}},{0}});
      siblings.children[11] = {19};
      siblings.children[12] = {21};
      siblings.children.insert(siblings.children.end(),{{13},{14}});
      siblings.statements.insert(siblings.statements.end(),{
          {ForOfStmt{{10},{0},{20},ForOfBinding::kAssignment,{}},{0}}, {BlockStmt{{8},15,1},{0}},
          {ForOfStmt{{11},{0},{22},ForOfBinding::kAssignment,{}},{0}}, {BlockStmt{{9},16,1},{0}}});
      const auto paths = Plan(siblings);
      Check(paths.statements[19].branch == ReadableBranch::kPropagateSelection &&
            paths.statements[21].branch == ReadableBranch::kPropagateSelection);
      const auto code = Print(siblings);
      Check(code.find("exit") == std::string::npos && code.find(" !== void 0") < code.rfind("for (") &&
            code.rfind("for (") < code.rfind(" !== void 0") && code.rfind(" !== void 0") < code.find(" ?? ") &&
            code.find(" ?? ") != std::string::npos);
    }
    const auto selection = Plan(choice);
    Check(selection.statements[2].branch == ReadableBranch::kSelectionScope &&
          selection.statements[10].branch == ReadableBranch::kSelectionStore);
    Check(selection.statements[17].branch == ReadableBranch::kSelectLiteral &&
          selection.statements[18].branch == ReadableBranch::kSelectLiteral &&
          selection.continuation[17] == StmtId{7} && selection.continuation[18] == StmtId{5});
    const auto verify = [&](std::string_view left, std::string_view right, std::string_view fallback) {
      const auto text = Print(choice);
      Check(text.find("exit") == std::string::npos && text.find(" || ") == std::string::npos);
      std::ostringstream out;
      const auto printed = PrintFunctionTree(choice,out);
      Check(std::holds_alternative<PrintedFunction>(printed) && out.str() == text);
      const auto& result = std::get<PrintedFunction>(printed);
      const auto span = [&](unsigned id) {
        const auto range = result.expressions[id];
        Check(result.expression_extents[id] == GeneratedExtent::kSpan && range.end <= text.size());
        return text.substr(range.begin,range.end-range.begin);
      };
      Check(span(5) == left && span(7) == right && span(3) == fallback);
      Check(result.expressions[5].end < text.find("break;") &&
            text.find("break;") < result.expressions[7].begin &&
            result.expressions[7].end < text.rfind("break;") &&
            text.rfind("break;") < result.expressions[4].begin &&
            text.find(" ?? ") < result.expressions[3].begin);
      Check(span(4).find(" ?? ") != std::string::npos &&
            result.expression_extents[6] == GeneratedExtent::kBoundary &&
            result.expression_extents[8] == GeneratedExtent::kBoundary);
    };
    verify("\"wifi\"","\"\"","\"unknown\"");
    choice.expressions[3].expression = TreeLiteral{IntegerLiteral{32}};
    choice.expressions[5].expression = TreeLiteral{IntegerLiteral{11}};
    choice.expressions[7].expression = TreeLiteral{IntegerLiteral{0}};
    verify("11","0","32");
    choice.expressions[3].expression = TreeLiteral{BooleanLiteral{true}};
    choice.expressions[5].expression = TreeLiteral{BooleanLiteral{true}};
    choice.expressions[7].expression = TreeLiteral{BooleanLiteral{false}};
    verify("true","false","true");
    choice.expressions[7].expression = TreeLiteral{NullLiteral{}};
    Check(Plan(choice).statements[2].branch != ReadableBranch::kSelectionScope);
    choice.expressions[7].expression = TreeLiteral{BooleanLiteral{false}};
    std::get<AssignmentExpr>(choice.expressions[4].expression).target = SymbolTarget{{0}};
    Check(Plan(choice).statements[2].branch != ReadableBranch::kSelectionScope);
  }
  // A different value or storage projection cannot be treated as the same hit.
  t.expressions[7].expression = TreeLiteral{BooleanLiteral{false}};
  Check(Plan(t).statements[7].branch != ReadableBranch::kSharedStore);
  t.expressions[7].expression = TreeLiteral{NullLiteral{}};
  Inputs projected(t);
  projected.b.replacements[5] = ExprId{1};
  Check(BuildReadableStatements(t,projected.b,projected.n,projected.l,nullptr)
        .statements[7].branch != ReadableBranch::kSharedStore);
}
void CheckSharedStoreExit() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U,4U,4U,5U,5U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.names = {u"result",u"other"};
  t.symbols = {{{1},{0},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}},
               {{1},{1},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}}};
  t.labels = {{1},{2},{3}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}}, {TreeLiteral{BooleanLiteral{false}},{0}},
      {TreeLiteral{NullLiteral{}},{0}}, {AssignmentExpr{SymbolTarget{{0}},{2}},{0}},
      {TreeLiteral{NullLiteral{}},{0}}, {AssignmentExpr{SymbolTarget{{0}},{4}},{0}},
      {SymbolExpr{{0}},{0}}};
  t.children = {{17},{18},{1},{19},{20},{2},{4},{3},{21},{5},{6},{7},{10},{11},{12},{14},{15}};
  t.statements = {{BlockStmt{{1},0,5},{0}},
      {BlockStmt{{2},5,2,LabelId{0}},{0}}, {BlockStmt{{3},7,3,LabelId{1}},{0}},
      {BlockStmt{{4},10,2,LabelId{2}},{0}}, {ExpressionStmt{{5}},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}, {TryStmt{{8},{},StmtId{9}},{0}}, {DebuggerStmt{},{0}},
      {BlockStmt{{5},12,2},{0}}, {BlockStmt{{6},14,1},{0}},
      {IfStmt{{0},{13},{}},{0}}, {IfStmt{{1},{16},{}},{0}}, {DebuggerStmt{},{0}},
      {BlockStmt{{7},15,1},{0}}, {BreakStmt{{2},LabelId{1}},{0}},
      {BreakStmt{{3},LabelId{2}},{0}}, {BlockStmt{{8},16,1},{0}},
      {DeclarationStmt{{0},{}},{0}}, {DeclarationStmt{{1},{}},{0}}, {DebuggerStmt{},{0}},
      {ReturnStmt{ExprId{6}},{0}}, {ExpressionStmt{{3}},{0}}};
  const auto plan = Plan(t);
  Check(plan.statements[21].branch == ReadableBranch::kSharedStore);
  Check(plan.statements[5].omit_break && plan.statements[1].omit_label);
  Check(plan.statements[3].omit_label && plan.continuation[15] == StmtId{2});
  Check(!plan.match_binding && !plan.statements[2].omit_label);
  const auto text = Print(t);
  const auto store = text.find(" = null;");
  Check(text.find("finally") < store && store != std::string::npos && store == text.rfind(" = null;"));

  auto wrapped = t;
  wrapped.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  wrapped.scopes[3].parent = ScopeId{9};
  wrapped.children.push_back({22});
  wrapped.statements[1].statement = BlockStmt{{2},17,1,LabelId{0}};
  wrapped.statements.push_back({BlockStmt{{9},5,2},{0}});
  Check(Plan(wrapped).statements[21].branch == ReadableBranch::kSharedStore);
  wrapped.children.push_back({23});
  wrapped.statements.push_back({DebuggerStmt{},{0}});
  std::get<BlockStmt>(wrapped.statements[1].statement).child_count = 2;
  Check(Plan(wrapped).statements[21].branch != ReadableBranch::kSharedStore);

  const auto rejected = [&] {
    return Plan(t).statements[21].branch != ReadableBranch::kSharedStore;
  };
  t.expressions[4].expression = TreeLiteral{BooleanLiteral{false}};
  Check(rejected());
  t.expressions[4].expression = TreeLiteral{NullLiteral{}};
  std::get<AssignmentExpr>(t.expressions[5].expression).target = SymbolTarget{{1}};
  Check(rejected());
  std::get<AssignmentExpr>(t.expressions[5].expression).target = SymbolTarget{{0}};
  Inputs projected(t);
  projected.b.replacements[4] = ExprId{0};
  Check(BuildReadableStatements(t,projected.b,projected.n,projected.l,nullptr).statements[21].branch !=
        ReadableBranch::kSharedStore);
  // The extra operation executes only on the outer path.
  t.children.insert(t.children.begin()+6,StmtId{22});
  t.statements.push_back({DebuggerStmt{},{0}});
  std::get<BlockStmt>(t.statements[1].statement).child_count = 3;
  for (unsigned i : {2U,3U,8U,9U,13U,16U}) ++std::get<BlockStmt>(t.statements[i].statement).first_child;
  Check(rejected());
}
void CheckForwardedExits() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U,4U,4U,5U,5U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{1},{2},{3}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}}};
  t.children = {{1},{2},{4},{3},{5},{6},{7},{10},{11},{12},{14},{15}};
  t.statements = {{BlockStmt{{1},0,1},{0}},
      {BlockStmt{{2},1,2,LabelId{0}},{0}}, {BlockStmt{{3},3,2,LabelId{1}},{0}},
      {BlockStmt{{4},5,2,LabelId{2}},{0}}, {DebuggerStmt{},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}, {TryStmt{{8},{},StmtId{9}},{0}}, {DebuggerStmt{},{0}},
      {BlockStmt{{5},7,2},{0}}, {BlockStmt{{6},9,1},{0}},
      {IfStmt{{0},{13},{}},{0}}, {IfStmt{{1},{16},{}},{0}}, {DebuggerStmt{},{0}},
      {BlockStmt{{7},10,1},{0}}, {BreakStmt{{2},LabelId{1}},{0}},
      {BreakStmt{{3},LabelId{2}},{0}}, {BlockStmt{{8},11,1},{0}}};
  const auto plan = Plan(t);
  Check(plan.statements[15].branch == ReadableBranch::kForwardExit);
  Check(plan.continuation[15] == StmtId{1} && plan.statements[3].omit_label);
  Check(!plan.statements[1].omit_label && !plan.statements[5].omit_break);
  const auto text = Print(t);
  Check(text.find("finally") != std::string::npos && text.find("exit2") == std::string::npos);
  {
    // Both exits have already left the same try/finally. Execute the
    // member access, argument read, call and return once on either path.
    auto copies = t;
    copies.names = {u"cleanup",u"key"};
    copies.children = {{1},{2},{17},{4},{3},{18},{5},{6},{7},{10},{11},{12},{14},{15}};
    // Statement 5 becomes a return. Retire its now-unused destination
    // and keep the two remaining labels and break references aligned.
    copies.labels = {{2},{3}};
    copies.statements[1].statement = BlockStmt{{2},1,3};
    copies.statements[2].statement = BlockStmt{{3},4,3,LabelId{0}};
    std::get<BlockStmt>(copies.statements[3].statement).label = LabelId{1};
    copies.statements[14].statement = BreakStmt{{2},LabelId{0}};
    copies.statements[15].statement = BreakStmt{{3},LabelId{1}};
    for (unsigned i : {3U,8U,9U,13U,16U})
      std::get<BlockStmt>(copies.statements[i].statement).first_child += 2;
    for (unsigned j : {0U,1U}) {
      const auto base = 2+6*j;
      copies.expressions.insert(copies.expressions.end(),{
          {ThisExpr{{0}},{0}}, {MemberExpr{{base},NameId{0}},{0}},
          {ThisExpr{{0}},{0}}, {MemberExpr{{base+2},NameId{1}},{0}},
          {CallExpr{{base+1},{j,1},CallReference::kMember},{0}},
          {TreeLiteral{BooleanLiteral{false}},{0}}});
      copies.arguments.push_back({base+3});
      copies.statements.push_back({ExpressionStmt{{base+4}},{0}});
      copies.statements[4+j].statement = ReturnStmt{ExprId{base+5}};
    }
    const auto shared = Plan(copies);
    Check(shared.statements[18].branch == ReadableBranch::kSharedCompletion &&
          shared.statements[5].branch == ReadableBranch::kSharedCompletion &&
          shared.statements[3].omit_label && shared.continuation[15] == StmtId{2});
    const auto printed = Print(copies);
    const auto call = printed.find("this.cleanup(this.key)");
    Check(call != std::string::npos && printed.rfind("this.cleanup(this.key)") == call &&
          printed.find("finally") < call);
    const auto reject = [](const FunctionTree& tree) {
      Check(Plan(tree).statements[18].branch != ReadableBranch::kSharedCompletion);
    };
    auto different = copies;
    different.expressions[8].expression = TreeLiteral{NullLiteral{}};
    reject(different);
    different = copies;
    std::get<MemberExpr>(different.expressions[11].expression).key = NameId{0};
    reject(different);
    different = copies;
    std::get<CallExpr>(different.expressions[12].expression).reference = CallReference::kValue;
    reject(different);
    different = copies;
    different.expressions[13].expression = TreeLiteral{BooleanLiteral{true}};
    reject(different);
    different = copies;
    different.children.insert(different.children.begin()+2,StmtId{19});
    different.statements.push_back({DebuggerStmt{},{0}});
    ++std::get<BlockStmt>(different.statements[1].statement).child_count;
    for (unsigned i : {2U,3U,8U,9U,13U,16U})
      ++std::get<BlockStmt>(different.statements[i].statement).first_child;
    reject(different);
    Inputs projected(copies);
    projected.b.replacements[10] = ExprId{0};
    Check(BuildReadableStatements(copies,projected.b,projected.n,projected.l,nullptr)
              .statements[18].branch != ReadableBranch::kSharedCompletion);
  }
  {
    // The middle label is reached both from the protected region and
    // from the synthetic end of the debugger moved into the inner arm.
    // Both transfers must be threaded to the same live outer label.
    auto moved = t;
    moved.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    moved.scopes.push_back({ScopeKind::kBlock,ScopeId{9}});
    moved.scopes.push_back({ScopeKind::kBlock,ScopeId{10}});
    moved.scopes[5].parent = ScopeId{9};
    moved.scopes[6].parent = ScopeId{9};
    moved.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    moved.labels.push_back({17});
    moved.children[5] = StmtId{17};
    moved.children.insert(moved.children.end(),{{6},{18},{23},{19},{21},{22}});
    moved.statements.insert(moved.statements.end(),{
        {BlockStmt{{9},12,3,LabelId{3}},{0}}, {BlockStmt{{10},15,1},{0}},
        {IfStmt{{2},{20},{}},{0}}, {BlockStmt{{11},16,2},{0}}, {DebuggerStmt{},{0}},
        {BreakStmt{{17},LabelId{3}},{0}}, {ReturnStmt{},{0}}});
    const auto threaded = Plan(moved);
    Check(threaded.statements[3].branch == ReadableBranch::kDetachedForward &&
          threaded.statements[3].omit_label && threaded.continuation[3] == StmtId{1});
    Check(threaded.statements[15].branch == ReadableBranch::kForwardExit &&
          threaded.continuation[15] == StmtId{1});
    const auto output = Print(moved);
    Check(output.find("exit2") == std::string::npos && output.find("finally") != std::string::npos &&
          output.find("break exit0;") < output.rfind("break exit0;"));
    // With an intervening sibling the synthetic jump must still reach
    // the original join, otherwise that effect would be skipped.
    moved.children.insert(moved.children.begin()+4,StmtId{24});
    moved.statements.push_back({DebuggerStmt{},{0}});
    std::get<BlockStmt>(moved.statements[2].statement).child_count = 3;
    for (unsigned i : {3U,8U,9U,13U,16U,17U,18U,20U})
      ++std::get<BlockStmt>(moved.statements[i].statement).first_child;
    const auto split = Plan(moved);
    Check(split.statements[3].branch == ReadableBranch::kDetached && !split.statements[3].omit_label);
  }
  {
    // A redundant final break has already been elided. The other
    // source can still forward, but normal completion needs statement 5.
    auto partial = t;
    partial.children.insert(partial.children.begin()+7,StmtId{17});
    partial.statements.push_back({BreakStmt{{3},LabelId{2}},{0}});
    std::get<BlockStmt>(partial.statements[3].statement).child_count = 3;
    for (unsigned i : {8U,9U,13U,16U}) ++std::get<BlockStmt>(partial.statements[i].statement).first_child;
    const auto forwarded = Plan(partial);
    Check(forwarded.statements[17].omit_break && forwarded.statements[3].omit_label &&
          forwarded.statements[15].branch == ReadableBranch::kForwardExit &&
          forwarded.continuation[15] == StmtId{1} && !forwarded.statements[5].omit_break);
    const auto printed = Print(partial);
    Check(printed.find("exit2") == std::string::npos && printed.find("finally") < printed.rfind("break exit") &&
          printed.rfind("break exit") != std::string::npos);
    // A guard, unlike an explicit omitted break, consumes the entire arm.
    // Its original transfer must not be charged against the label again.
    partial.children = {{1},{2},{4},{3},{5},{18},{6},{7},{10},{11},{12},{14},{15},{17}};
    partial.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    partial.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    partial.statements.push_back({IfStmt{{2},{19},{}},{0}});
    partial.statements.push_back({BlockStmt{{9},13,1},{0}});
    const auto guarded = Plan(partial);
    Check(guarded.statements[18].branch == ReadableBranch::kGuardSuffix &&
          guarded.statements[17].branch != ReadableBranch::kForwardExit &&
          guarded.statements[15].branch == ReadableBranch::kForwardExit &&
          guarded.statements[3].omit_label && !guarded.statements[5].omit_break);
    partial.statements[7].statement = ReturnStmt{};
    const auto bypass = Plan(partial);
    Check(bypass.statements[3].omit_label && !bypass.statements[5].omit_break);
    const auto normal = Print(partial);
    Check(normal.find("exit2") == std::string::npos && normal.find("return;") < normal.rfind("break exit") &&
          normal.rfind("break exit") != std::string::npos);
  }
  {
    // Three labelled blocks end together. Redirect both inner exits,
    // preserving the finalizer and the return on normal completion.
    auto tails = t;
    tails.children = {{1},{2},{3},{6},{7},{10},{11},{5},{12},{4},{14},{15}};
    tails.statements[1].statement = BlockStmt{{2},1,1,LabelId{0}};
    tails.statements[2].statement = BlockStmt{{3},2,1,LabelId{1}};
    tails.statements[3].statement = BlockStmt{{4},3,2,LabelId{2}};
    tails.expressions.push_back({TreeLiteral{IntegerLiteral{42}},{0}});
    tails.statements[7].statement = ReturnStmt{ExprId{2}};
    tails.statements[8].statement = BlockStmt{{5},5,3};
    tails.statements[9].statement = BlockStmt{{6},8,2};
    const auto grouped = Plan(tails);
    Check(grouped.statements[2].omit_label && grouped.statements[3].omit_label);
    Check(!grouped.statements[2].omit_break && !grouped.statements[3].omit_break);
    Check(grouped.continuation[14] == StmtId{1} && grouped.continuation[15] == StmtId{1});
    const auto output = Print(tails);
    Check(output.find("exit0:") != std::string::npos && output.find("exit1") == std::string::npos &&
          output.find("exit2") == std::string::npos && output.find("finally") < output.find("return 42;") &&
          output.find("return 42;") != std::string::npos);
    // A final conditional is transparent only on the arm that
    // actually reaches the label. Never bypass an enclosing finalizer.
    auto wrapped = tails;
    wrapped.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    wrapped.scopes[4].parent = ScopeId{9};
    wrapped.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    wrapped.children[2] = StmtId{17};
    wrapped.children.push_back({3});
    wrapped.statements.push_back({IfStmt{{3},{18},{}},{0}});
    wrapped.statements.push_back({BlockStmt{{9},12,1},{0}});
    const auto conditional = Plan(wrapped);
    Check(conditional.statements[3].omit_label && conditional.continuation[15] == StmtId{1});
    wrapped.expressions.pop_back();
    wrapped.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    wrapped.children.push_back({20});
    wrapped.statements[17].statement = TryStmt{{18},{},StmtId{19}};
    wrapped.statements.push_back({BlockStmt{{10},13,1},{0}});
    wrapped.statements.push_back({DebuggerStmt{},{0}});
    const auto protected_tail = Plan(wrapped);
    Check(!protected_tail.statements[3].omit_label &&
          protected_tail.statements[15].branch != ReadableBranch::kForwardExit);
    // The root can have a larger label ID than the forwarders.
    std::swap(tails.labels[0],tails.labels[2]);
    std::get<BlockStmt>(tails.statements[1].statement).label = LabelId{2};
    std::get<BlockStmt>(tails.statements[3].statement).label = LabelId{0};
    std::get<BreakStmt>(tails.statements[5].statement).label = LabelId{2};
    std::get<BreakStmt>(tails.statements[15].statement).label = LabelId{0};
    const auto reversed = Plan(tails);
    Check(reversed.continuation[14] == StmtId{1} && reversed.continuation[15] == StmtId{1});
    // A visible sibling splits the destinations again.
    tails.children.insert(tails.children.begin()+2,StmtId{17});
    tails.statements.push_back({DebuggerStmt{},{0}});
    std::get<BlockStmt>(tails.statements[1].statement).child_count = 2;
    for (unsigned i : {2U,3U,8U,9U,13U,16U}) ++std::get<BlockStmt>(tails.statements[i].statement).first_child;
    const auto split = Plan(tails);
    Check(!split.statements[2].omit_label && split.continuation[15] == StmtId{2});
  }
  // With no normal completion the forwarding jump would itself be dead.
  t.statements[7].statement = ReturnStmt{};
  Check(Plan(t).statements[5].omit_break);
  // A live operation between the two edges prevents bypassing the join.
  t.statements[7].statement = DebuggerStmt{};
  t.children.insert(t.children.begin() + 4, StmtId{17});
  t.statements.push_back({DebuggerStmt{},{0}});
  std::get<BlockStmt>(t.statements[2].statement).child_count = 3;
  for (unsigned i : {3U,8U,9U,13U,16U}) ++std::get<BlockStmt>(t.statements[i].statement).first_child;
  Check(Plan(t).statements[15].branch != ReadableBranch::kForwardExit);
  t.statements[17].statement = ExpressionStmt{{0}};
  Inputs gap(t);
  gap.b.omitted[17] = true;
  const auto projected = [&] { return BuildReadableStatements(t,gap.b,gap.n,gap.l,nullptr); };
  const auto redirected = projected();
  Check(redirected.statements[15].branch == ReadableBranch::kForwardExit &&
        redirected.continuation[15] == StmtId{1});
  t.statements[7].statement = ReturnStmt{};
  Check(projected().statements[5].omit_break);
  gap.l.initializer_owners[17] = StmtId{1};
  Check(projected().statements[15].branch != ReadableBranch::kForwardExit);
}
void CheckLoopJoin() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U}) t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{3}};
  t.children = {{1},{3},{4},{5},{6},{8},{9}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {LoopStmt{{2},{}},{0}},
      {BlockStmt{{2},1,2},{0}}, {BlockStmt{{3},3,2,LabelId{0}},{0}},
      {BreakStmt{{1},{}},{0}}, {IfStmt{{0},{7},{}},{0}}, {ContinueStmt{{1},{}},{0}},
      {BlockStmt{{4},5,2},{0}}, {DebuggerStmt{},{0}}, {BreakStmt{{3},LabelId{0}},{0}}};
  const auto plan = Plan(t);
  Check(plan.statements[9].branch == ReadableBranch::kBreakAtJoin);
  Check(plan.statements[3].omit_label && plan.statements[4].omit_break);
  const auto text = Print(t);
  Check(text.find("exit") == std::string::npos && text.find("break;") != std::string::npos);
  t.statements[6].statement = DebuggerStmt{};
  Check(!Plan(t).statements[4].omit_break);
}
void CheckSharedLoopExit() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U,4U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{1}};
  t.children = {{1},{2},{3},{4},{5},{7},{8},{10}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,2,LabelId{0}},{0}},
      {BlockStmt{{3},3,2},{0}}, {DebuggerStmt{},{0}}, {LoopStmt{{6},{}},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}, {BlockStmt{{4},5,2},{0}},
      {IfStmt{{0},{9},{}},{0}}, {DebuggerStmt{},{0}}, {BlockStmt{{5},7,1},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}};
  const auto shared = Plan(t);
  Check(shared.statements[10].branch == ReadableBranch::kLoopExit);
  Check(!shared.statements[5].omit_break && !shared.statements[1].omit_label);
  const auto output = Print(t);
  const auto outer = output.find("break exit");
  Check(output.find("break;") < outer && outer != std::string::npos && outer == output.rfind("break exit"));
  // A call or any other effect on exhaustion cannot run on early exit.
  t.children.insert(t.children.begin()+4,StmtId{11});
  t.statements.push_back({DebuggerStmt{},{0}});
  t.statements[2].statement = BlockStmt{{3},3,3};
  t.statements[6].statement = BlockStmt{{4},6,2};
  t.statements[9].statement = BlockStmt{{5},8,1};
  Check(Plan(t).statements[10].branch != ReadableBranch::kLoopExit);
}
void CheckNestedLoopCompletion() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U,4U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{1}};
  t.children = {{1},{2},{3},{5},{7},{8},{10}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}}};
  t.statements = {{BlockStmt{{1},0,2},{0}}, {BlockStmt{{2},2,1,LabelId{0}},{0}},
      {DebuggerStmt{},{0}}, {IfStmt{{0},{4},{}},{0}}, {BlockStmt{{3},3,1},{0}},
      {LoopStmt{{6},{}},{0}}, {BlockStmt{{4},4,2},{0}}, {IfStmt{{1},{9},{}},{0}},
      {DebuggerStmt{},{0}}, {BlockStmt{{5},6,1},{0}}, {BreakStmt{{1},LabelId{0}},{0}}};
  const auto plan = Plan(t);
  Check(plan.statements[10].branch == ReadableBranch::kLoopExit && plan.statements[1].omit_label);
  const auto output = Print(t);
  Check(output.find("exit") == std::string::npos && output.find("break;") < output.find("debugger;"));
  // The inner jump must still skip a sibling on loop exhaustion.
  t.children.insert(t.children.begin()+4,StmtId{11});
  t.statements.push_back({DebuggerStmt{},{0}});
  t.statements[4].statement = BlockStmt{{3},3,2};
  t.statements[6].statement = BlockStmt{{4},5,2};
  t.statements[9].statement = BlockStmt{{5},7,1};
  Check(Plan(t).statements[10].branch != ReadableBranch::kLoopExit);
}
void CheckProtectedLoopCompletion() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U,3U,4U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{3}};
  t.children = {{1},{3},{4},{5},{8},{9},{11}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {LoopStmt{{2},{}},{0}},
      {BlockStmt{{2},1,1},{0}}, {BlockStmt{{3},2,2,LabelId{0}},{0}},
      {TryStmt{{6},{},StmtId{7}},{0}}, {DebuggerStmt{},{0}},
      {BlockStmt{{4},4,1},{0}}, {BlockStmt{{5},5,1},{0}},
      {IfStmt{{0},{10},{}},{0}}, {DebuggerStmt{},{0}},
      {BlockStmt{{6},6,1},{0}}, {BreakStmt{{3},LabelId{0}},{0}}};
  const auto implicit = Plan(t);
  Check(implicit.statements[3].omit_label && implicit.statements[11].branch == ReadableBranch::kContinue);
  const auto output = Print(t);
  const auto jump = output.find("continue;");
  const auto cleanup = output.find("finally");
  const auto first = output.find("debugger;");
  const auto last = output.rfind("debugger;");
  Check(output.find("exit") == std::string::npos && jump < cleanup && cleanup < first && first < last);

  // An explicit iteration tail can already have been elided. Its
  // destination is still available to breaks earlier in the body.
  t.children.insert(t.children.begin()+2,StmtId{12});
  for (unsigned id : {3U,6U,7U,10U}) ++std::get<BlockStmt>(t.statements[id].statement).first_child;
  std::get<BlockStmt>(t.statements[2].statement).child_count = 2;
  t.statements.push_back({ContinueStmt{{1},{}},{0}});
  {
    auto projected = t;
    projected.statements[12].statement = ExpressionStmt{{1}};
    projected.expressions.push_back({TreeLiteral{IntegerLiteral{1}},{0}});
    Inputs input(projected);
    auto& loops = input.l;
    loops.conditions.resize(projected.statements.size());
    loops.transitions.resize(projected.statements.size());
    loops.conditions[1] = LoopConditionSyntax{0,{},{2}};
    loops.transitions[1] = LoopTransitionSyntax{{2},1,2};
    const auto continued = [&] {
      const auto plan = BuildReadableStatements(projected,input.b,input.n,loops,nullptr);
      return plan.statements[11].branch == ReadableBranch::kContinue;
    };
    Check(!continued());
    loops.tail_starts[2] = 1;
    Check(continued());
    loops.transitions[1]->block = StmtId{3};
    Check(!continued());
    loops.transitions[1]->block = StmtId{2};
    loops.transitions[1]->first = 0;
    Check(!continued());
  }
  const auto explicit_tail = Plan(t);
  Check(explicit_tail.statements[12].omit_continue &&
        explicit_tail.statements[11].branch == ReadableBranch::kContinue);
  t.statements[12].statement = BreakStmt{{1},{}};
  Check(Plan(t).statements[11].branch == ReadableBranch::kBreakAtJoin);
  // A switch intercepts a bare break but does not intercept continue.
  auto cases = t;
  cases.statements[4].statement = SwitchStmt{{6},{},true};
  cases.statements[8].statement = SwitchCaseStmt{ExprId{0},{10}};
  cases.children = {{1},{3},{12},{7},{4},{5},{8},{9},{11}};
  cases.statements[3].statement = BlockStmt{{3},3,3,LabelId{0}};
  cases.statements[6].statement = BlockStmt{{4},6,1};
  cases.statements[7].statement = BlockStmt{{5},7,1};
  cases.statements[10].statement = BlockStmt{{6},8,1};
  Check(Plan(cases).statements[11].branch != ReadableBranch::kBreakAtJoin);
  cases.statements[12].statement = ContinueStmt{{1},{}};
  Check(Plan(cases).statements[11].branch == ReadableBranch::kContinue);
  // A following loop is not an enclosing iteration.
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  t.statements[12].statement = LoopStmt{{13},{}};
  t.statements.push_back({BlockStmt{{7},8,0},{0}});
  Check(Plan(t).statements[11].branch != ReadableBranch::kContinue);
}
void CheckSearchCompletion() {
  auto t = Branch(0);
  t.names = {u"item"};
  t.symbols = {{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,
                NameEvidence::kSynthesized,{}}};
  t.parameters.push_back({{0},{}});
  for (unsigned parent : {1U,2U,3U,3U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{1}};
  t.children = {{1},{2},{4},{5},{8},{9}};
  t.expressions = {{SymbolExpr{{0}},{0}}, {SymbolExpr{{0}},{0}},
                   {TreeLiteral{NullLiteral{}},{0}},
                   {AssignmentExpr{SymbolTarget{{0}},{2}},{0}}};
  t.statements = {{BlockStmt{{1},0,1},{0}},
      {BlockStmt{{2},1,2,LabelId{0}},{0}},
      {ForOfStmt{{0},{0},{3},ForOfBinding::kAssignment,{}},{0}},
      {BlockStmt{{3},3,1},{0}}, {ExpressionStmt{{3}},{0}},
      {IfStmt{{1},{6},StmtId{7}},{0}},
      {BlockStmt{{4},4,1},{0}}, {BlockStmt{{5},5,1},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}, {BreakStmt{{1},LabelId{0}},{0}}};
  const auto plan = Plan(t);
  Check(plan.match_binding && plan.statements[1].omit_label);
  {
    // Adjacent hits short-circuit. The miss returns only after exhaustion;
    // the success continuation stays outside the iterator's close boundary.
    auto find = t;
    find.children = {{1},{2},{4},{11},{5},{10},{8},{9}};
    find.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
    find.expressions.push_back({SymbolExpr{{0}},{0}});
    find.statements[1].statement = BlockStmt{{2},1,3,LabelId{0}};
    find.statements[3].statement = BlockStmt{{3},4,2};
    find.statements[5].statement = IfStmt{{1},{6},{}};
    find.statements[6].statement = BlockStmt{{4},6,1};
    find.statements[7].statement = BlockStmt{{5},7,1};
    find.statements.push_back({IfStmt{{4},{7},{}},{0}});
    find.statements.push_back({ReturnStmt{ExprId{5}},{0}});
    const auto joined = Plan(find);
    Check(joined.statements[1].omit_label && joined.statements[5].branch == ReadableBranch::kSharedCondition &&
          joined.statements[5].join_next && joined.statements[10].join_previous);
    const auto search = Print(find);
    Check(search.find("exit") == std::string::npos && search.find(" || ") < search.find("break;") &&
          search.find("break;") == search.rfind("break;") && search.find("break;") < search.find("if (!matched") &&
          search.find("if (!matched") < search.find("return ") && search.find("return ") != std::string::npos);
    // Exhaustion performs a fallback assignment, then skips the shared
    // success action. Both hits must reach that action after loop close.
    auto paired = find;
    paired.expressions.pop_back();
    paired.labels.push_back({12});
    paired.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    paired.scopes[2].parent = ScopeId{6};
    paired.children[0] = StmtId{12};
    paired.children.insert(paired.children.end(),{{1},{13}});
    paired.statements[11].statement = BreakStmt{{12},LabelId{1}};
    paired.statements.push_back({BlockStmt{{6},8,2,LabelId{1}},{0}});
    paired.statements.push_back({DebuggerStmt{},{0}});
    const auto routed = Plan(paired);
    Check(routed.statements[1].omit_label && routed.statements[12].omit_label &&
          routed.statements[11].omit_break && routed.statements[1].branch == ReadableBranch::kSearchElse);
    const auto actions = Print(paired);
    Check(actions.find("exit") == std::string::npos && actions.find(" || ") < actions.find("break;") &&
          actions.find("break;") < actions.find("if (!matched") && actions.find("if (!matched") < actions.find(" = null;") &&
          actions.find(" = null;") < actions.find("} else {") && actions.find("} else {") < actions.find("debugger;") &&
          actions.find("debugger;") != std::string::npos);
    find.statements[11].statement = ThrowStmt{{5}};
    const auto raised = Print(find);
    Check(raised.find("if (!matched") < raised.find("throw ") && raised.find("throw ") != std::string::npos);
    auto gated = find;
    gated.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    gated.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    gated.scopes[3].parent = ScopeId{6};
    gated.children[1] = StmtId{12};
    gated.children.push_back({2});
    gated.statements.push_back({IfStmt{{6},{13},{}},{0}});
    gated.statements.push_back({BlockStmt{{6},8,1},{0}});
    const auto guarded = Print(gated);
    Check(guarded.find("exit") == std::string::npos && guarded.find("if (true)") < guarded.find("for (") &&
          guarded.find("for (") < guarded.find("if (!matched") && guarded.find("if (!matched") < guarded.find("throw "));
    // A visible operation between predicates must run on the first miss.
    find.children.insert(find.children.begin()+5,StmtId{12});
    find.statements.push_back({DebuggerStmt{},{0}});
    find.statements[3].statement = BlockStmt{{3},4,3};
    find.statements[6].statement = BlockStmt{{4},7,1};
    find.statements[7].statement = BlockStmt{{5},8,1};
    const auto separated = Print(find);
    Check(separated.find(" || ") == std::string::npos && separated.find("break;") < separated.find("debugger;") &&
          separated.find("debugger;") < separated.rfind("break;"));
  }
  {
    auto pair = t;
    pair.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    pair.scopes[4].parent = ScopeId{6};
    pair.scopes[5].parent = ScopeId{6};
    pair.expressions.push_back({SymbolExpr{{0}},{0}});
    pair.children[3] = StmtId{10};
    pair.children.push_back({5});
    pair.statements.push_back({ForOfStmt{{4},{0},{11},ForOfBinding::kAssignment,{}},{0}});
    pair.statements.push_back({BlockStmt{{6},6,1},{0}});
    const auto result = Plan(pair);
    Check(result.statements[1].omit_label && result.statements[2].branch == ReadableBranch::kMatchLoop &&
          result.statements[10].branch == ReadableBranch::kPropagateMatch);
    const auto loops = Print(pair);
    const auto outer = loops.find("if (matched");
    Check(loops.find("exit") == std::string::npos && loops.find("for (") < loops.rfind("for (") &&
          loops.rfind("for (") < loops.find("break;") && loops.find("break;") < outer &&
          outer < loops.rfind("break;") && loops.rfind("break;") < loops.find("if (!matched") &&
          loops.find("if (!matched") != std::string::npos);
    // Check the outcome immediately after the inner close, before
    // the outer body can execute its next side effect.
    pair.children.insert(pair.children.begin()+4,StmtId{12});
    pair.statements[3].statement = BlockStmt{{3},3,2};
    pair.statements[6].statement = BlockStmt{{4},5,1};
    pair.statements[7].statement = BlockStmt{{5},6,1};
    pair.statements[11].statement = BlockStmt{{6},7,1};
    pair.statements.push_back({DebuggerStmt{},{0}});
    const auto continued = Print(pair);
    Check(continued.find("exit") == std::string::npos &&
          continued.find("if (matched") < continued.rfind("break;") &&
          continued.rfind("break;") < continued.find("debugger;") &&
          continued.find("debugger;") < continued.find("if (!matched") &&
          continued.find("if (!matched") != std::string::npos);
    pair.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    pair.scopes[6].parent = ScopeId{7};
    pair.children[3] = StmtId{13};
    pair.children.push_back({10});
    pair.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    pair.statements.push_back({IfStmt{{5},{14},{}},{0}});
    pair.statements.push_back({BlockStmt{{7},8,1},{0}});
    const auto gated = Print(pair);
    Check(gated.find("exit") == std::string::npos && gated.find("if (true)") < gated.rfind("for (") &&
          gated.rfind("for (") < gated.find("if (matched") &&
          gated.find("if (matched") < gated.find("debugger;") && gated.find("debugger;") != std::string::npos);
    // A catch around the inner iteration can consume a close failure
    // and continue the search. Never leave a stale hit in that case.
    pair.expressions.pop_back();
    pair.names.push_back(u"error");
    pair.symbols.push_back({{8},{1},BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,
                            NameEvidence::kSynthesized,{}});
    pair.scopes.push_back({ScopeKind::kCatch,ScopeId{3}});
    pair.statements[13].statement = TryStmt{{14},CatchClause{{1},{15}},{}};
    pair.statements.push_back({BlockStmt{{8},9,0},{0}});
    const auto caught = Plan(pair);
    Check(!caught.statements[1].omit_label && caught.statements[10].branch != ReadableBranch::kPropagateMatch);
  }
  {
    // The final unconditional hit subsumes only the earlier break, never
    // its preceding effect. An intervening operation prevents sharing.
    auto common = t;
    common.scopes.pop_back();
    common.children = {{1},{2},{4},{5},{9},{7},{8}};
    common.statements[3].statement = BlockStmt{{3},3,2};
    common.statements[5].statement = IfStmt{{1},{6},{}};
    common.statements[6].statement = BlockStmt{{4},5,2};
    common.statements[7].statement = DebuggerStmt{};
    const auto reduced = Plan(common);
    Check(reduced.statements[8].omit_break && !reduced.statements[9].omit_break &&
          reduced.statements[9].branch == ReadableBranch::kMatchBreak);
    const auto printed = Print(common);
    Check(printed.find("debugger;") < printed.find("break;") &&
          printed.find("break;") != std::string::npos && printed.find("break;") == printed.rfind("break;"));
    common.children.insert(common.children.begin()+4,StmtId{10});
    common.statements.push_back({DebuggerStmt{},{0}});
    common.statements[3].statement = BlockStmt{{3},3,3};
    common.statements[6].statement = BlockStmt{{4},6,2};
    Check(!Plan(common).statements[8].omit_break);
  }
  // The visible fallback requires a match flag. An omitted expression
  // after the loop leaves the same successor for both labelled exits.
  auto tail = t;
  tail.statements[4].statement = ExpressionStmt{{2}};
  Inputs projected(tail);
  projected.b.omitted[4] = true;
  const auto direct = BuildReadableStatements(tail,projected.b,projected.n,projected.l,nullptr);
  Check(!direct.match_binding && direct.statements[1].omit_label);
  Check(direct.statements[8].branch == ReadableBranch::kLoopExit);
  Check(direct.statements[9].branch == ReadableBranch::kLoopExit);
  // A redundant transfer after the loop must not hide the same successor
  // from an earlier exit inside the loop.
  auto chain = tail;
  chain.expressions.resize(2);
  chain.statements[4].statement = BreakStmt{{1},LabelId{0}};
  const auto chained = Plan(chain);
  Check(chained.statements[4].omit_break && chained.statements[1].omit_label);
  Check(chained.statements[8].branch == ReadableBranch::kLoopExit);
  Check(chained.statements[9].branch == ReadableBranch::kLoopExit);
  Check(Print(chain).find("exit") == std::string::npos);
  {
    // A break still runs finally before iterator closing. A match flag
    // cannot be set speculatively because cleanup can override the break.
    auto guarded = chain;
    guarded.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    guarded.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    guarded.scopes[4].parent = ScopeId{6};
    guarded.scopes[5].parent = ScopeId{6};
    guarded.children[3] = StmtId{10};
    guarded.children.insert(guarded.children.end(), {{5},{13}});
    guarded.statements.insert(guarded.statements.end(), {
        {TryStmt{{11},{},StmtId{12}},{0}}, {BlockStmt{{6},6,1},{0}},
        {BlockStmt{{7},7,1},{0}}, {DebuggerStmt{},{0}}});
    const auto shortened = Plan(guarded);
    Check(shortened.statements[8].branch == ReadableBranch::kLoopExit &&
          shortened.statements[9].branch == ReadableBranch::kLoopExit);
    const auto text = Print(guarded);
    Check(text.find("exit") == std::string::npos && text.find("break;") < text.find("finally") &&
          text.find("finally") != std::string::npos);
    guarded.statements[4].statement = t.statements[4].statement;
    guarded.expressions = t.expressions;
    guarded.statements[13].statement = ContinueStmt{{2},{}};
    const auto overridden = Plan(guarded);
    Check(!overridden.match_binding && !overridden.statements[1].omit_label);
  }
  auto inverted = chain;
  inverted.children.erase(inverted.children.begin()+4);
  inverted.statements[6].statement = BlockStmt{{4},4,0};
  inverted.statements[7].statement = BlockStmt{{5},4,1};
  inverted.children[4] = StmtId{8};
  inverted.statements.pop_back();
  const auto folded = Plan(inverted);
  Check(folded.statements[5].branch == ReadableBranch::kInvert);
  Check(folded.statements[8].branch == ReadableBranch::kLoopExit);
  Check(Print(inverted).find("exit") == std::string::npos);
  Check(plan.statements[8].branch == ReadableBranch::kMatchBreak);
  Check(plan.statements[9].branch == ReadableBranch::kMatchBreak);
  const auto text = Print(t);
  Check(text.find("exit") == std::string::npos && text.find("if (!matched") != std::string::npos);
  auto nested = t;
  nested.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
  nested.children.push_back({8});
  nested.children[4] = {10};
  nested.statements.push_back({LoopStmt{{11},{}},{0}});
  nested.statements.push_back({BlockStmt{{6},6,1},{0}});
  Check(!Plan(nested).statements[1].omit_label);
  Inputs hidden(nested);
  hidden.b.omitted[4] = true;
  const auto crossed = BuildReadableStatements(nested,hidden.b,hidden.n,hidden.l,nullptr);
  Check(!crossed.statements[1].omit_label && crossed.statements[8].branch != ReadableBranch::kLoopExit);
}
void CheckFallthroughCases() {
  auto t = Branch(0);
  t.names = {u"kind"};
  t.symbols = {{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,
                NameEvidence::kSynthesized,{}}};
  t.parameters.push_back({{0},{}});
  for (unsigned parent : {1U,2U,3U,4U,5U,5U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  for (unsigned i = 0; i < 3; ++i) {
    t.expressions.push_back({SymbolExpr{{0}},{0}});
    t.expressions.push_back({TreeLiteral{IntegerLiteral{static_cast<int>(i)}},{0}});
    t.expressions.push_back({BinaryExpr{i ? analysis::BinaryOperator::kStrictEqual :
                                          analysis::BinaryOperator::kStrictNotEqual,
                                       {3*i},{3*i+1}},{0}});
  }
  t.labels = {{1},{2},{3}};
  t.children = {{1},{2},{4},{3},{5},{6},{7},{9},{10},{11},{13},{15}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,2,LabelId{0}},{0}},
      {BlockStmt{{3},3,2,LabelId{1}},{0}}, {BlockStmt{{4},5,2,LabelId{2}},{0}},
      {DebuggerStmt{},{0}}, {DebuggerStmt{},{0}}, {IfStmt{{2},{8},{}},{0}},
      {DebuggerStmt{},{0}}, {BlockStmt{{5},7,3},{0}},
      {IfStmt{{5},{12},{}},{0}}, {IfStmt{{8},{14},{}},{0}}, {BreakStmt{{1},LabelId{0}},{0}},
      {BlockStmt{{6},10,1},{0}}, {BreakStmt{{3},LabelId{2}},{0}},
      {BlockStmt{{7},11,1},{0}}, {BreakStmt{{2},LabelId{1}},{0}}};
  const auto text = Print(t);
  Check(text.find("switch (") != std::string::npos && text.find("exit") == std::string::npos);
  Check(text.find("break") == std::string::npos);
  std::size_t start = 0;
  for (unsigned i = 0; i < 3; ++i) {
    const auto label = text.find("case " + std::to_string(i) + ":", start);
    const auto action = text.find("debugger;", start);
    Check(label < action && action != std::string::npos);
    start = action + 1;
  }
  Inputs in(t);
  in.b.literals.resize(1);
  const auto folded = [&] {
    return BuildReadableStatements(t,in.b,in.n,in.l,nullptr).statements[1].branch ==
        ReadableBranch::kFallthroughCases;
  };
  Check(folded());
  {
    // All keys, including the first, have explicit positive edges.
    // The innermost label is the first landing, not a fourth action.
    auto direct = t;
    direct.scopes.push_back({ScopeKind::kBlock,ScopeId{5}});
    direct.labels.push_back({8});
    direct.expressions[2].expression = BinaryExpr{analysis::BinaryOperator::kStrictEqual,{0},{1}};
    direct.children = {{1},{2},{4},{3},{5},{8},{7},{6},{9},{10},{11},{13},{15},{17}};
    direct.statements[6].statement = IfStmt{{2},{16},{}};
    direct.statements[8].statement = BlockStmt{{5},7,4,LabelId{3}};
    direct.statements[12].statement = BlockStmt{{6},11,1};
    direct.statements[14].statement = BlockStmt{{7},12,1};
    direct.statements.push_back({BlockStmt{{8},13,1},{0}});
    direct.statements.push_back({BreakStmt{{8},LabelId{3}},{0}});
    const auto recovered = Print(direct);
    Check(recovered == text);
    // The first match and all subsequent matches reach the final
    // action naturally. Only the unmatched path terminates early.
    auto shared = direct;
    shared.labels = {{8},{2},{3}};
    shared.statements[17].statement = BreakStmt{{8},LabelId{0}};
    std::get<BlockStmt>(shared.statements[8].statement).label = LabelId{0};
    std::get<BlockStmt>(shared.statements[1].statement).label.reset();
    shared.expressions.push_back({TreeLiteral{IntegerLiteral{42}},{0}});
    for (bool throwing : {false,true}) {
      if (throwing) shared.statements[11].statement = ThrowStmt{{9}};
      else shared.statements[11].statement = ReturnStmt{ExprId{9}};
      const auto code = Print(shared);
      const auto terminal = throwing ? "throw 42;" : "return 42;";
      const auto final = code.find("case 2: {}");
      Check(code.find("exit") == std::string::npos && code.find("default:") < code.find(terminal) &&
            code.find(terminal) == code.rfind(terminal) && code.find(terminal) < code.find("case 0:") &&
            code.find("case 0:") < code.find("case 1:") && code.find("case 1:") < final &&
            final < code.rfind("debugger;") && code.find("break;") == std::string::npos);
    }
    // The first key now has two distinct outgoing links: another
    // key at the same landing and a terminating miss.
    auto grouped = shared;
    grouped.scopes.push_back({ScopeKind::kBlock,ScopeId{5}});
    grouped.expressions.push_back({SymbolExpr{{0}},{0}});
    grouped.expressions.push_back({TreeLiteral{IntegerLiteral{3}},{0}});
    grouped.expressions.push_back({BinaryExpr{analysis::BinaryOperator::kStrictEqual,{10},{11}},{0}});
    grouped.statements.push_back({IfStmt{{12},{19},{}},{0}});
    grouped.statements.push_back({BlockStmt{{9},15,1},{0}});
    grouped.statements.push_back({BreakStmt{{8},LabelId{0}},{0}});
    grouped.children.insert(grouped.children.begin()+8,StmtId{18});
    grouped.children.push_back({20});
    std::get<BlockStmt>(grouped.statements[8].statement).child_count++;
    for (unsigned id : {12U,14U,16U})
      std::get<BlockStmt>(grouped.statements[id].statement).first_child++;
    const auto labels = Print(grouped);
    Check(labels.find("default:") < labels.find("throw 42;") &&
          labels.find("throw 42;") < labels.find("case 0:") &&
          labels.find("case 0:") < labels.find("case 3:") &&
          labels.find("case 3:") < labels.find("debugger;") &&
          labels.find("debugger;") < labels.find("case 1:") &&
          labels.find("case 1:") < labels.find("case 2: {}") &&
          labels.find("case 2: {}") != std::string::npos);
    auto bypass = direct;
    bypass.statements[7].statement = BreakStmt{{1},LabelId{0}};
    bypass.statements[11].statement = ReturnStmt{};
    const auto separate = Print(bypass);
    Check(separate.find("default:") < separate.find("case 0:") &&
          separate.find("case 0:") < separate.find("break;") &&
          separate.find("break;") < separate.find("case 1:") &&
          separate.find("case 2: {") < separate.rfind("debugger;") &&
          separate.find("case 2: {}") == std::string::npos);
    // A direct miss can share the last landing. An earlier break
    // bypasses the action, so its body must stay inside the switch.
    bypass.statements[11].statement = BreakStmt{{2},LabelId{1}};
    bypass.expressions.push_back({TreeLiteral{IntegerLiteral{42}},{0}});
    bypass.statements[4].statement = ReturnStmt{ExprId{9}};
    const auto common = Print(bypass);
    Check(common.find("exit") == std::string::npos &&
          common.find("case 0:") < common.find("break;") &&
          common.find("break;") < common.find("case 1:") &&
          common.find("case 1:") < common.find("case 2:") &&
          common.find("case 2:") < common.find("default:") &&
          common.find("default:") < common.find("return 42;") &&
          common.find("return 42;") == common.rfind("return 42;") &&
          common.find("return 42;") != std::string::npos);
    // A miss entering an earlier group cannot be assigned to the last.
    bypass.statements[11].statement = BreakStmt{{3},LabelId{2}};
    Inputs interleaved(bypass);
    interleaved.b.literals.resize(1);
    Check(BuildReadableStatements(bypass,interleaved.b,interleaved.n,interleaved.l,nullptr)
          .statements[8].branch != ReadableBranch::kFallthroughDispatch);
    // Crossing two landings would reorder key evaluation or actions.
    std::swap(direct.children[7],direct.children[8]);
    Inputs crossed(direct);
    crossed.b.literals.resize(1);
    const auto rejected = BuildReadableStatements(direct,crossed.b,crossed.n,crossed.l,nullptr);
    Check(rejected.statements[8].branch != ReadableBranch::kFallthroughDispatch &&
          !rejected.statements[1].next_case);
  }
  {
    // Key arms have a single physical transfer, with source boundaries
    // before and after it. No other projection can own those positions.
    auto arms = t;
    for (unsigned i = 0; i < 4; ++i) {
      arms.expressions.push_back({TreeLiteral{IntegerLiteral{7}},{0}});
      arms.statements.push_back({ExpressionStmt{{9+i}},{0}});
    }
    arms.children.resize(10);
    arms.children.insert(arms.children.end(),{{16},{13},{17},{18},{15},{19}});
    arms.statements[12].statement = BlockStmt{{6},10,3};
    arms.statements[14].statement = BlockStmt{{7},13,3};
    Inputs view(arms);
    view.b.literals.resize(1);
    for (unsigned i = 16; i < 20; ++i) view.b.omitted[i] = true;
    const auto layout = [&] {
      return BuildReadableStatements(arms,view.b,view.n,view.l,nullptr);
    };
    const auto chosen = layout();
    Check(chosen.statements[1].branch == ReadableBranch::kFallthroughCases &&
          chosen.continuation[3] == StmtId{9} && chosen.continuation[2] == StmtId{10});
    Check(chosen.statements[13].omit_break && chosen.statements[15].omit_break);
    for (unsigned i = 16; i < 20; ++i) {
      Check(!chosen.statements[i].omit_break);
      view.l.initializer_owners[i] = StmtId{1};
      const auto refused = layout();
      Check(refused.statements[1].branch != ReadableBranch::kFallthroughCases);
#ifdef ABCD_TRACE_EXIT_RECOVERY
      Check(chosen.exit_evidence[2].fallthrough.reason == "none");
      const auto& failure = refused.exit_evidence[2].fallthrough;
      Check(failure.reason == "case_transfer" && failure.witness == StmtId{i < 18 ? 9U : 10U});
#endif
      view.l.initializer_owners[i].reset();
      view.b.omitted[i] = false;
      Check(layout().statements[1].branch != ReadableBranch::kFallthroughCases);
      view.b.omitted[i] = true;
    }
  }
  {
    // Physical binding boundaries can precede a region or the selector,
    // separate two tests, and follow the final miss.
    auto projected = t;
    for (unsigned i = 0; i < 4; ++i) {
      projected.expressions.push_back({TreeLiteral{IntegerLiteral{7}},{0}});
      projected.statements.push_back({ExpressionStmt{{9+i}},{0}});
    }
    projected.children = {{1},{16},{2},{4},{3},{5},{17},{6},{7},
                          {9},{18},{10},{11},{19},{13},{15}};
    projected.statements[1].statement = BlockStmt{{2},1,3,LabelId{0}};
    projected.statements[2].statement = BlockStmt{{3},4,2,LabelId{1}};
    projected.statements[3].statement = BlockStmt{{4},6,3,LabelId{2}};
    projected.statements[8].statement = BlockStmt{{5},9,5};
    projected.statements[12].statement = BlockStmt{{6},14,1};
    projected.statements[14].statement = BlockStmt{{7},15,1};
    Inputs proof(projected);
    proof.b.literals.resize(1);
    for (unsigned i = 16; i < 20; ++i) proof.b.omitted[i] = true;
    const auto recover = [&] {
      return BuildReadableStatements(projected,proof.b,proof.n,proof.l,nullptr);
    };
    const auto selected = recover();
    Check(selected.statements[1].branch == ReadableBranch::kFallthroughCases);
    Check(selected.continuation[3] == StmtId{9} && selected.continuation[2] == StmtId{10});
    Check(selected.statements[11].omit_break);
    for (unsigned i = 16; i < 20; ++i) {
      proof.b.omitted[i] = false;
      Check(recover().statements[1].branch != ReadableBranch::kFallthroughCases);
      proof.b.omitted[i] = true;
      proof.l.initializer_owners[i] = StmtId{1};
      Check(recover().statements[1].branch != ReadableBranch::kFallthroughCases);
      proof.l.initializer_owners[i].reset();
    }
  }
  {
    // A strict literal test can place its selector on either side.
    // The three comparisons need not use the same source orientation.
    auto reversed = t;
    for (unsigned i : {2U,8U}) {
      auto& cmp = std::get<BinaryExpr>(reversed.expressions[i].expression);
      std::swap(cmp.left,cmp.right);
    }
    const auto source = Print(reversed);
    Check(source.find("exit") == std::string::npos && source.find("switch (kind)") < source.find("case 0:") &&
          source.find("case 0:") < source.find("case 1:") && source.find("case 1:") < source.find("case 2:") &&
          source.find("case 2:") != std::string::npos);
    Inputs proof(reversed);
    proof.b.literals.resize(1);
    const auto rejected = [&] {
      return BuildReadableStatements(reversed,proof.b,proof.n,proof.l,nullptr)
          .statements[1].branch != ReadableBranch::kFallthroughCases;
    };
    proof.b.evaluations[6] = ExpressionEvaluation::kRequired;
    Check(rejected());
    proof.b.evaluations[6] = ExpressionEvaluation::kInert;
    proof.b.transports.resize(reversed.expressions.size());
    proof.b.transports[6] = ExpressionTransport{ExprId{7},PrimitiveId{0}};
    Check(rejected());
    proof.b.transports[6].reset();
    std::get<SymbolExpr>(reversed.expressions[6].expression).approximate_import = true;
    Check(rejected());
  }
  {
    // A hit can end the entire dispatch instead of falling into the
    // following action. The miss and both hits share one outside label.
    auto exits = t;
    exits.statements[7].statement = BreakStmt{{1},LabelId{0}};
    exits.statements[5].statement = BreakStmt{{1},LabelId{0}};
    Inputs evidence(exits);
    evidence.b.literals.resize(1);
    const auto joined = BuildReadableStatements(exits,evidence.b,evidence.n,evidence.l,nullptr);
    Check(joined.statements[7].branch == ReadableBranch::kSwitchExit &&
          joined.statements[5].branch == ReadableBranch::kSwitchExit);
    const auto code = Print(exits);
    Check(code.find("exit") == std::string::npos && code.find("case 0:") < code.find("break;") &&
          code.find("break;") < code.find("case 1:") && code.find("case 1:") < code.rfind("break;") &&
          code.rfind("break;") < code.find("case 2:") && code.find("case 2:") < code.find("debugger;"));
    // A jump to an intermediate suffix must never become a switch exit.
    exits.statements[7].statement = BreakStmt{{2},LabelId{1}};
    Check(BuildReadableStatements(exits,evidence.b,evidence.n,evidence.l,nullptr)
          .statements[1].branch != ReadableBranch::kFallthroughCases);
  }
  {
    auto terminal = t;
    terminal.expressions.push_back({TreeLiteral{IntegerLiteral{42}},{0}});
    terminal.expressions.push_back({TreeLiteral{IntegerLiteral{7}},{0}});
    terminal.statements[7].statement = ReturnStmt{ExprId{9}};
    terminal.statements[5].statement = ThrowStmt{{10}};
    const auto code = Print(terminal);
    Check(code.find("exit") == std::string::npos && code.find("break;") == std::string::npos &&
          code.find("case 0:") < code.find("return 42;") && code.find("return 42;") < code.find("case 1:") &&
          code.find("case 1:") < code.find("throw 7;") && code.find("throw 7;") < code.find("case 2:") &&
          code.find("case 2:") != std::string::npos);
  }
  {
    // An unmatched key terminates. The final case must still reach the
    // continuation without running the unmatched return or throw.
    auto fallback = t;
    fallback.statements[7].statement = BreakStmt{{1},LabelId{0}};
    fallback.expressions.push_back({TreeLiteral{IntegerLiteral{42}},{0}});
    for (bool throwing : {false,true}) {
      if (throwing) fallback.statements[11].statement = ThrowStmt{{9}};
      else fallback.statements[11].statement = ReturnStmt{ExprId{9}};
      const auto code = Print(fallback);
      const auto terminal = throwing ? "throw 42;" : "return 42;";
      Check(code.find("exit") == std::string::npos && code.find("switch (") < code.find("default:") &&
            code.find("default:") < code.find(terminal) && code.find(terminal) == code.rfind(terminal) &&
            code.find(terminal) < code.find("case 0:") && code.find("case 0:") < code.find("break;") &&
            code.find("break;") < code.find("case 1:") && code.find("case 2:") < code.rfind("debugger;"));
    }
    fallback.statements[11].statement = DebuggerStmt{};
    Inputs evidence(fallback);
    evidence.b.literals.resize(1);
    Check(BuildReadableStatements(fallback,evidence.b,evidence.n,evidence.l,nullptr)
          .statements[1].branch != ReadableBranch::kFallthroughCases);
  }
  {
    auto cleanup = t;
    cleanup.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    cleanup.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    cleanup.children.insert(cleanup.children.end(),{{18},{19}});
    cleanup.statements[7].statement = TryStmt{{16},{},StmtId{17}};
    cleanup.statements.insert(cleanup.statements.end(),{
        {BlockStmt{{8},12,1},{0}}, {BlockStmt{{9},13,1},{0}},
        {BreakStmt{{1},LabelId{0}},{0}}, {DebuggerStmt{},{0}}});
    const auto code = Print(cleanup);
    Check(code.find("exit") == std::string::npos && code.find("case 0:") < code.find("try {") &&
          code.find("try {") < code.find("break;") && code.find("break;") < code.find("finally") &&
          code.find("finally") < code.find("debugger;") && code.find("debugger;") < code.find("case 1:") &&
          code.find("case 1:") != std::string::npos);
  }
  {
    // A nested loop owns its break even when the loop is itself the
    // first action in a fallthrough case. Do not retarget the break.
    auto nested = t;
    nested.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    // An unconditional break alone is an empty one-shot loop. Use
    // an observable body with a conditional exit so the loop survives
    // the normal loop-syntax pass used by the printer.
    nested.scopes.push_back({ScopeKind::kBlock,ScopeId{8}});
    nested.children.insert(nested.children.end(),{{18},{19},{17}});
    nested.statements[7].statement = LoopStmt{{16},{}};
    nested.statements.push_back({BlockStmt{{8},12,2},{0}});
    nested.statements.push_back({BreakStmt{{7},{}},{0}});
    nested.statements.push_back({DebuggerStmt{},{0}});
    nested.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    nested.statements.push_back({IfStmt{{9},{20},{}},{0}});
    nested.statements.push_back({BlockStmt{{9},14,1},{0}});
    Inputs inputs(nested);
    inputs.b.literals.resize(1);
    const auto recover = [&] {
      return BuildReadableStatements(nested,inputs.b,inputs.n,inputs.l,nullptr);
    };
    const auto selected = recover();
    Check(selected.statements[1].branch == ReadableBranch::kFallthroughCases &&
          selected.statements[17].branch != ReadableBranch::kSwitchExit);
    const auto code = Print(nested);
    Check(code.find("exit") == std::string::npos && code.find("case 0:") < code.find("break;") &&
          code.find("break;") < code.find("case 1:") && code.find("case 1:") != std::string::npos);
    // An edge escaping the nested loop to a later case is still a
    // physical input. Its target cannot be retired by the dispatch.
    nested.statements[17].statement = BreakStmt{{2},LabelId{1}};
    Check(recover().statements[1].branch != ReadableBranch::kFallthroughCases);
  }
  {
    // A switch cannot capture continue. It would capture the unlabelled
    // loop break at the exact same site, even under an additional if.
    auto loop = t;
    loop.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    loop.scopes[2].parent = ScopeId{8};
    loop.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    loop.children[0] = StmtId{16};
    loop.children.insert(loop.children.end(),{{1},{18},{20}});
    loop.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    loop.statements[7].statement = IfStmt{{9},{19},{}};
    loop.statements.insert(loop.statements.end(),{
        {LoopStmt{{17},{}},{0}}, {BlockStmt{{8},12,2},{0}}, {DebuggerStmt{},{0}},
        {BlockStmt{{9},14,1},{0}}, {ContinueStmt{{16},{}},{0}}});
    const auto code = Print(loop);
    Check(code.find("exit") == std::string::npos && code.find("case 0:") < code.find("continue;") &&
          code.find("continue;") < code.find("case 1:") && code.find("case 1:") != std::string::npos);
    loop.statements[20].statement = BreakStmt{{1},LabelId{0}};
    const auto nested = Print(loop);
    Check(nested.find("exit") == std::string::npos && nested.find("case 0:") < nested.find("break;") &&
          nested.find("break;") < nested.find("case 1:") && nested.find("case 1:") != std::string::npos);
    loop.statements[20].statement = BreakStmt{{16},{}};
    Inputs evidence(loop);
    evidence.b.literals.resize(1);
    Check(BuildReadableStatements(loop,evidence.b,evidence.n,evidence.l,nullptr)
          .statements[1].branch != ReadableBranch::kFallthroughCases);
  }
  {
    // Two head keys, two adjacent jumps to the same suffix, and a
    // final else that skips every action.
    auto grouped = t;
    grouped.expressions.insert(grouped.expressions.end(), {
        {SymbolExpr{{0}},{0}}, {TreeLiteral{IntegerLiteral{9}},{0}},
        {BinaryExpr{analysis::BinaryOperator::kStrictNotEqual,{9},{10}},{0}},
        {LogicalExpr{TreeLogical::kAnd,{2},{11}},{0}},
        {SymbolExpr{{0}},{0}}, {TreeLiteral{IntegerLiteral{7}},{0}},
        {BinaryExpr{analysis::BinaryOperator::kStrictEqual,{13},{14}},{0}}});
    std::get<IfStmt>(grouped.statements[6].statement).condition = {12};
    std::get<IfStmt>(grouped.statements[10].statement).alternate = StmtId{19};
    grouped.scopes.push_back({ScopeKind::kBlock,ScopeId{5}});
    grouped.scopes.push_back({ScopeKind::kBlock,ScopeId{5}});
    grouped.children[8] = {16};
    grouped.children[9] = {10};
    grouped.children.insert(grouped.children.end(), {{18},{11}});
    grouped.statements.insert(grouped.statements.end(), {
        {IfStmt{{15},{17},{}},{0}}, {BlockStmt{{8},12,1},{0}},
        {BreakStmt{{3},LabelId{2}},{0}}, {BlockStmt{{9},13,1},{0}}});
    // The second head key and one later grouped key are reversed.
    for (unsigned i : {11U,15U}) {
      auto& cmp = std::get<BinaryExpr>(grouped.expressions[i].expression);
      std::swap(cmp.left,cmp.right);
    }
    const auto output = Print(grouped);
    Check(output.find("switch (") != std::string::npos && output.find("exit") == std::string::npos);
    std::size_t cursor = 0;
    for (const auto* token : {"case 0:", "case 9:", "debugger;", "case 1:", "case 7:",
                              "debugger;", "case 2:", "debugger;"}) {
      const auto at = output.find(token, cursor);
      Check(at != std::string::npos);
      cursor = at + 1;
    }
    {
      // The last else owns both a side effect and a terminal throw.
      // Preserve it once even with multiple keys on the first case.
      auto alternate = grouped;
      alternate.statements[7].statement = BreakStmt{{1},LabelId{0}};
      alternate.expressions.push_back({TreeLiteral{IntegerLiteral{51}},{0}});
      alternate.statements[11].statement = ThrowStmt{{16}};
      alternate.statements.push_back({DebuggerStmt{},{0}});
      alternate.children[13] = {20};
      alternate.children.push_back({11});
      std::get<BlockStmt>(alternate.statements[19].statement).child_count = 2;
      const auto code = Print(alternate);
      Check(code.find("exit") == std::string::npos && code.find("default: {") < code.find("debugger;") &&
            code.find("debugger;") < code.find("throw 51;") && code.find("throw 51;") == code.rfind("throw 51;") &&
            code.find("throw 51;") < code.find("case 0:") && code.find("case 0:") < code.find("case 9:") &&
            code.find("case 9:") < code.find("break;") && code.find("break;") < code.find("case 1:") &&
            code.find("case 1:") != std::string::npos);
      alternate.statements[11].statement = DebuggerStmt{};
      Inputs evidence(alternate);
      evidence.b.literals.resize(1);
      Check(BuildReadableStatements(alternate,evidence.b,evidence.n,evidence.l,nullptr)
            .statements[1].branch != ReadableBranch::kFallthroughCases);
    }
    Inputs inputs(grouped);
    inputs.b.literals.resize(1);
    const auto rejected = [&] {
      return BuildReadableStatements(grouped,inputs.b,inputs.n,inputs.l,nullptr).statements[1].branch !=
          ReadableBranch::kFallthroughCases;
    };
    std::swap(grouped.statements[18].statement,grouped.statements[15].statement);
    Check(rejected());
    std::swap(grouped.statements[18].statement,grouped.statements[15].statement);
    std::get<LogicalExpr>(grouped.expressions[12].expression).operation = TreeLogical::kOr;
    Check(rejected());
  }
  {
    // A case getter may change a captured discriminant before the next
    // comparison. A switch can only cache a proven stable read.
    auto member = t;
    member.names.push_back(u"event");
    member.expressions.push_back({SymbolExpr{{0}},{0}});
    member.expressions[4].expression = MemberExpr{{9}, NameId{1}};
    Inputs evidence(member);
    evidence.b.literals.resize(1);
    evidence.b.scope_uses.resize(1);
    const auto dispatch = [&] {
      return BuildReadableStatements(member,evidence.b,evidence.n,evidence.l,nullptr)
          .statements[1].branch == ReadableBranch::kFallthroughCases;
    };
    Check(!dispatch());
    evidence.b.scope_uses[0].closed_storage = true;
    Check(dispatch());
    evidence.b.scope_uses[0].writes = BindingScopeUse::Writes::kOne;
    Check(!dispatch());
  }
  // Out-of-order entry points would execute the wrong suffix.
  std::swap(t.statements[13].statement,t.statements[15].statement);
  Check(!folded());
  std::swap(t.statements[13].statement,t.statements[15].statement);
  in.b.evaluations[3] = ExpressionEvaluation::kRequired;
  Check(!folded());
  in.b.evaluations[3] = ExpressionEvaluation::kInert;
  std::get<BinaryExpr>(t.expressions[8].expression).operation = analysis::BinaryOperator::kStrictNotEqual;
  Check(!folded());
}
void CheckGuardedDispatch() {
  auto t = Branch(0);
  t.names = {u"kind"};
  t.symbols = {{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,
                NameEvidence::kSynthesized,{}}};
  t.parameters.push_back({{0},{}});
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  t.statements[0].statement = BlockStmt{{1},0,1};
  t.statements.push_back({BlockStmt{{2},1,3,LabelId{0}},{0}});
  t.labels = {{1}};
  t.children = {{1},{2},{8},{14}};
  for (unsigned i=0; i<3; ++i) {
    const unsigned id=2+6*i, scope=3+2*i, expr=3*i, offset=4+4*i;
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{scope}});
    t.labels.push_back({id});
    t.expressions.push_back({SymbolExpr{{0}},{0}});
    t.expressions.push_back({TreeLiteral{IntegerLiteral{static_cast<int>(i)}},{0}});
    t.expressions.push_back({BinaryExpr{analysis::BinaryOperator::kStrictNotEqual,
                                       {expr},{expr+1}},{0}});
    t.children.insert(t.children.end(),{{id+1},{id+4},{id+5},{id+3}});
    t.statements.insert(t.statements.end(),{
        {BlockStmt{{scope},offset,3,LabelId{i+1}},{0}},
        {IfStmt{{expr+2},{id+2},{}},{0}},
        {BlockStmt{{scope+1},offset+3,1},{0}},
        {BreakStmt{{id},LabelId{i+1}},{0}},
        {DebuggerStmt{},{0}}, {BreakStmt{{1},LabelId{0}},{0}}});
  }
  const auto text = Print(t);
  Check(text.find("switch (") != std::string::npos);
  Check(text.find("case 2:") != std::string::npos);
  Check(text.find("exit") == std::string::npos);
  {
    // An early hit bypasses the effect in case zero. Its physical
    // target agrees with switch completion only for the full suffix.
    auto early = t;
    early.expressions.push_back({SymbolExpr{{0}},{0}});
    early.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    early.children.insert(early.children.begin()+5,StmtId{20});
    early.children.push_back({22});
    early.statements.insert(early.statements.end(),{
        {IfStmt{{9},{21},{}},{0}}, {BlockStmt{{9},17,1},{0}},
        {BreakStmt{{1},LabelId{0}},{0}}});
    std::get<BlockStmt>(early.statements[2].statement).child_count++;
    for (auto id : {4U,8U,10U,14U,16U})
      ++std::get<BlockStmt>(early.statements[id].statement).first_child;
    const auto source = Print(early);
    const auto first = source.find("case 0:");
    const auto effect = source.find("debugger;",first);
    Check(source.find("exit") == std::string::npos && first < source.find("break;",first) &&
          source.find("break;",first) < effect && effect < source.find("case 1:") &&
          source.find("case 1:") != std::string::npos);
    early.children.insert(early.children.begin()+4,StmtId{23});
    early.statements.push_back({DebuggerStmt{},{0}});
    ++std::get<BlockStmt>(early.statements[1].statement).child_count;
    for (auto id : {2U,4U,8U,10U,14U,16U,21U})
      ++std::get<BlockStmt>(early.statements[id].statement).first_child;
    Inputs evidence(early);
    evidence.b.literals.resize(1);
    const auto kept = BuildReadableStatements(early,evidence.b,evidence.n,evidence.l,nullptr);
    Check(kept.statements[22].branch != ReadableBranch::kSwitchExit);
  }
  // Case 0 has a private effect before the common Boolean write.
  // Case 1 must enter at the write, not at case 0's debugger.
  auto shared = t;
  shared.names.push_back(u"result");
  shared.symbols.push_back({{1},{1},BindingKind::kLocal,DeclarationKind::kLet,
                            NameEvidence::kSynthesized,{}});
  shared.expressions.insert(shared.expressions.end(),{
      {TreeLiteral{BooleanLiteral{false}},{0}},
      {AssignmentExpr{SymbolTarget{{1}},{9}},{0}},
      {TreeLiteral{BooleanLiteral{false}},{0}},
      {AssignmentExpr{SymbolTarget{{1}},{11}},{0}},
      {SymbolExpr{{1}},{0}}});
  shared.statements.insert(shared.statements.end(),{
      {DeclarationStmt{{1},{}},{0}}, {ExpressionStmt{{10}},{0}},
      {ReturnStmt{ExprId{13}},{0}}});
  shared.statements[12].statement = ExpressionStmt{{12}};
  shared.children = {{20},{1},{22},{2},{8},{14},{3},{6},{21},{7},{5},
                     {9},{12},{13},{11},{15},{18},{19},{17}};
  shared.statements[0].statement = BlockStmt{{1},0,3};
  shared.statements[1].statement = BlockStmt{{2},3,3,LabelId{0}};
  shared.statements[2].statement = BlockStmt{{3},6,4,LabelId{1}};
  for (auto id : {4U,8U,10U,14U,16U})
    std::get<BlockStmt>(shared.statements[id].statement).first_child += 3;
  const auto fallthrough = Print(shared);
  const auto start = fallthrough.find("case 0:");
  const auto next = fallthrough.find("case 1:");
  Check(start < fallthrough.find("debugger;") && fallthrough.find("debugger;") < next);
  Check(fallthrough.find("break;",start) > next);
  Check(fallthrough.find("false") > next && fallthrough.find("false") != std::string::npos);
  shared.expressions[11].expression = TreeLiteral{BooleanLiteral{true}};
  const auto different = Print(shared);
  Check(different.find("break;") < different.find("case 1:"));
  std::get<BinaryExpr>(t.expressions[5].expression).operation =
      analysis::BinaryOperator::kStrictEqual;
  Check(Print(t).find("switch (") == std::string::npos);
}
void CheckExitLadder() {
  auto t = Branch(0);
  constexpr unsigned count = 16;
  t.labels = {{1}};
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  t.statements[0].statement = BlockStmt{{1},0,1};
  t.statements.push_back({BlockStmt{{2},1,count+1,LabelId{0}},{0}});
  t.children = {{1}};
  for (unsigned i=0; i<count; ++i) {
    const auto test = 2+4*i;
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    t.expressions.push_back({TreeLiteral{BooleanLiteral{i%2==0}},{0}});
    t.children.push_back({test});
    t.statements.push_back({IfStmt{{i},{test+1},{}},{0}});
    t.statements.push_back({BlockStmt{{3+i},count+2+i*2,2},{0}});
    t.statements.push_back({DebuggerStmt{},{0}});
    t.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
  }
  t.children.push_back({2+4*count});
  t.statements.push_back({DebuggerStmt{},{0}});
  for (unsigned i=0; i<count; ++i) {
    t.children.push_back({4+i*4});
    t.children.push_back({5+i*4});
  }
  const auto plan = Plan(t);
  Check(plan.statements[1].omit_label);
  for (unsigned i=0; i<count; ++i) {
    Check(plan.statements[2+4*i].branch == (i+1<count ? ReadableBranch::kElseLink : ReadableBranch::kElseSuffix));
    Check(plan.statements[5+4*i].omit_break);
  }
  const auto text = Print(t);
  Check(text.find("exit") == std::string::npos);
  Check(text.find("} else if (false)") != std::string::npos);
  Check(text.find("} else {") == text.rfind("} else {") && text.find("} else {") != std::string::npos);
  // A single hit can have multiple outgoing edges without making the
  // enclosing miss path any deeper. Keep both effects inside the hit.
  auto multi = t;
  const auto leaf = static_cast<unsigned>(multi.statements.size());
  const auto leaf_scope = static_cast<unsigned>(multi.scopes.size());
  const auto multi_offset = static_cast<unsigned>(multi.children.size());
  multi.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
  multi.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
  multi.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
  multi.statements[3].statement = BlockStmt{{3},multi_offset,1};
  multi.children.insert(multi.children.end(),{{leaf},{leaf+3},{leaf+4}});
  multi.statements.push_back({IfStmt{{count},{leaf+1},StmtId{leaf+2}},{0}});
  multi.statements.push_back({BlockStmt{{leaf_scope},count+2,2},{0}});
  multi.statements.push_back({BlockStmt{{leaf_scope+1},multi_offset+1,2},{0}});
  multi.statements.push_back({DebuggerStmt{},{0}});
  multi.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
  const auto closed = Plan(multi);
  Check(closed.statements[1].omit_label && closed.statements[2].branch == ReadableBranch::kElseLink &&
        closed.statements[5].omit_break && closed.statements[leaf+4].omit_break);
  const auto chained = Print(multi);
  Check(chained.find("exit") == std::string::npos && chained.find("} else if (false)") != std::string::npos);
  // A normally completing leaf must still reach the later predicates.
  multi.statements[leaf+4].statement = DebuggerStmt{};
  Check(!Plan(multi).statements[1].omit_label);
  // A try body can own the same ladder without moving the fallback
  // or duplicating cleanup. Chain length alone must not veto this form.
  auto guarded = t;
  const auto body_scope = static_cast<unsigned>(guarded.scopes.size());
  guarded.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  guarded.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  for (unsigned i=0; i<count; ++i) guarded.scopes[3+i].parent = ScopeId{body_scope};
  const auto owner = static_cast<unsigned>(guarded.statements.size());
  const auto guarded_offset = static_cast<unsigned>(guarded.children.size());
  guarded.statements[1].statement = BlockStmt{{2},guarded_offset,1,LabelId{0}};
  guarded.children.push_back({owner});
  guarded.children.push_back({owner+3});
  guarded.statements.push_back({TryStmt{{owner+1},{},StmtId{owner+2}},{0}});
  guarded.statements.push_back({BlockStmt{{body_scope},1,count+1},{0}});
  guarded.statements.push_back({BlockStmt{{body_scope+1},guarded_offset+1,1},{0}});
  guarded.statements.push_back({DebuggerStmt{},{0}});
  const auto protected_plan = Plan(guarded);
  Check(protected_plan.statements[1].omit_label);
  for (unsigned i=0; i<count; ++i) {
    Check(protected_plan.statements[2+4*i].branch ==
          (i+1<count ? ReadableBranch::kElseLink : ReadableBranch::kElseSuffix));
    Check(protected_plan.statements[5+4*i].omit_break);
  }
  const auto source = Print(guarded);
  const auto cleanup = source.find("finally");
  Check(source.find("exit") == std::string::npos && cleanup != std::string::npos &&
        source.rfind("finally") == cleanup && source.rfind("} else if (") < cleanup &&
        source.find("} else {") < cleanup && source.find("debugger;",cleanup) != std::string::npos);
  // The predicate head owns the link, the leaf owns the transfer.
  auto joined = t;
  const auto head = static_cast<unsigned>(joined.statements.size());
  const auto scope = static_cast<unsigned>(joined.scopes.size());
  const auto offset = static_cast<unsigned>(joined.children.size());
  joined.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  joined.scopes[3] = {ScopeKind::kBlock,ScopeId{scope}};
  joined.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
  joined.statements.push_back({IfStmt{{count},{head+1},{}},{0}});
  joined.statements.push_back({BlockStmt{{scope},offset,1},{0}});
  joined.children.push_back({2});
  joined.children[1] = {head};
  const auto chain = Plan(joined);
  Check(chain.statements[head].branch == ReadableBranch::kElseLink);
  Check(chain.statements[head].join_next && chain.statements[2].join_previous);
  Check(chain.statements[5].omit_break && chain.statements[1].omit_label);
  const auto combined = Print(joined);
  Check(combined.find("exit") == std::string::npos);
  Check(combined.find(" && ") != std::string::npos);
  Check(combined.find("} else {") == combined.rfind("} else {"));
  // Enclose the entire list in a second joined decision. Its action
  // and its nested alternatives all leave through the same continuation.
  auto nested = joined;
  const auto outer = static_cast<unsigned>(nested.statements.size());
  nested.children.insert(nested.children.begin()+count+2,StmtId{outer+4});
  for (auto& item : nested.statements)
    if (auto* block = std::get_if<BlockStmt>(&item.statement); block && block->first_child >= count+2)
      ++block->first_child;
  const auto base = static_cast<unsigned>(nested.children.size());
  const auto parent = static_cast<unsigned>(nested.scopes.size());
  nested.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  nested.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  nested.scopes[2] = {ScopeKind::kBlock,ScopeId{parent+1}};
  nested.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
  nested.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
  nested.statements[1].statement = BlockStmt{{parent},base,2,LabelId{0}};
  nested.statements.push_back({IfStmt{{count+1},{outer+1},{}},{0}});
  nested.statements.push_back({BlockStmt{{parent+1},base+2,1},{0}});
  nested.statements.push_back({IfStmt{{count+2},{outer+3},{}},{0}});
  nested.statements.push_back({BlockStmt{{2},1,count+2},{0}});
  nested.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
  nested.statements.push_back({DebuggerStmt{},{0}});
  nested.children.insert(nested.children.end(),{{outer},{outer+5},{outer+2}});
  const auto resolved = Plan(nested);
  Check(resolved.statements[1].omit_label && resolved.statements[outer+4].omit_break);
  Check(resolved.statements[head].branch == ReadableBranch::kElseLink);
  Check(Print(nested).find("exit") == std::string::npos);
  std::swap(joined.children[5],joined.children[count+1]);
  Check(Plan(joined).statements[head].branch != ReadableBranch::kElseLink);
  // A real action on the miss path must not be absorbed by the next arm.
  std::swap(t.children[5],t.children[count+1]);
  Check(Plan(t).statements[2].branch != ReadableBranch::kElseLink);
}
void CheckGuardAlternatives() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U,3U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{1},{2}};
  t.children = {{1},{2},{3},{4},{5},{6},{7},{10},{11}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,2,LabelId{0}},{0}},
      {BlockStmt{{3},3,4,LabelId{1}},{0}}, {DebuggerStmt{},{0}},
      {IfStmt{{0},{8},{}},{0}}, {IfStmt{{1},{9},{}},{0}},
      {DebuggerStmt{},{0}}, {BreakStmt{{1},LabelId{0}},{0}},
      {BlockStmt{{4},7,1},{0}}, {BlockStmt{{5},8,1},{0}},
      {BreakStmt{{2},LabelId{1}},{0}}, {BreakStmt{{2},LabelId{1}},{0}}};
  const auto branches = Plan(t);
  Check(!branches.match_binding && branches.statements[1].omit_label && branches.statements[2].omit_label &&
        branches.statements[2].branch == ReadableBranch::kChoiceElse);
  const auto text = Print(t);
  Check(text.find("exit") == std::string::npos && text.find("if (!((true) || (false))) {") < text.find("debugger;") &&
        text.find("debugger;") < text.find("} else {") && text.find("} else {") < text.rfind("debugger;"));
  // With no miss action, use the positive test and no empty else.
  auto positive = t;
  positive.children = {{1},{2},{3},{6},{4},{5},{7},{10},{11}};
  positive.statements[1].statement = BlockStmt{{2},1,3,LabelId{0}};
  positive.statements[2].statement = BlockStmt{{3},4,3,LabelId{1}};
  const auto gate = Print(positive);
  Check(gate.find("if ((true) || (false)) {") != std::string::npos &&
        gate.find("else") == std::string::npos && gate.find("matched") == std::string::npos &&
        gate.find("exit") == std::string::npos);
  // An observable miss action between the tests cannot be short-circuited away.
  std::swap(t.children[4],t.children[5]);
  Check(Plan(t).statements[4].branch != ReadableBranch::kDisjunct);
}
void CheckLiftedAlternative() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,2U,4U,5U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{1}};
  t.children = {{1},{2},{5},{6},{7},{8},{10},{12}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}},
                   {TreeLiteral{BooleanLiteral{true}},{0}}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,1,LabelId{0}},{0}},
      {IfStmt{{0},{3},StmtId{4}},{0}}, {BlockStmt{{3},2,2},{0}},
      {BlockStmt{{4},4,2},{0}}, {DebuggerStmt{},{0}}, {BreakStmt{{1},LabelId{0}},{0}},
      {DebuggerStmt{},{0}}, {IfStmt{{1},{9},{}},{0}}, {BlockStmt{{5},6,1},{0}},
      {IfStmt{{2},{11},{}},{0}}, {BlockStmt{{6},7,1},{0}}, {DebuggerStmt{},{0}}};
  const auto recovered = Plan(t);
  Check(recovered.statements[1].omit_label && recovered.statements[6].omit_break);
  const auto text = Print(t);
  Check(text.find("exit") == std::string::npos && text.find("debugger;") < text.find("else {") &&
        text.find("else {") < text.rfind("debugger;"));
  // Once the decision no longer ends at the target, neither path may
  // fall through into the other's effects.
  t.children.insert(t.children.begin()+2,StmtId{13});
  t.statements.push_back({DebuggerStmt{},{0}});
  std::get<BlockStmt>(t.statements[1].statement).child_count = 2;
  for (unsigned n : {3U,4U,9U,11U}) ++std::get<BlockStmt>(t.statements[n].statement).first_child;
  Check(!Plan(t).statements[6].omit_break);
}
void CheckDetachedTerminalArm() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U,4U,5U,5U,5U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{3},{5},{7}};
  t.children = {{1},{3},{4},{5},{6},{7},{8},{9},{10},{12},{15},{16}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {LoopStmt{{2},{}},{0}},
      {BlockStmt{{2},1,2},{0}}, {BlockStmt{{3},3,2,LabelId{0}},{0}},
      {DebuggerStmt{},{0}}, {BlockStmt{{4},5,2,LabelId{1}},{0}},
      {ContinueStmt{{1},{}},{0}}, {BlockStmt{{5},7,2,LabelId{2}},{0}},
      {ReturnStmt{},{0}}, {IfStmt{{0},{11},{}},{0}},
      {IfStmt{{1},{13},StmtId{14}},{0}}, {BlockStmt{{6},9,1},{0}},
      {BreakStmt{{7},LabelId{2}},{0}}, {BlockStmt{{7},10,1},{0}},
      {BlockStmt{{8},11,1},{0}}, {BreakStmt{{5},LabelId{1}},{0}},
      {BreakStmt{{3},LabelId{0}},{0}}};
  const auto text = Print(t);
  Check(text.find("exit") == std::string::npos);
  Check(text.find("continue;") != std::string::npos && text.find("return;") != std::string::npos &&
        text.find("debugger;") == text.rfind("debugger;") && text.find("debugger;") != std::string::npos);
  // A normal effect in place of the relocated continue may fall
  // through. It must never be used as proof of an abrupt arm.
  t.statements[6].statement = DebuggerStmt{};
  const auto open = Print(t);
  Check(open.find("debugger;") < open.rfind("debugger;"));
}
void CheckRestoredTerminalArm() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U,4U,5U,5U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{3},{4}};
  t.children = {{1},{3},{4},{5},{6},{7},{9},{12},{13}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {LoopStmt{{2},{}},{0}},
      {BlockStmt{{2},1,1},{0}}, {BlockStmt{{3},2,2,LabelId{0}},{0}},
      {BlockStmt{{4},4,2,LabelId{1}},{0}}, {DebuggerStmt{},{0}},
      {IfStmt{{0},{8},{}},{0}}, {DebuggerStmt{},{0}},
      {BlockStmt{{5},6,1},{0}}, {IfStmt{{1},{10},StmtId{11}},{0}},
      {BlockStmt{{6},7,1},{0}}, {BlockStmt{{7},8,1},{0}},
      {BreakStmt{{3},LabelId{0}},{0}}, {BreakStmt{{4},LabelId{1}},{0}}};
  const auto plan = Plan(t);
  Check(plan.statements[12].branch == ReadableBranch::kContinue);
  Check(plan.statements[4].omit_label && plan.statements[13].omit_break);
  const auto text = Print(t);
  const auto next = text.find("continue;");
  const auto miss = text.find("else {",next);
  Check(text.find("exit") == std::string::npos && next < miss &&
        miss < text.find("debugger;") && text.find("debugger;") < text.rfind("debugger;"));
  // A suffix as deep as the retained choice must stay at its current
  // nesting level. Its debugger is still conditional on both tests.
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{8}});
  t.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
  t.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
  t.statements[7].statement = IfStmt{{2},{14},{}};
  t.statements.push_back({BlockStmt{{8},9,1},{0}});
  t.statements.push_back({IfStmt{{3},{16},{}},{0}});
  t.statements.push_back({BlockStmt{{9},10,1},{0}});
  t.statements.push_back({DebuggerStmt{},{0}});
  t.children.push_back({15});
  t.children.push_back({17});
  Check(Plan(t).statements[6].branch != ReadableBranch::kElseSuffix);
  const auto deep = Print(t);
  Check(deep.find("debugger;") < deep.rfind("debugger;"));
}
void CheckProjectedTerminalTail() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U,3U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{1}};
  t.children = {{1},{10}, {2},{9}, {4}, {7}, {8}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}},
                   {TreeLiteral{IntegerLiteral{11}},{0}},
                   {TreeLiteral{IntegerLiteral{22}},{0}}};
  t.statements = {{BlockStmt{{1},0,2},{0}}, {BlockStmt{{2},2,2,LabelId{0}},{0}},
      {IfStmt{{0},{3},{}},{0}}, {BlockStmt{{3},4,1},{0}},
      {IfStmt{{1},{5},StmtId{6}},{0}}, {BlockStmt{{4},5,1},{0}},
      {BlockStmt{{5},6,1},{0}}, {ReturnStmt{ExprId{2}},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}, {ReturnStmt{ExprId{3}},{0}}, {DebuggerStmt{},{0}}};
  // The outer false path returns 22. The inner false path used to
  // jump over that return. After lifting the terminal guard, that path
  // already completes at the following debugger statement.
  const auto text = Print(t);
  Check(text.find("exit") == std::string::npos);
  Check(text.find("return 11;") != std::string::npos &&
        text.find("return 22;") != std::string::npos &&
        text.find("debugger;") != std::string::npos);
  // An inert expression statement is elided by the printer. Give the
  // miss path a visible call whose evaluation count can be checked.
  const auto add_fallback = [](FunctionTree& tree) {
    tree.names = {u"fallback"};
    tree.expressions[3].expression = CallExpr{{static_cast<unsigned>(tree.expressions.size())},
                                             {0,0},CallReference::kValue};
    tree.expressions.push_back({GlobalNameExpr{{0}},{0}});
    tree.statements[9].statement = ExpressionStmt{{3}};
  };
  // The same edge can be the original true or false arm. The empty
  // arm runs the suffix, while the inner break must bypass it. Keep
  // the following debugger outside both arms.
  for (bool inverted : {false,true}) {
    auto variant = t;
    variant.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    variant.statements.push_back({BlockStmt{{6},7,0},{0}});
    auto& outer = std::get<IfStmt>(variant.statements[2].statement);
    outer.alternate = StmtId{11};
    if (inverted) std::swap(outer.consequent,*outer.alternate);
    add_fallback(variant);
    const auto folded = Plan(variant);
    Check(folded.statements[1].omit_label && folded.statements[8].omit_break);
    Check(folded.statements[2].branch == ReadableBranch::kElseSuffix &&
          folded.statements[2].exit_in_alternate == inverted);
    const auto printed = Print(variant);
    const auto predicate = printed.find(inverted ? "if (!true)" : "if (true)");
    const auto action = printed.find("return 11;");
    const auto split = printed.find("else {",action);
    const auto suffix = printed.find("fallback();",split);
    Check(printed.find("exit") == std::string::npos && predicate < action && action < split &&
          split < suffix && suffix < printed.find("debugger;") &&
          printed.find("fallback();",suffix+1) == std::string::npos);
    if (!inverted) {
      // With no shared jump, preserve the flat chain. The alternative
      // must remain provisional until its owner actually loses a label.
      auto chain = variant;
      chain.statements[8].statement = DebuggerStmt{};
      // Keep the wrapper so the same region planner runs.
      chain.statements[9].statement = BreakStmt{{1},LabelId{0}};
      chain.expressions.resize(3);
      Check(Plan(chain).statements[2].branch == ReadableBranch::kFlipChain);
      Check(Print(chain).find("else if (") != std::string::npos);
    }
    // Without an empty miss edge there are two live alternatives.
    // The existing arm must not be discarded to host the suffix.
    variant.children.push_back({12});
    variant.statements.push_back({DebuggerStmt{},{0}});
    std::get<BlockStmt>(variant.statements[11].statement).child_count = 1;
    const auto retained = Plan(variant);
    Check(retained.statements[2].branch != ReadableBranch::kElseSuffix);
    const auto both = Print(variant);
    Check(both.find("debugger;") != both.rfind("debugger;"));
  }
  // A second choice before the terminal split must bypass both that
  // split and the owner's fallback. Both jumps commit together.
  {
    auto prefix = t;
    prefix.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    prefix.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    prefix.children = {{1},{10}, {2},{9}, {11},{4}, {7}, {8}, {13},{14}};
    prefix.statements[3].statement = BlockStmt{{3},4,2};
    prefix.statements[5].statement = BlockStmt{{4},6,1};
    prefix.statements[6].statement = BlockStmt{{5},7,1};
    add_fallback(prefix);
    prefix.statements.push_back({IfStmt{{4},{12},{}},{0}});
    prefix.statements.push_back({BlockStmt{{6},8,2},{0}});
    prefix.statements.push_back({DebuggerStmt{},{0}});
    prefix.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
    const auto plan = Plan(prefix);
    Check(plan.statements[1].omit_label && plan.statements[8].omit_break &&
          plan.statements[14].omit_break);
    const auto source = Print(prefix);
    const auto effect = source.find("debugger;");
    const auto inner = source.find("else {",effect);
    const auto stop = source.find("return 11;",inner);
    const auto outer = source.find("else {",stop);
    const auto miss = source.find("fallback();",outer);
    Check(source.find("exit") == std::string::npos && effect < inner && inner < stop &&
          stop < outer && outer < miss && miss < source.rfind("debugger;") &&
          source.find("fallback();",miss+1) == std::string::npos);
    // A normal path through the final split still needs the fallback.
    prefix.statements[7].statement = ExpressionStmt{{2}};
    const auto open = Plan(prefix);
    Check(open.statements[2].branch != ReadableBranch::kElseSuffix);
  }
  // Removing the opposite completion invalidates the same-tail proof.
  // The debugger in the suffix must still be skipped on the jump edge.
  t.statements[9].statement = DebuggerStmt{};
  t.expressions.pop_back();
  const auto retained = Plan(t);
  Check(!retained.statements[1].omit_label || !retained.statements[8].omit_break ||
        retained.statements[2].branch != ReadableBranch::kKeep ||
        retained.statements[4].branch != ReadableBranch::kDropElse);
}
void CheckProjectedDecisionJoin() {
  // A guard splits two detached paths. One ends with a synthetic
  // completion after the final debugger, the other carries two explicit
  // edges to that same successor. The first return is a separate path.
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U,4U,5U,6U,6U,6U,4U,4U,3U,3U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  // The extra labelled scope separates the synthetic edge from the
  // ordinary fallthrough. Otherwise the original jump is already a no-op.
  t.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
  for (unsigned i : {4U,12U,13U}) t.scopes[i].parent = ScopeId{14};
  t.labels = {{1},{2},{3},{4},{5},{30}};
  t.children = {{1},{6}, {2},{7}, {30},{31},{32}, {4},{10}, {5},{11}, {12},{13},
                {17}, {18}, {19}, {22},{23}, {24},{25}, {28}, {29}, {3},{8},{9}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}},
                   {TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}}};
  t.statements = {{BlockStmt{{1},0,2},{0}}, {BlockStmt{{2},2,2,LabelId{0}},{0}},
      {BlockStmt{{3},4,3,LabelId{1}},{0}}, {BlockStmt{{4},7,2,LabelId{2}},{0}},
      {BlockStmt{{5},9,2,LabelId{3}},{0}}, {BlockStmt{{6},11,2,LabelId{4}},{0}},
      {DebuggerStmt{},{0}}, {DebuggerStmt{},{0}}, {DebuggerStmt{},{0}},
      {IfStmt{{3},{26},StmtId{27}},{0}}, {IfStmt{{2},{20},StmtId{21}},{0}},
      {ReturnStmt{},{0}}, {IfStmt{{0},{14},{}},{0}}, {IfStmt{{1},{15},StmtId{16}},{0}},
      {BlockStmt{{7},13,1},{0}}, {BlockStmt{{8},14,1},{0}}, {BlockStmt{{9},15,1},{0}},
      {BreakStmt{{5},LabelId{4}},{0}}, {BreakStmt{{4},LabelId{3}},{0}},
      {BreakStmt{{3},LabelId{2}},{0}}, {BlockStmt{{10},16,2},{0}}, {BlockStmt{{11},18,2},{0}},
      {DebuggerStmt{},{0}}, {BreakStmt{{30},LabelId{5}},{0}}, {DebuggerStmt{},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}, {BlockStmt{{12},20,1},{0}}, {BlockStmt{{13},21,1},{0}},
      {BreakStmt{{2},LabelId{1}},{0}}, {ReturnStmt{},{0}}, {BlockStmt{{14},22,3,LabelId{5}},{0}},
      {DebuggerStmt{},{0}}, {BreakStmt{{1},LabelId{0}},{0}}};
  const auto effects = [](std::string_view text) {
    unsigned count = 0;
    for (auto at = text.find("debugger;"); at != text.npos; at = text.find("debugger;",at+1)) ++count;
    return count;
  };
  for (bool inverse : {true,false}) {
    const auto plan = Plan(t);
    Check(plan.statements[13].branch == ReadableBranch::kRelocatedElseIf &&
          plan.statements[13].exit_in_alternate == inverse);
    Check(plan.statements[1].omit_label && plan.statements[32].omit_break &&
          plan.statements[25].omit_break && plan.statements[28].branch == ReadableBranch::kRelocate);
    const auto text = Print(t);
    Check(text.find("exit") == std::string::npos && text.find("else if (true)") != std::string::npos);
    Check(effects(text) == 6);
    // A declaration belonging entirely to the moved suffix stays in the
    // guard. A read after the guard, alias or competing projection forbids it.
    auto local = t;
    local.names = {u"temporary"};
    local.symbols = {{{1},{0},BindingKind::kCompilerTemporary,DeclarationKind::kLet,
                      NameEvidence::kSynthesized,{}}};
    local.expressions.push_back({AssignmentExpr{SymbolTarget{{0}},{0}},{0}});
    local.expressions.push_back({SymbolExpr{{0}},{0}});
    local.statements[11].statement = ReturnStmt{ExprId{5}};
    local.statements.push_back({ExpressionStmt{{4}},{0}});
    for (auto& stmt : local.statements)
      if (auto* list = std::get_if<BlockStmt>(&stmt.statement); list && list->first_child > 10)
        ++list->first_child;
    local.children.insert(local.children.begin()+10,StmtId{33});
    local.statements[4].statement = BlockStmt{{5},9,3,LabelId{3}};
    Inputs input(local);
    input.b.statements[33] = BindingInitializer{{0},{4},DeclarationKind::kConst};
    input.b.scope_uses.resize(1);
    auto& use = input.b.scope_uses[0];
    use.first = StmtId{33};
    use.last = StmtId{11};
    use.private_temporary = use.closed_storage = true;
    const auto moved = [&] {
      return BuildReadableStatements(local,input.b,input.n,input.l,nullptr)
          .statements[12].branch == ReadableBranch::kGuardTransfer;
    };
    Check(moved());
    use.last = StmtId{6};
    Check(!moved());
    use.last = StmtId{11};
    use.closed_storage = false;
    Check(!moved());
    use.closed_storage = true;
    input.l.initializer_owners[33] = StmtId{1};
    Check(!moved());
    // A prefix effect is not part of the next test. It must never
    // disappear into an unbraced else-if or execute on the other arm.
    auto prefix = t;
    for (auto& stmt : prefix.statements)
      if (auto* list = std::get_if<BlockStmt>(&stmt.statement); list && list->first_child > 8)
        ++list->first_child;
    prefix.statements[3].statement = BlockStmt{{4},7,3,LabelId{2}};
    prefix.children.insert(prefix.children.begin()+8,StmtId{33});
    prefix.statements.push_back({DebuggerStmt{},{0}});
    Check(Plan(prefix).statements[13].branch != ReadableBranch::kRelocatedElseIf);
    const auto spelled = Print(prefix);
    Check(effects(spelled) == 7);
    auto& split = std::get<IfStmt>(t.statements[13].statement);
    std::swap(split.consequent,*split.alternate);
  }
}
void CheckMovedAlternative() {
  auto t = Branch(0);
  for (unsigned parent : {1U,2U,3U}) t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{1},{2}};
  t.children = {{1},{2},{9},{3},{7},{8},{5},{6}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,2,LabelId{0}},{0}},
      {BlockStmt{{3},3,3,LabelId{1}},{0}}, {IfStmt{{0},{4},{}},{0}},
      {BlockStmt{{4},6,2},{0}}, {DebuggerStmt{},{0}}, {BreakStmt{{2},LabelId{1}},{0}},
      {DebuggerStmt{},{0}}, {BreakStmt{{1},LabelId{0}},{0}}, {DebuggerStmt{},{0}}};
  // The true path executes the prefix and the moved action. The false
  // path executes only the intervening action. Both then leave the list.
  const auto plan = Plan(t);
  Check(plan.statements[1].omit_label && plan.statements[2].omit_label &&
        plan.statements[3].branch == ReadableBranch::kElseSuffix &&
        plan.statements[6].branch == ReadableBranch::kRelocate);
  const auto text = Print(t);
  const auto first = text.find("debugger;");
  const auto second = text.find("debugger;",first+1);
  const auto split = text.find("else {");
  const auto last = text.rfind("debugger;");
  Check(text.find("exit") == std::string::npos && first < second && second < split &&
        split < last && last != std::string::npos && text.find("debugger;",second+1) == last);
  // A local declaration owned by the remaining list is not permission
  // to narrow its scope. Keep the synthetic transfer in that case.
  t.names = {u"local"};
  t.symbols = {{{3},{0},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}}};
  t.statements[7].statement = DeclarationStmt{{0},{}};
  Check(Plan(t).statements[3].branch != ReadableBranch::kElseSuffix);
}
void CheckSharedArmContinuation() {
  auto t = Branch(0);
  for (const unsigned parent : {1U,2U,3U,4U,4U})
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  t.labels = {{1},{2}};
  t.children = {{1},{2},{11},{12},{3},{10},{5},{8},{9},{13}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{BooleanLiteral{false}},{0}},
                   {TreeLiteral{IntegerLiteral{42}},{0}}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,3,LabelId{0}},{0}},
      {BlockStmt{{3},4,2,LabelId{1}},{0}}, {IfStmt{{0},{4},{}},{0}},
      {BlockStmt{{4},6,1},{0}}, {IfStmt{{1},{6},StmtId{7}},{0}},
      {BlockStmt{{5},7,1},{0}}, {BlockStmt{{6},8,2},{0}},
      {BreakStmt{{2},LabelId{1}},{0}}, {DebuggerStmt{},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}, {DebuggerStmt{},{0}},
      {ReturnStmt{ExprId{2}},{0}}, {BreakStmt{{2},LabelId{1}},{0}}};
  const auto plan = Plan(t);
  Check(plan.statements[5].branch == ReadableBranch::kJoinedArms);
  Check(plan.statements[2].omit_label && plan.statements[8].omit_break &&
        plan.statements[13].omit_break);
  const auto text = Print(t);
  Check(text.find("if (!false)") != std::string::npos);
  Check(text.find("return 42;") != std::string::npos);
  Check(text.find("return 42;") == text.rfind("return 42;"));
  {
    // A shared suffix inside a larger arm is reachable from two
    // consecutive guards. Its effects belong to exactly one taken arm.
    auto guards = t;
    guards.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    guards.children = {{1},{2},{11},{12},{3},{10},{5},{14},{9},{8},{13}};
    guards.statements[4].statement = BlockStmt{{4},6,3};
    guards.statements[5].statement = IfStmt{{1},{6},{}};
    guards.statements[6].statement = BlockStmt{{5},9,1};
    guards.statements[7].statement = BlockStmt{{6},10,1};
    guards.statements.push_back({IfStmt{{3},{7},{}},{0}});
    const auto run = Plan(guards);
    Check(run.statements[2].omit_label && run.statements[5].branch == ReadableBranch::kSharedCondition &&
          run.statements[8].omit_break && run.statements[13].branch == ReadableBranch::kRelocate);
    const auto output = Print(guards);
    Check(output.find(" || ") < output.find("debugger;") && output.find("debugger;") < output.find("return 42;") &&
          output.find("return 42;") < output.rfind("debugger;") && output.find("return 42;") == output.rfind("return 42;"));
    std::swap(guards.children[7],guards.children[8]);
    Check(Plan(guards).statements[5].branch != ReadableBranch::kSharedCondition);
    std::swap(guards.children[7],guards.children[8]);
    guards.statements[10].statement = DebuggerStmt{};
    Check(Plan(guards).statements[5].branch != ReadableBranch::kSharedCondition);
  }
  {
    // Three leaves in a nested decision all enter one continuation.
    auto nested = t;
    nested.scopes.push_back({ScopeKind::kBlock,ScopeId{6}});
    nested.scopes.push_back({ScopeKind::kBlock,ScopeId{6}});
    nested.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    nested.children[9] = {14};
    nested.children.insert(nested.children.end(), {{13},{17},{18}});
    nested.statements.insert(nested.statements.end(), {
        {IfStmt{{3},{15},StmtId{16}},{0}}, {BlockStmt{{7},10,1},{0}},
        {BlockStmt{{8},11,2},{0}}, {DebuggerStmt{},{0}}, {BreakStmt{{2},LabelId{1}},{0}}});
    const auto joined = Plan(nested);
    Check(joined.statements[5].branch == ReadableBranch::kJoinedArms);
    Check(joined.statements[8].omit_break && joined.statements[13].omit_break &&
          joined.statements[18].omit_break);
    const auto output = Print(nested);
    Check(output.find("return 42;") != std::string::npos &&
          output.find("return 42;") == output.rfind("return 42;"));
    // A third leaf can finish independently. Its return/throw must
    // remain inside the original arm and bypass the shared continuation.
    nested.statements[18].statement = ReturnStmt{};
    const auto mixed = Plan(nested);
    Check(mixed.statements[5].branch == ReadableBranch::kJoinedArms &&
          mixed.statements[8].omit_break && mixed.statements[13].omit_break);
    const auto returned = Print(nested);
    Check(returned.find("exit") == std::string::npos &&
          returned.find("return;") < returned.find("return 42;") &&
          returned.find("return 42;") != std::string::npos &&
          returned.find("return 42;") == returned.rfind("return 42;"));
    nested.expressions.push_back({TreeLiteral{IntegerLiteral{17}},{0}});
    nested.statements[18].statement = ThrowStmt{{4}};
    const auto thrown = Print(nested);
    Check(thrown.find("exit") == std::string::npos &&
          thrown.find("throw 17;") < thrown.find("return 42;") &&
          thrown.find("return 42;") != std::string::npos);
    nested.expressions.pop_back();
    nested.statements[18].statement = DebuggerStmt{};
    Check(Plan(nested).statements[5].branch != ReadableBranch::kJoinedArms);
    nested.statements[18].statement = BreakStmt{{1},LabelId{0}};
    Check(Plan(nested).statements[5].branch != ReadableBranch::kJoinedArms);
  }
  {
    // An early skip and both sides of the following decision meet.
    auto skip = t;
    skip.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    skip.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    skip.children = {{1},{2},{11},{12},{3},{10},{14},{5},{8},{9},{13},{16}};
    skip.statements[4].statement = BlockStmt{{4},6,2};
    skip.statements[6].statement = BlockStmt{{5},8,1};
    skip.statements[7].statement = BlockStmt{{6},9,2};
    skip.statements.insert(skip.statements.end(), {
        {IfStmt{{3},{15},{}},{0}}, {BlockStmt{{7},11,1},{0}}, {BreakStmt{{2},LabelId{1}},{0}}});
    const auto joined = Plan(skip);
    Check(joined.statements[14].branch == ReadableBranch::kJoinedArms);
    Check(joined.statements[5].branch == ReadableBranch::kMoved && joined.statements[16].omit_break);
    const auto output = Print(skip);
    const auto guard = output.find("if (!true)");
    const auto decision = output.find("if (!false)",guard);
    const auto done = output.find("return 42;");
    Check(guard < decision && decision < done && done != std::string::npos && done == output.rfind("return 42;"));
    auto series = skip;
    series.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    series.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
    series.children.insert(series.children.begin()+7,StmtId{17});
    series.children.push_back({19});
    std::get<BlockStmt>(series.statements[4].statement).child_count = 3;
    for (unsigned index : {6U,7U,15U})
      ++std::get<BlockStmt>(series.statements[index].statement).first_child;
    series.statements.insert(series.statements.end(),{
        {IfStmt{{4},{18},{}},{0}}, {BlockStmt{{8},13,1},{0}}, {BreakStmt{{2},LabelId{1}},{0}}});
    const auto sequence = Plan(series);
    Check(sequence.statements[14].branch == ReadableBranch::kJoinedArms &&
          sequence.statements[17].branch == ReadableBranch::kMoved &&
          sequence.statements[16].omit_break && sequence.statements[19].omit_break);
    const auto text = Print(series);
    const auto gate = text.find("if ((!true) && (!false))");
    const auto inner = text.find("if (!false)",gate);
    Check(gate < inner && inner < text.find("return 42;") && text.find("exit") == std::string::npos &&
          text.find("return 42;") != std::string::npos &&
          text.find("return 42;") == text.rfind("return 42;"));
    // An effect between the guard and decision must not disappear.
    skip.children.insert(skip.children.begin()+7,StmtId{17});
    skip.statements.push_back({DebuggerStmt{},{0}});
    skip.statements[4].statement = BlockStmt{{4},6,3};
    skip.statements[6].statement = BlockStmt{{5},9,1};
    skip.statements[7].statement = BlockStmt{{6},10,2};
    skip.statements[15].statement = BlockStmt{{7},12,1};
    Check(Plan(skip).statements[14].branch != ReadableBranch::kJoinedArms);
  }
  // The moved debugger falls through to the outer return, even though
  // its insertion point is inside the earlier conditional.
  auto suffix = t;
  suffix.names = {u"arg"};
  suffix.symbols = {{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,
                     NameEvidence::kSynthesized,{}}};
  suffix.parameters.push_back({{0},{}});
  suffix.children = {{1},{12},{2},{11},{3},{10},{5},{8},{9},{13}};
  suffix.statements[0].statement = BlockStmt{{1},0,2};
  suffix.statements[1].statement = BlockStmt{{2},2,2,LabelId{0}};
  {
    // A detached debugger has the same loop completion as the direct
    // transfer, even though only one of those jumps exists in the tree.
    auto loop = suffix;
    loop.expressions.pop_back();  // The loop transfer replaces the numeric return.
    loop.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    loop.scopes[2].parent = ScopeId{7};
    loop.children.push_back({14});
    loop.statements[0].statement = BlockStmt{{1},10,1};
    loop.statements.push_back({LoopStmt{{15},{}},{0}});
    loop.statements.push_back({BlockStmt{{7},0,2},{0}});
    loop.statements[12].statement = BreakStmt{{14},{}};
    const auto stop = Plan(loop);
    Check(stop.statements[1].branch == ReadableBranch::kDetachedBreak);
    const auto stopped = Print(loop);
    Check(stopped.find("break;") != std::string::npos &&
          stopped.find("debugger;") < stopped.rfind("break;"));
    loop.statements[12].statement = ContinueStmt{{14},{}};
    const auto advance = Plan(loop);
    Check(advance.statements[1].branch == ReadableBranch::kDetachedContinue);
    Check(Print(loop).find("continue;") != std::string::npos);
    // An intervening effect must still run after both arms.
    loop.children.insert(loop.children.begin()+1,StmtId{16});
    for (unsigned index : {0U,1U,2U,4U,6U,7U})
      ++std::get<BlockStmt>(loop.statements[index].statement).first_child;
    std::get<BlockStmt>(loop.statements[15].statement).child_count = 3;
    loop.statements.push_back({DebuggerStmt{},{0}});
    Check(Plan(loop).statements[1].branch != ReadableBranch::kDetachedContinue);
  }
  {
    // The inner continuation returns 42. The original jump past it
    // must return the outer literal, never the relocated value.
    auto distinct = suffix;
    distinct.children = {{1},{14},{2},{11},{12},{3},{10},{5},{8},{9},{13}};
    distinct.statements[1].statement = BlockStmt{{2},2,3,LabelId{0}};
    for (unsigned i : {2U,4U,6U,7U}) ++std::get<BlockStmt>(distinct.statements[i].statement).first_child;
    distinct.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    distinct.statements.push_back({ReturnStmt{ExprId{3}},{0}});
    const auto exits = Plan(distinct);
    Check(exits.statements[1].branch == ReadableBranch::kDetached);
    Check(exits.statements[10].branch == ReadableBranch::kReturnTrue);
    const auto output = Print(distinct);
    Check(output.find("exit") == std::string::npos);
    Check(output.find("return 42;") < output.find("return true;") &&
          output.find("return true;") != std::string::npos);
    // A later arm can return a stable parameter across the same
    // detached owner. Falling through reaches a different return.
    distinct.expressions[3].expression = SymbolExpr{{0}};
    distinct.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
    distinct.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
    distinct.children = {{1},{14},{2},{11},{12},{3},{15},{18},{5},{8},{9},{13},{17},{10}};
    distinct.statements[2].statement = BlockStmt{{3},5,3,LabelId{1}};
    distinct.statements[4].statement = BlockStmt{{4},8,1};
    distinct.statements[6].statement = BlockStmt{{5},9,1};
    distinct.statements[7].statement = BlockStmt{{6},10,2};
    distinct.statements.insert(distinct.statements.end(), {
        {IfStmt{{4},{16},{}},{0}}, {BlockStmt{{7},12,2},{0}},
        {DebuggerStmt{},{0}}, {ReturnStmt{},{0}}});
    Inputs proof(distinct);
    proof.b.literals.resize(1);
    proof.b.scope_uses.resize(1);
    proof.b.scope_uses[0].closed_storage = proof.b.scope_uses[0].stable_entry = true;
    const auto projected = [&] {
      return BuildReadableStatements(distinct,proof.b,proof.n,proof.l,nullptr);
    };
    const auto parameter = projected();
    Check(parameter.statements[10].branch == ReadableBranch::kReturnLocal);
    Check(parameter.continuation[10] == StmtId{14});
    proof.b.scope_uses[0].closed_storage = false;
    Check(projected().statements[10].branch != ReadableBranch::kReturnLocal);
  }
  {
    auto parameter = suffix;
    parameter.expressions[2].expression = SymbolExpr{{0}};
    Inputs proof(parameter);
    proof.b.literals.resize(1);
    proof.b.scope_uses.resize(1);
    auto& use = proof.b.scope_uses[0];
    use.stable_entry = use.closed_storage = true;
    const auto projected = [&] {
      return BuildReadableStatements(parameter,proof.b,proof.n,proof.l,nullptr);
    };
    const auto plan = projected();
    Check(plan.statements[1].branch == ReadableBranch::kDetachedReturn);
    Check(plan.continuation[1] == StmtId{12} && plan.statements[12].branch != ReadableBranch::kDeadReturn);
    const auto output = Print(parameter);
    const auto first = output.find("return arg;");
    Check(output.find("exit") == std::string::npos && output.rfind("debugger;") < first &&
          first < output.rfind("return arg;"));
    use.closed_storage = false;
    Check(projected().statements[1].branch != ReadableBranch::kDetachedReturn);
    use.closed_storage = true;
    proof.b.replacements[2] = ExprId{0};
    Check(projected().statements[1].branch != ReadableBranch::kDetachedReturn);
  }
  suffix.expressions[2].expression = TreeLiteral{UndefinedLiteral{}};
  Check(Plan(suffix).statements[1].branch == ReadableBranch::kDetachedReturn);
  const auto early = Print(suffix);
  Check(early.find("exit") == std::string::npos && early.find("return;") != std::string::npos);
  suffix.expressions[2].expression = TreeLiteral{BooleanLiteral{false}};
  const auto literal = Print(suffix);
  Check(literal.find("exit") == std::string::npos);
  Check(literal.find("return false;") != std::string::npos);
  suffix.expressions[2].expression = TreeLiteral{IntegerLiteral{42}};
  Check(Plan(suffix).statements[1].branch != ReadableBranch::kDetachedReturn);
  // A guard skips the debugger, then both paths reach the same return.
  // The skip edge is explicit, the other is created by moving the suffix.
  auto moved = t;
  moved.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
  moved.scopes[4].parent = ScopeId{7};
  moved.labels.push_back({14});
  moved.statements.push_back({BlockStmt{{7},4,2,LabelId{2}},{0}});
  moved.statements[2].statement = BlockStmt{{3},9,2,LabelId{1}};
  moved.statements[7].statement = BlockStmt{{6},8,1};
  moved.statements[13].statement = BreakStmt{{14},LabelId{2}};
  moved.children[8] = {13};
  moved.children[9] = {14};
  moved.children.push_back({9});
  const auto combined = Plan(moved);
  Check(combined.statements[5].branch == ReadableBranch::kJoinedArms);
  Check(combined.statements[13].branch == ReadableBranch::kRelocate);
  Check(combined.statements[8].omit_break && combined.statements[2].omit_label);
  const auto joined = Print(moved);
  Check(joined.find("if (!false)") != std::string::npos);
  Check(joined.find("debugger;") < joined.rfind("debugger;"));
  Check(joined.rfind("debugger;") < joined.find("return 42;"));
  // The suffix's own guard must still skip its original outer block
  // after relocation. Falling through here could execute a sibling path.
  auto guarded = moved;
  guarded.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  guarded.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
  guarded.children.insert(guarded.children.begin()+2,{15});
  guarded.children.push_back({17});
  guarded.statements[1].statement = BlockStmt{{2},1,4,LabelId{0}};
  for (unsigned i : {2U,4U,6U,7U,14U})
    ++std::get<BlockStmt>(guarded.statements[i].statement).first_child;
  guarded.statements.insert(guarded.statements.end(),{
      {IfStmt{{3},{16},{}},{0}}, {BlockStmt{{8},12,1},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}});
  const auto guarded_plan = Plan(guarded);
  Check(guarded_plan.statements[5].branch == ReadableBranch::kJoinedArms);
  Check(guarded_plan.statements[15].branch == ReadableBranch::kKeep);
  Check(!guarded_plan.statements[17].omit_break);
  Check(Print(guarded).find("break exit0;") != std::string::npos);
  auto sequence = moved;
  sequence.labels.insert(sequence.labels.end(),{{15},{16}});
  for (const unsigned parent : {7U,8U,8U,8U})
    sequence.scopes.push_back({ScopeKind::kBlock,ScopeId{parent}});
  sequence.scopes[4].parent = ScopeId{9};
  sequence.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
  sequence.statements[10].statement = BreakStmt{{15},LabelId{3}};
  sequence.statements[13].statement = BreakStmt{{16},LabelId{4}};
  sequence.statements[14].statement = BlockStmt{{7},11,2,LabelId{2}};
  sequence.children.insert(sequence.children.end(),{{15},{22},{16},{17},{20},{21}});
  sequence.statements.insert(sequence.statements.end(),{
      {BlockStmt{{8},13,2,LabelId{3}},{0}}, {BlockStmt{{9},4,2,LabelId{4}},{0}},
      {IfStmt{{3},{18},StmtId{19}},{0}}, {BlockStmt{{10},15,1},{0}},
      {BlockStmt{{11},16,1},{0}}, {BreakStmt{{2},LabelId{1}},{0}},
      {BreakStmt{{14},LabelId{2}},{0}}, {BreakStmt{{1},LabelId{0}},{0}}});
  // A second edge to block 15 keeps this join in place while the
  // adjacent tests in blocks 16 and 15 are combined.
  sequence.scopes.push_back({ScopeKind::kBlock,ScopeId{9}});
  sequence.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
  sequence.children[4] = {23};
  sequence.children[5] = {3};
  sequence.children.insert(sequence.children.begin()+6, {10});
  sequence.children.push_back({25});
  sequence.statements[16].statement = BlockStmt{{9},4,3,LabelId{4}};
  for (unsigned i : {2U,4U,6U,7U,14U,15U,18U,19U})
    ++std::get<BlockStmt>(sequence.statements[i].statement).first_child;
  sequence.statements.insert(sequence.statements.end(),{
      {IfStmt{{4},{24},{}},{0}}, {BlockStmt{{12},18,1},{0}},
      {BreakStmt{{15},LabelId{3}},{0}}});
  const auto path = Plan(sequence);
  Check(path.statements[5].join_next && path.statements[17].join_previous);
  const auto combined_text = Print(sequence);
  Check(combined_text.find("if ((!false) && (!true))") != std::string::npos);
  auto open = t;
  open.statements[10].statement = DebuggerStmt{};
  Check(Plan(open).statements[5].branch != ReadableBranch::kJoinedArms);
  auto different = t;
  different.statements[8].statement = BreakStmt{{1},LabelId{0}};
  Check(Plan(different).statements[5].branch != ReadableBranch::kJoinedArms);
}
void CheckJoinedExits() {
  auto t=Branch(0);
  t.labels={{1}};
  t.scopes.insert(t.scopes.end(),{{ScopeKind::kBlock,ScopeId{1}},
      {ScopeKind::kBlock,ScopeId{2}}, {ScopeKind::kBlock,ScopeId{2}}});
  t.children={{1},{2},{5},{8},{4},{7}};
  t.expressions={{TreeLiteral{BooleanLiteral{true}},{0}},{TreeLiteral{BooleanLiteral{false}},{0}}};
  t.statements={{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,3,LabelId{0}},{0}},
      {IfStmt{{0},{3},{}},{0}}, {BlockStmt{{3},4,1},{0}}, {BreakStmt{{1},LabelId{0}},{0}},
      {IfStmt{{1},{6},{}},{0}}, {BlockStmt{{4},5,1},{0}}, {BreakStmt{{1},LabelId{0}},{0}},
      {DebuggerStmt{},{0}}};
  auto text=Print(t);
  Check(text.find("exit")==std::string::npos && text.find(" && ")!=std::string::npos);
  Check(text.find("debugger;")!=std::string::npos);
  {
    // The scoped initializer remains after both short-circuit tests.
    auto guarded = t;
    guarded.names = {u"sample"};
    guarded.symbols = {{{2},{0},BindingKind::kLocal,DeclarationKind::kConst,
                        NameEvidence::kSynthesized,{}}};
    guarded.expressions.push_back({TreeLiteral{IntegerLiteral{17}},{0}});
    guarded.expressions.push_back({SymbolExpr{{0}},{0}});
    guarded.children = {{1},{2},{5},{8},{9},{4},{7}};
    guarded.statements[1].statement = BlockStmt{{2},1,4,LabelId{0}};
    guarded.statements[3].statement = BlockStmt{{3},5,1};
    guarded.statements[6].statement = BlockStmt{{4},6,1};
    guarded.statements[8].statement = DeclarationStmt{{0},ExprId{2}};
    guarded.statements.push_back({ExpressionStmt{{3}},{0}});
    Inputs proof(guarded);
    proof.b.scope_uses.resize(1);
    auto& use = proof.b.scope_uses[0];
    use.first = StmtId{8};
    use.last = StmtId{9};
    use.closed_storage = true;
    const auto combined = [&] {
      const auto plan = BuildReadableStatements(guarded,proof.b,proof.n,proof.l,nullptr);
      return plan.statements[1].omit_label && plan.statements[2].join_next &&
          plan.statements[5].join_previous;
    };
    Check(!combined());
    proof.b.capture_uses_complete = true;
    Check(combined());
    use.first = StmtId{2};
    Check(!combined());
    use.first = StmtId{8};
    use.capture_at_or_before_first_use = true;
    Check(!combined());
    use.capture_at_or_before_first_use = false;
    use.read_at_first = true;
    Check(!combined());
    use.read_at_first = false;
    use.unlocated = true;
    Check(!combined());
    use.unlocated = false;
    guarded.symbols[0].scope = ScopeId{1};
    Check(!combined());
  }
  // A long adjacent guard chain still emits just one if.
  auto chain = Branch(0);
  chain.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  chain.labels = {{1}};
  chain.children = {{1}};
  chain.statements[0].statement = BlockStmt{{1},0,1};
  chain.statements.push_back({BlockStmt{{2},1,9,LabelId{0}},{0}});
  for (unsigned i = 0; i < 8; ++i) {
    chain.children.push_back({2+3*i});
    chain.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    chain.expressions.push_back({TreeLiteral{BooleanLiteral{bool(i%2)}},{0}});
    chain.statements.push_back({IfStmt{{i},{3+3*i},{}},{0}});
    chain.statements.push_back({BlockStmt{{3+i},10+i,1},{0}});
    chain.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
  }
  chain.children.push_back({26});
  chain.statements.push_back({DebuggerStmt{},{0}});
  for (unsigned i = 0; i < 8; ++i) chain.children.push_back({4+3*i});
  const auto compact = Print(chain);
  Check(compact.find("exit")==std::string::npos && compact.find(" && ")!=std::string::npos);
  Check(compact.find("if (")==compact.rfind("if ("));
  auto marked=Inputs(t);
  marked.b.frame_markers.push_back({2});
  Check(!BuildReadableStatements(t,marked.b,marked.n,marked.l,nullptr).statements[1].omit_label);
  auto protected_tree=Branch(0);
  protected_tree.labels={{1}};
  protected_tree.scopes=t.scopes;
  protected_tree.children={{1},{2},{4}};
  protected_tree.statements={{BlockStmt{{1},0,1},{0}},{BlockStmt{{2},1,1,LabelId{0}},{0}},
      {TryStmt{{3},{},StmtId{5}},{0}},{BlockStmt{{3},2,1},{0}},
      {BreakStmt{{1},LabelId{0}},{0}},{BlockStmt{{4},3,0},{0}}};
  // Both completions execute finally and resume at the same boundary.
  Check(Plan(protected_tree).statements[4].omit_break);
  // A jump out of finally can replace an incoming return or exception.
  // Even a physically last jump must survive in that position.
  protected_tree.statements[2].statement = TryStmt{{5},{},StmtId{3}};
  Check(!Plan(protected_tree).statements[4].omit_break);
  auto local = Branch(0);
  local.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  local.labels = {{1}};
  local.children = {{1},{2},{3}};
  local.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,2,LabelId{0}},{0}},
                      {DebuggerStmt{},{0}}, {BreakStmt{{1},LabelId{0}},{0}}};
  Inputs frame(local);
  frame.b.frame_markers.push_back({2});
  auto projected = [&] { return BuildReadableStatements(local,frame.b,frame.n,frame.l,nullptr); };
  Check(projected().statements[1].omit_label && projected().statements[3].omit_break);
  frame.b.frame_transfers_before.push_back({3});
  Check(!projected().statements[1].omit_label && !projected().statements[3].omit_break);
  {
    // An unrelated resumable site before a nested tail does not require a
    // label. A reset on the path, or a following sibling, does.
    auto nested = local;
    nested.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
    nested.children = {{1},{2},{4},{3}};
    nested.statements.push_back({BlockStmt{{3},3,1},{0}});
    Inputs sites(nested);
    sites.b.frame_markers.push_back({2});
    auto tail = [&] { return BuildReadableStatements(nested,sites.b,sites.n,sites.l,nullptr); };
    auto direct = tail();
    Check(direct.statements[1].omit_label && direct.statements[3].omit_break);
    sites.b.frame_resets_after.push_back({4});
    Check(!tail().statements[3].omit_break);
    sites.b.frame_resets_after.clear();
    sites.b.frame_transfers_before.push_back({3});
    Check(!tail().statements[3].omit_break);
    sites.b.frame_transfers_before.clear();
    nested.children = {{1},{4},{2},{3}};
    Check(!tail().statements[3].omit_break);
  }
  local.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  local.children = {{1},{4},{5},{2},{3}};
  local.statements.push_back({BlockStmt{{3},3,2},{0}});
  local.statements.push_back({DebuggerStmt{},{0}});
  local.statements[2].statement = ReturnStmt{};
  Check(Plan(local).statements[3].omit_break);
  local.statements[2].statement = DebuggerStmt{};
  Check(!Plan(local).statements[3].omit_break);
}
void CheckContinuations() {
  auto t = Branch(0);
  for (unsigned i=1; i<=4; ++i) t.scopes.push_back({ScopeKind::kBlock,ScopeId{i}});
  t.labels = {{1},{2}};
  t.children = {{1},{2},{9},{3},{7},{8},{5},{6}};
  t.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}}};
  t.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,2,LabelId{0}},{0}},
      {BlockStmt{{3},3,3,LabelId{1}},{0}}, {LoopStmt{{4},{}},{0}},
      {BlockStmt{{4},6,1},{0}}, {IfStmt{{0},{10},{}},{0}},
      {BreakStmt{{2},LabelId{1}},{0}}, {DebuggerStmt{},{0}},
      {BreakStmt{{1},LabelId{0}},{0}}, {DebuggerStmt{},{0}},
      {BlockStmt{{5},7,1},{0}}};
  const auto loop = Plan(t);
  Check(loop.match_binding && loop.statements[6].branch == ReadableBranch::kMatchBreak);
  Check(loop.statements[1].omit_label && loop.statements[2].omit_label);
  {
    // Keep prefix effects before the search and the success action after
    // it. In particular a caller may acquire a lock before the first test.
    auto prefix = t;
    prefix.names = {u"lock"};
    prefix.symbols = {{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,
                       NameEvidence::kSynthesized,{}}};
    prefix.parameters.push_back({{0},{}});
    prefix.expressions.push_back({SymbolExpr{{0}},{0}});
    prefix.expressions.push_back({CallExpr{{1},{0,0},CallReference::kValue},{0}});
    prefix.children = {{1},{11},{2},{9},{3},{7},{8},{5},{6}};
    prefix.statements[1].statement = BlockStmt{{2},1,3,LabelId{0}};
    prefix.statements[2].statement = BlockStmt{{3},4,3,LabelId{1}};
    prefix.statements[4].statement = BlockStmt{{4},7,1};
    prefix.statements[10].statement = BlockStmt{{5},8,1};
    prefix.statements.push_back({ExpressionStmt{{2}},{0}});
    const auto kept = Plan(prefix);
    Check(kept.statements[1].omit_label && kept.statements[2].omit_label &&
          kept.statements[11].branch == ReadableBranch::kKeep);
    const auto text = Print(prefix);
    Check(text.find("exit") == std::string::npos && text.find("lock()") == text.rfind("lock()") &&
          text.find("lock()") < text.find("while (") && text.find("while (") < text.find("if (!matched") &&
          text.find("if (!matched") < text.find("} else {") && text.find("} else {") < text.rfind("debugger;"));
    Inputs projected(prefix);
    projected.b.omitted[11] = true;
    const auto skipped = BuildReadableStatements(prefix,projected.b,projected.n,projected.l,nullptr);
    Check(skipped.statements[2].branch != ReadableBranch::kMatchBody &&
          skipped.statements[2].branch != ReadableBranch::kSearchElse);
  }
  auto hit_only = t;
  hit_only.children = {{1},{2},{9},{3},{8},{7},{5},{6}};
  hit_only.statements[4].statement = BlockStmt{{4},5,2};
  hit_only.statements[2].statement = BlockStmt{{3},3,2,LabelId{1}};
  const auto hit = Plan(hit_only);
  Check(hit.statements[1].omit_label && hit.statements[2].omit_label);
  Check(hit.statements[6].branch == ReadableBranch::kMatchBreak);
  Check(hit.statements[3].branch == ReadableBranch::kKeep);
  {
    // A direct hit requires the continuation. An alternative hit has
    // already done the work and shares the exhaustion successor.
    auto either = hit_only;
    either.names = {u"item"};
    either.symbols = {{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,
                       NameEvidence::kSynthesized,{}}};
    either.parameters.push_back({{0},{}});
    either.expressions.push_back({SymbolExpr{{0}},{0}});
    either.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
    either.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
    either.children = {{1},{2},{9},{3},{8},{5},{7},{11},{6},{13}};
    either.statements[3].statement = ForOfStmt{{1},{0},{4},ForOfBinding::kAssignment,{}};
    either.statements[4].statement = BlockStmt{{4},5,3};
    either.statements[10].statement = BlockStmt{{5},8,1};
    either.statements.push_back({IfStmt{{2},{12},{}},{0}});
    either.statements.push_back({BlockStmt{{6},9,1},{0}});
    either.statements.push_back({BreakStmt{{1},LabelId{0}},{0}});
    const auto verify = [](const FunctionTree& tree) {
      const auto p = Plan(tree);
      Check(p.statements[6].branch == ReadableBranch::kMatchBreak &&
            p.statements[13].branch == ReadableBranch::kLoopExit && p.statements[8].omit_break);
      for (const auto label : tree.labels) Check(p.statements[label.value].omit_label);
      const auto text = Print(tree);
      Check(text.find("exit") == std::string::npos && text.find(" = true;") == text.rfind(" = true;") &&
            text.find(" = true;") < text.find("break;") && text.find("break;") < text.find("debugger;") &&
            text.find("debugger;") < text.rfind("break;") && text.rfind("break;") < text.find("if (matched") &&
            text.find("if (matched") < text.rfind("debugger;"));
    };
    verify(either);
    // A surrounding label can own the miss if it has no trailing work.
    auto wrapped = either;
    wrapped.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
    wrapped.scopes[2].parent = ScopeId{7};
    wrapped.labels.push_back({14});
    wrapped.children[0] = StmtId{14};
    wrapped.children.push_back({1});
    wrapped.statements[8].statement = BreakStmt{{14},LabelId{2}};
    wrapped.statements.push_back({BlockStmt{{7},10,1,LabelId{2}},{0}});
    verify(wrapped);
    wrapped.children.push_back({15});
    wrapped.statements[14].statement = BlockStmt{{7},10,2,LabelId{2}};
    wrapped.statements.push_back({DebuggerStmt{},{0}});
    Check(Plan(wrapped).statements[6].branch != ReadableBranch::kMatchBreak);
    // A miss action must not run on the alternative hit.
    either.children = {{1},{2},{9},{3},{7},{8},{5},{11},{6},{13}};
    either.statements[2].statement = BlockStmt{{3},3,3,LabelId{1}};
    either.statements[4].statement = BlockStmt{{4},6,2};
    Check(Plan(either).statements[13].branch != ReadableBranch::kLoopExit);
  }
  auto nested = t;
  nested.scopes.push_back({ScopeKind::kBlock,ScopeId{4}});
  nested.children[6] = {11};
  nested.children.push_back({5});
  nested.statements.push_back({LoopStmt{{12},{}},{0}});
  nested.statements.push_back({BlockStmt{{6},8,1},{0}});
  Check(!Plan(nested).match_binding);
  // A second match scope must not capture the outer loop's exit flag.
  auto shadow = t;
  shadow.labels.insert(shadow.labels.end(),{{11},{12}});
  shadow.children[6] = {11};
  shadow.scopes[5].parent = ScopeId{7};
  for (const unsigned p : {4U,6U,7U,7U})
    shadow.scopes.push_back({ScopeKind::kBlock,ScopeId{p}});
  shadow.expressions.push_back({TreeLiteral{BooleanLiteral{false}},{0}});
  shadow.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
  shadow.children.insert(shadow.children.end(),{{12},{13},{14},{5},{17},{20},{16},{19}});
  shadow.statements.insert(shadow.statements.end(),{
      {BlockStmt{{6},8,2,LabelId{2}},{0}}, {BlockStmt{{7},10,4,LabelId{3}},{0}},
      {DebuggerStmt{},{0}}, {IfStmt{{1},{15},{}},{0}}, {BlockStmt{{8},14,1},{0}},
      {BreakStmt{{12},LabelId{3}},{0}}, {IfStmt{{2},{18},{}},{0}},
      {BlockStmt{{9},15,1},{0}}, {BreakStmt{{12},LabelId{3}},{0}},
      {BreakStmt{{11},LabelId{2}},{0}}});
  const auto guarded = Plan(shadow);
  Check(guarded.statements[6].branch == ReadableBranch::kMatchBreak);
  Check(guarded.statements[11].branch != ReadableBranch::kMatchScope);
  auto projected = Inputs(t);
  projected.b.omitted[6] = true;
  Check(!BuildReadableStatements(t,projected.b,projected.n,projected.l,nullptr).match_binding);
  auto g = Branch(0);
  g.labels = {{1}};
  g.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});
  g.scopes.push_back({ScopeKind::kBlock,ScopeId{2}});
  g.scopes.push_back({ScopeKind::kBlock,ScopeId{3}});
  g.children = {{1},{2},{7},{3},{6},{5}};
  g.expressions = {{TreeLiteral{BooleanLiteral{true}},{0}},
                   {TreeLiteral{IntegerLiteral{1}},{0}}, {TreeLiteral{IntegerLiteral{2}},{0}}};
  g.statements = {{BlockStmt{{1},0,1},{0}}, {BlockStmt{{2},1,2,LabelId{0}},{0}},
      {BlockStmt{{3},3,2},{0}}, {IfStmt{{0},{4},{}},{0}},
      {BlockStmt{{4},5,1},{0}}, {ReturnStmt{ExprId{1}},{0}},
      {ReturnStmt{ExprId{2}},{0}}, {DebuggerStmt{},{0}}};
  const auto p = Plan(g);
  Check(p.statements[3].branch == ReadableBranch::kGuardReturn);
  Check(p.statements[6].branch == ReadableBranch::kMoved);
  Check(p.continuation[3] == StmtId{6});
  std::get<ReturnStmt>(g.statements[6].statement).implicit_receiver = true;
  Check(Plan(g).statements[6].branch != ReadableBranch::kMoved);
}
void CheckMemberReceiver() {
  auto call = Guard();
  call.symbols[0].kind = BindingKind::kCompilerTemporary;
  call.symbols[0].temporary = TemporaryReason::kMultipleUses;
  call.names.push_back(u"paint");
  call.statements[1].statement = DeclarationStmt{{0},{}};
  call.statements[2].statement = ExpressionStmt{{4}};
  call.expressions = {{EmptyObjectExpr{},{0}},
      {AssignmentExpr{SymbolTarget{{0}},{0}},{0}},
      {MemberExpr{{1},NameId{1}},{0}}, {SymbolExpr{{0}},{0}},
      {CallExpr{{2},{0,0},CallReference::kMember},{0}}};
  call.children.push_back({3});
  std::get<BlockStmt>(call.statements[0].statement).child_count = 3;
  call.statements.push_back({ReturnStmt{ExprId{3}},{0}});
  const auto split = Print(call);
  Check(split.find("const x = ") != std::string::npos && split.find("x.paint();") != std::string::npos);
}
void CheckTailResults() {
  auto t=Branch(0);
  t.names={u"result"};
  t.symbols={{{1},{0},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,{}}};
  t.statements={{BlockStmt{{1},0,3},{0}},{DeclarationStmt{{0},{}},{0}},
                {ReturnStmt{ExprId{0}},{0}}};
  t.children={{1},{3},{2}};
  t.expressions={{SymbolExpr{{0}},{0}}};
  for (unsigned i=0; i<5; ++i) {
    const unsigned s=3+i*5, e=1+i*3, b=2+i*2, first=3+i*3;
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{b-1}});
    t.scopes.push_back({ScopeKind::kBlock,ScopeId{b-1}});
    t.children.insert(t.children.end(),{{s+3},{s+4}});
    if (i<4) t.children.push_back({s+5});
    t.expressions.insert(t.expressions.end(),{{TreeLiteral{BooleanLiteral{true}},{0}},
        {TreeLiteral{IntegerLiteral{int(i)}},{0}},{AssignmentExpr{SymbolTarget{{0}},{e+1}},{0}}});
    t.statements.insert(t.statements.end(),{{IfStmt{{e},{s+1},StmtId{s+2}},{0}},
        {BlockStmt{{b},first,1},{0}},{BlockStmt{{b+1},first+1,i<4?2U:1U},{0}},
        {ExpressionStmt{{e+2}},{0}},{DebuggerStmt{},{0}}});
  }
  auto in=Inputs(t);
  in.b.literals.resize(1);
  const auto plan=[&]{return BuildReadableStatements(t,in.b,in.n,in.l,nullptr);};
  Check(plan().statements[6].branch==ReadableBranch::kReturnStored);
  in.b.omitted[2]=true;
  Check(plan().statements[6].branch!=ReadableBranch::kReturnStored);
  in.b.omitted[2]=false;
  t.symbols[0].kind=BindingKind::kLocal;
  Check(plan().statements[6].branch!=ReadableBranch::kReturnStored);
}
int main(int argc,char**){
 CheckTailResults();
 CheckLoopSelector();
 CheckTerminalContinuations();
 CheckIndexedReturnJoin();
 CheckLiteralContinuation();
 CheckNestedChoice();
 CheckTrySuccessStore();
 CheckProtectedGuardLists();
 CheckProtectedChoice();
 CheckJoinedExitPredicates();
 CheckSharedSearchResult();
 CheckSharedStoreExit();
 CheckForwardedExits();
 CheckLoopJoin();
 CheckSharedLoopExit();
 CheckNestedLoopCompletion();
 CheckProtectedLoopCompletion();
 CheckSearchCompletion();
 CheckFallthroughCases();
 CheckGuardedDispatch();
 CheckExitLadder();
 CheckGuardAlternatives();
 CheckLiftedAlternative();
 CheckDetachedTerminalArm();
 CheckRestoredTerminalArm();
 CheckProjectedTerminalTail();
 CheckProjectedDecisionJoin();
 CheckMovedAlternative();
 CheckSharedArmContinuation();
 CheckGuardPropagation();
 CheckControlSurface();
 CheckJoinedExits();
 CheckContinuations();
 CheckMemberReceiver();
 CheckProjectedCompletionSite();
 CheckNativeLoopTail();
 auto branch=Branch();Check(Plan(branch).statements[1].branch==ReadableBranch::kDropElse);
 if(argc>1){std::cout<<Print(branch);return 0;}
 Check(Print(branch).find("else")==std::string::npos);
 {auto t=branch;t.expressions.push_back({TreeLiteral{IntegerLiteral{7}},{0}});t.statements.push_back({ReturnStmt{ExprId{1}},{0}});t.children.push_back({4});std::get<BlockStmt>(t.statements[3].statement).child_count=1;Check(Plan(t).statements[1].branch==ReadableBranch::kInvert);Check(Print(t).find("if (!false)")!=std::string::npos);}
 {auto t=branch;t.names={u"lex"};t.symbols={{{3},{0},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}}};Check(Plan(t).statements[1].branch==ReadableBranch::kInvert);t.symbols[0].scope={2};Check(Plan(t).statements[1].branch==ReadableBranch::kDropElse);t.symbols.push_back({{3},{0},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}});Check(Plan(t).statements[1].branch==ReadableBranch::kKeep);}
 {auto t=branch;t.capture_scope=ScopeId{3};Check(Plan(t).statements[1].branch==ReadableBranch::kInvert);std::get<BlockStmt>(t.statements[2].statement).label=LabelId{0};Check(Plan(t).statements[1].branch==ReadableBranch::kKeep);}
 {auto sw=Switch();Check(Plan(sw).statements[6].plain_break);Check(Plan(sw).statements[2].omit_label);
  Check(Plan(sw).SwitchValue(StmtId{2})==ExprId{3});Check(Plan(sw).statements[1].omit_snapshot);
  {auto escaped=sw;escaped.closure_captures={{0}};Check(!Plan(escaped).SwitchValue(StmtId{2}));}
  {auto observed=sw;observed.expressions.push_back({SymbolExpr{{0}},{0}});Check(!Plan(observed).SwitchValue(StmtId{2}));}
  sw.statements[5].statement=LoopStmt{{7},{}};sw.statements.push_back({BlockStmt{{4},3,1},{0}});
  Check(!Plan(sw).statements[6].plain_break);Check(!Plan(sw).statements[2].omit_label);}
 auto t=Guard();auto o=Certificate();Check(Plan(t,&o).statements[1].guard==ReadableGuard::kRemove);Check(Plan(t).statements[1].guard==ReadableGuard::kNoCertificate);
 // Only the original read has a certificate, regardless of which pair is visited first.
 for(bool reverse:{false,true}){
  auto x=t;
  x.expressions.push_back(x.expressions[0]);
  x.expressions.push_back(x.expressions[1]);
  x.expressions.push_back({AssignmentExpr{SymbolTarget{{0}},{4}},{0}});
  x.statements.push_back({ExpressionStmt{{3}},{0}});
  x.statements.push_back({ExpressionStmt{{5}},{0}});
  x.children={{1},{2},{3},{4}};
  if(reverse)x.children={{3},{4},{1},{2}};
  std::get<BlockStmt>(x.statements[0].statement).child_count=4;
  auto plan=Plan(x,&o);
  Check(plan.statements[3].guard==ReadableGuard::kNoCertificate);
  Check(plan.statements[1].guard==ReadableGuard::kRemove);
 }
 {auto x=t;std::get<SymbolExpr>(x.expressions[0].expression).loading=analysis::ModuleLoading::kLazy;Check(Plan(x,&o).statements[1].guard==ReadableGuard::kNoCertificate);}
 {auto x=t;x.expressions[2].expression=UpdateExpr{{0},UpdateDirection::kIncrement,UpdateResult::kPostfix};Check(Plan(x,&o).statements[1].guard==ReadableGuard::kRemove);}
 {auto wrong=o;wrong.action_regions[0].reference={9};Check(Plan(t,&wrong).statements[1].guard==ReadableGuard::kNoCertificate);}
 {auto wrong=o;wrong.action_region_members[1].reset();Check(Plan(t,&wrong).statements[1].guard==ReadableGuard::kNoCertificate);}
 {auto x=t;std::get<SymbolTarget>(std::get<AssignmentExpr>(x.expressions[2].expression).target).symbol={1};x.symbols.push_back(x.symbols[0]);Check(Plan(x,&o).statements[1].guard==ReadableGuard::kBinding);}
 {Inputs in(t);in.b.evaluations[1]=ExpressionEvaluation::kRequired;Check(BuildReadableStatements(t,in.b,in.n,in.l,&o).statements[1].guard==ReadableGuard::kRhsEffect);}
 {Inputs in(t);in.b.literals.resize(1);in.b.literals[0]=PrimitiveId{0};Check(BuildReadableStatements(t,in.b,in.n,in.l,&o).statements[1].guard==ReadableGuard::kProjection);}
 {Inputs in(t);in.b.statements[2]=BindingInitializer{{0},{2},DeclarationKind::kLet};Check(BuildReadableStatements(t,in.b,in.n,in.l,&o).statements[1].guard==ReadableGuard::kProjection);}
 for(unsigned n:{200U,201U,400U,800U}){
  auto tree=Branch(n);Inputs in(tree);auto p=BuildReadableStatements(tree,in.b,in.n,in.l,nullptr);
  Check(BuildReadableStatements(tree,in.b,in.n,in.l,nullptr)==p);
  Check(VerifyReadableStatements(tree,in.b,in.n,in.l,nullptr,p));p.statements[1].branch=ReadableBranch::kKeep;Check(!VerifyReadableStatements(tree,in.b,in.n,in.l,nullptr,p));
 }
}
