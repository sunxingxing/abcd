// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "readable_statements.h"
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
  // The update is owned by the for header only when both loop columns
  // describe this exact container. Otherwise it remains a trailing effect.
  tail.children.push_back({19});
  std::get<BlockStmt>(tail.statements[18].statement).child_count = 2;
  tail.statements.push_back({ExpressionStmt{{5}},{0}});
  tail.expressions.push_back({TreeLiteral{IntegerLiteral{1}},{0}});
  Inputs update(tail);
  update.l.conditions.resize(tail.statements.size());
  update.l.transitions.resize(tail.statements.size());
  update.l.conditions[17] = LoopConditionSyntax{0,{}};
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
  t.expressions[1].expression = TreeLiteral{NullLiteral{}};
  Check(Plan(t).statements[4].branch == ReadableBranch::kReturnNull);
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
  inert.b.evaluations[1] = ExpressionEvaluation::kRequired;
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
  const auto direct_text = Print(direct);
  Check(direct_text.find("matched") == std::string::npos);
  Check(direct_text.find("exit") == std::string::npos);
  Check(direct_text.find("if (!true)") < direct_text.find("debugger;"));
  Check(direct_text.find("debugger;") < direct_text.find("} else {"));
  Check(direct_text.find("} else {") < direct_text.rfind("debugger;"));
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
  auto hit_only = t;
  hit_only.children = {{1},{2},{9},{3},{8},{7},{5},{6}};
  hit_only.statements[4].statement = BlockStmt{{4},5,2};
  hit_only.statements[2].statement = BlockStmt{{3},3,2,LabelId{1}};
  const auto hit = Plan(hit_only);
  Check(hit.statements[1].omit_label && hit.statements[2].omit_label);
  Check(hit.statements[6].branch == ReadableBranch::kMatchBreak);
  Check(hit.statements[3].branch == ReadableBranch::kKeep);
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
 CheckLiteralContinuation();
 CheckNestedChoice();
 CheckSearchCompletion();
 CheckGuardedDispatch();
 CheckSharedArmContinuation();
 CheckControlSurface();
 CheckJoinedExits();
 CheckContinuations();
 CheckMemberReceiver();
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
