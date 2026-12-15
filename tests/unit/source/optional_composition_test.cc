// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/nullish_syntax.h"
#include "abcd/source/tree_printer.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <sstream>
#include <nlohmann/json.hpp>
using namespace abcd;
using namespace abcd::source;
namespace {
void Check(bool value,std::source_location at=std::source_location::current()) {
  if(!value){std::cerr<<"failed "<<at.line()<<'\n';std::abort();}
}
struct Syntax {
  FunctionTree tree{};
  Syntax() {
    tree.owner={0};tree.callable=CallableKind::kFunction;tree.strictness=Strictness::kStrict;
    tree.parameter_scope={0};tree.body_scope={1};
    tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}}};
    tree.origins={OriginalSite{{0},{0}}};tree.names={u"input",u"next",u"m"};
    tree.symbols={{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kSynthesized,{}}};
    tree.parameters={{{0},{},false}};
  }
  ExprId Add(TreeExpression node){ExprId id{static_cast<std::uint32_t>(tree.expressions.size())};tree.expressions.push_back({std::move(node),{0}});return id;}
  StmtId Add(TreeStatement node){StmtId id{static_cast<std::uint32_t>(tree.statements.size())};tree.statements.push_back({std::move(node),{0}});return id;}
  SymbolId Temporary(){SymbolId id{static_cast<std::uint32_t>(tree.symbols.size())};NameId name{static_cast<std::uint32_t>(tree.names.size())};const auto number=std::to_string(id.value);tree.names.push_back(u"t"+std::u16string(number.begin(),number.end()));tree.symbols.push_back({{1},name,BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses});return id;}
  ExprId Read(SymbolId id){return Add(SymbolExpr{id});}
  ExprId Undefined(){return Add(TreeLiteral{UndefinedLiteral{}});}
  ExprId Store(SymbolId id,ExprId value){return Add(AssignmentExpr{SymbolTarget{id},value});}
  ExprId Guard(SymbolId id,std::optional<ExprId> formed={}) {
    const auto first=formed ? *formed : Read(id);
    const auto nil=Add(BinaryExpr{analysis::BinaryOperator::kStrictEqual,first,Add(TreeLiteral{NullLiteral{}})});
    const auto absent=Add(BinaryExpr{analysis::BinaryOperator::kStrictEqual,Read(id),Undefined()});
    return Add(LogicalExpr{TreeLogical::kOr,nil,absent});
  }
  StmtId Block(const std::vector<StmtId>& statements,bool root=false) {
    ScopeId scope{1};if(!root){scope={static_cast<std::uint32_t>(tree.scopes.size())};tree.scopes.push_back({ScopeKind::kBlock,ScopeId{1}});}
    const auto start=static_cast<std::uint32_t>(tree.children.size());tree.children.insert(tree.children.end(),statements.begin(),statements.end());
    return Add(BlockStmt{scope,start,static_cast<std::uint32_t>(statements.size())});
  }
  void Body(std::vector<StmtId> statements) {
    std::vector<StmtId> body;
    for(std::uint32_t i=1;i<tree.symbols.size();++i)body.push_back(Add(DeclarationStmt{{i},{}}));
    body.insert(body.end(),statements.begin(),statements.end());tree.body=Block(body,true);
    Reparent();
  }
  void Reparent() {
    std::vector<std::pair<StmtId,ScopeId>> queue{{tree.body,{0}}};
    for(std::size_t i=0;i<queue.size();++i){const auto [id,parent]=queue[i];const auto& node=tree.statements[id.value].statement;
      if(const auto* block=std::get_if<BlockStmt>(&node)){tree.scopes[block->scope.value].parent=parent;for(std::uint32_t j=0;j<block->child_count;++j)queue.emplace_back(tree.children[block->first_child+j],block->scope);}
      else if(const auto* branch=std::get_if<IfStmt>(&node)){queue.emplace_back(branch->consequent,parent);if(branch->alternate)queue.emplace_back(*branch->alternate,parent);}
      else if(const auto* loop=std::get_if<LoopStmt>(&node))queue.emplace_back(loop->body,parent);
    }
  }
  void WrapLoop(StmtId statement) {
    const auto loop=Add(LoopStmt{});
    const auto body=Block({statement,Add(BreakStmt{loop,{}})});
    std::get<LoopStmt>(tree.statements[loop.value].statement).body=body;
    const auto root=std::get<BlockStmt>(tree.statements[tree.body.value].statement);
    for(std::uint32_t i=0;i<root.child_count;++i)if(tree.children[root.first_child+i]==statement)tree.children[root.first_child+i]=loop;
    Reparent();
  }
  ExprId Chain(unsigned count,bool observed=false,bool capture=false) {
    std::vector<SymbolId> symbols{{0}};std::vector<ExprId> guards;
    for(unsigned i=0;i<count;++i){const auto next=Temporary();guards.push_back(Guard(next,Store(next,Add(MemberExpr{Read(symbols.back()),NameId{1}}))));symbols.push_back(next);}
    auto value=Add(MemberExpr{Read(symbols.back()),NameId{2}});
    for(unsigned i=count;i-->0;)value=Add(ConditionalExpr{guards[i],Undefined(),value});
    value=Add(ConditionalExpr{Guard({0}),Undefined(),value});
    std::vector<StmtId> body{Add(ReturnStmt{value})};
    if(observed)body.insert(body.begin(),Add(ExpressionStmt{Read(symbols[1])}));
    if(capture)tree.closure_captures.push_back(symbols[1]);
    Body(body);return value;
  }
  StmtId StatementChain(unsigned count,bool guarded=false,bool separated=false,bool residual=false,bool split=false,bool discarded=false,bool argument=false) {
    const auto result=Temporary();std::vector<SymbolId> symbols{{0}};std::vector<ExprId> guards,stores;
    std::optional<ExprId> formed;
    if(guarded) {
      symbols[0]=Temporary();const NameId name{static_cast<std::uint32_t>(tree.names.size())};tree.names.push_back(u"get");
      formed=Store(symbols[0],Add(MemberExpr{Read({0}),name}));
    }
    for(unsigned i=0;i<count;++i){const auto next=Temporary();const auto value=guarded && i==0 ?
        Add(CallExpr{Read(symbols.back()),{},CallReference::kGuardedMember}) : Add(MemberExpr{Read(symbols.back()),NameId{1}});
      const auto store=Store(next,value);stores.push_back(store);
      guards.push_back(Guard(next,separated ? std::nullopt : std::optional{store}));symbols.push_back(next);}
    const MemberKey key=residual && !argument ? MemberKey{ComputedKey{Read(symbols.back())}} : MemberKey{NameId{2}};
    auto access=Add(MemberExpr{Read(symbols.back()),key});
    if(residual && argument){const auto first=static_cast<std::uint32_t>(tree.arguments.size());tree.arguments.push_back(Read(symbols.back()));access=Add(CallExpr{access,{first,1},CallReference::kMember});}
    auto body=Add(ExpressionStmt{discarded ? access : Store(result,access)});
    const auto branch=[&](ExprId guard,StmtId other){return Add(IfStmt{guard,discarded ? Block({}) : Block({Add(ExpressionStmt{Store(result,Undefined())})}),Block({other})});};
    for(unsigned i=count;i-->0;){body=branch(guards[i],body);if(separated){auto store=Add(ExpressionStmt{stores[i]});if(split)store=Block({store});body=Block({store,body});}}
    body=branch(Guard(symbols[0],formed),body);if(discarded)Body({body});else Body({body,Add(ReturnStmt{Read(result)})});return body;
  }
  ExprId Reverse(ExprId root) {
    const auto remap=[&](ExprId id){return ExprId{static_cast<std::uint32_t>(tree.expressions.size()-1-id.value)};};
    std::reverse(tree.expressions.begin(),tree.expressions.end());
    for(auto& entry:tree.expressions)std::visit([&](auto& node){using T=std::decay_t<decltype(node)>;
      if constexpr(std::is_same_v<T,ConditionalExpr>){node.condition=remap(node.condition);node.consequent=remap(node.consequent);node.alternate=remap(node.alternate);}
      else if constexpr(std::is_same_v<T,BinaryExpr>||std::is_same_v<T,LogicalExpr>){node.left=remap(node.left);node.right=remap(node.right);}
      else if constexpr(std::is_same_v<T,MemberExpr>)node.base=remap(node.base);
      else if constexpr(std::is_same_v<T,AssignmentExpr>)node.value=remap(node.value);
    },entry.expression);
    for(auto& entry:tree.statements)std::visit([&](auto& node){using T=std::decay_t<decltype(node)>;
      if constexpr(std::is_same_v<T,ReturnStmt>){if(node.value)node.value=remap(*node.value);}
      else if constexpr(std::is_same_v<T,ExpressionStmt>)node.expression=remap(node.expression);
    },entry.statement);
    return remap(root);
  }
  StmtId Effects(unsigned count,bool mutate=false,bool capture=false,bool split=false,bool hooks=false,bool computed=false,bool missing=false) {
    const auto receiver=Temporary(),result=Temporary(),scratch=Temporary();
    std::vector<StmtId> body;
    for(unsigned i=0;i<count;++i) {
      auto value=Add(TreeLiteral{IntegerLiteral{std::int32_t(i)}});
      if(hooks) {
        const auto first=static_cast<std::uint32_t>(tree.arguments.size());tree.arguments.push_back(value);
        const NameId key{static_cast<std::uint32_t>(tree.names.size())};tree.names.push_back(u"tick");
        value=Add(CallExpr{Add(MemberExpr{Read({0}),key}),{first,1},CallReference::kMember});
      }
      const auto store=Store(mutate && i==0 ? receiver : scratch,value);
      auto statement=Add(ExpressionStmt{store});if(split)statement=Block({statement});body.push_back(statement);
    }
    MemberKey key=NameId{2};
    if(computed) {
      const NameId name{static_cast<std::uint32_t>(tree.names.size())};tree.names.push_back(u"key");
      key=ComputedKey{Add(MemberExpr{Read({0}),name})};
    }
    const auto call=Add(CallExpr{Add(MemberExpr{Read(receiver),key}),{},CallReference::kMember});
    body.push_back(Add(ExpressionStmt{Store(result,call)}));
    const auto nil=missing ? Block({}) : Block({Add(ExpressionStmt{Store(result,Undefined())})});
    const auto other=Block(body);
    const auto branch=Add(IfStmt{Guard(receiver,Store(receiver,Read({0}))),nil,other});
    Body({branch,Add(ReturnStmt{Read(result)})});
    if(capture)tree.closure_captures.push_back(receiver);
    return branch;
  }
  enum class CopyCase { kBoth, kNested, kPrefixOnly, kTailOnly, kMissing, kChanged, kCaptured };
  StmtId CopyTail(CopyCase form) {
    const auto source = Temporary(), alias = Temporary(), callee = Temporary();
    const auto saved = Temporary(), result = Temporary();
    const auto copy = [&](SymbolId to, SymbolId from) {
      return Add(ExpressionStmt{Store(to, Read(from))});
    };
    const auto save = [&] { return Block({copy(alias, source)}); };
    auto alternate = form == CopyCase::kMissing ? Block({}) : save();
    if (form == CopyCase::kNested)
      alternate = Block({Add(IfStmt{Read({0}), save(), alternate})});
    std::vector<StmtId> body{copy(source, {0}), Add(IfStmt{Read({0}), save(), alternate})};
    if (form == CopyCase::kChanged) body.push_back(Add(ExpressionStmt{Store(source, Undefined())}));
    if (form == CopyCase::kCaptured) tree.closure_captures.push_back(alias);
    body.push_back(copy(saved, form == CopyCase::kTailOnly ? source : alias));
    const auto method = Store(callee, Add(MemberExpr{Read({0}), NameId{2}}));
    const auto invoke = Add(ExpressionStmt{Add(CallExpr{Read(callee), {}, CallReference::kGuardedMember})});
    const auto skip = Block({copy(result, form == CopyCase::kPrefixOnly ? source : alias)});
    const auto live = Block({copy(saved, source), invoke, copy(result, source)});
    const auto root = Add(IfStmt{Guard(callee, method), skip, live});
    body.push_back(root);
    body.push_back(Add(ReturnStmt{Read(result)}));
    Body(body);
    return root;
  }
  StmtId CommonTail(unsigned count,bool split=false) {
    const auto callee=Temporary(),result=Temporary();std::vector<StmtId> body;
    const NameId tick{static_cast<std::uint32_t>(tree.names.size())};tree.names.push_back(u"tick");
    for(unsigned i=0;i<count;++i) {
      const auto first=static_cast<std::uint32_t>(tree.arguments.size());
      tree.arguments.push_back(Add(TreeLiteral{IntegerLiteral{std::int32_t(i)}}));
      auto effect=Add(ExpressionStmt{Add(CallExpr{Add(MemberExpr{Read({0}),tick}),{first,1},CallReference::kMember})});
      if(split)effect=Block({effect});body.push_back(effect);
    }
    const auto first=static_cast<std::uint32_t>(tree.arguments.size());tree.arguments.push_back(Read({0}));
    body.push_back(Add(ExpressionStmt{Add(CallExpr{Read(callee),{first,1},CallReference::kGuardedMember})}));
    body.push_back(Add(ExpressionStmt{Store(result,Read({0}))}));
    const auto nil=Block({Add(ExpressionStmt{Store(result,Read({0}))})});
    const auto branch=Add(IfStmt{Guard(callee,Store(callee,Add(MemberExpr{Read({0}),NameId{2}}))),nil,Block(body)});
    Body({branch,Add(ReturnStmt{Read(result)})});return branch;
  }
  StmtId ArgumentProgram(unsigned count,bool split=false,bool empty=false,bool mutate=false,bool abrupt=false) {
    const auto callee=Temporary(),argument=Temporary();std::vector<StmtId> body;
    for(unsigned i=0;i<count;++i) {
      const auto yes=Add(ExpressionStmt{Store(mutate ? callee : argument,Add(TreeLiteral{IntegerLiteral{std::int32_t(i)}}))});
      const auto no=abrupt ? Add(ThrowStmt{Undefined()}) : Add(ExpressionStmt{Store(argument,Read({0}))});
      auto choice=Add(IfStmt{Add(MemberExpr{Read({0}),NameId{1}}),Block({yes}),Block({no})});
      if(split)choice=Block({choice});body.push_back(choice);
    }
    const auto first=static_cast<std::uint32_t>(tree.arguments.size());
    if(!empty)tree.arguments.push_back(Read(argument));
    body.push_back(Add(ExpressionStmt{Add(CallExpr{Read(callee),{first,empty?0u:1u},CallReference::kGuardedMember})}));
    const auto branch=Add(IfStmt{Guard(callee,Store(callee,Add(MemberExpr{Read({0}),NameId{2}}))),Block({}),Block(body)});
    Body({branch});return branch;
  }
  enum class ForwardTail { kNone, kShared, kChanged };
  StmtId ForwardGuard(unsigned count, bool split, bool empty = false, bool mutate = false,
                      ForwardTail tail = ForwardTail::kNone) {
    const auto callee = Temporary();
    const NameId tick{static_cast<std::uint32_t>(tree.names.size())};
    tree.names.push_back(u"tick");
    const NameId value{static_cast<std::uint32_t>(tree.names.size())};
    tree.names.push_back(u"value");
    const auto label = Block({});
    tree.labels.push_back(label);
    const auto left = tail == ForwardTail::kNone ? SymbolId{} : Temporary();
    const auto right = tail == ForwardTail::kNone ? SymbolId{} : Temporary();
    const auto saved = tail == ForwardTail::kNone ? SymbolId{} : Temporary();
    const auto copies = [&](std::vector<StmtId>& statements, bool changed) {
      if (tail == ForwardTail::kNone) return;
      statements.push_back(Add(ExpressionStmt{Store(saved, Read(left))}));
      statements.push_back(Add(ExpressionStmt{Store(left, Read(changed ? left : right))}));
      statements.push_back(Add(ExpressionStmt{Store(right, Read(saved))}));
    };
    const auto leave = [&](bool changed) {
      std::vector<StmtId> statements;
      copies(statements, changed);
      statements.push_back(Add(BreakStmt{label, LabelId{0}}));
      return Block(statements);
    };
    const auto formation = Store(callee, Add(MemberExpr{Read({0}), NameId{2}}));
    const auto nil = Add(BinaryExpr{analysis::BinaryOperator::kStrictEqual,
        formation, Add(TreeLiteral{NullLiteral{}})});
    const auto absent = Add(BinaryExpr{analysis::BinaryOperator::kStrictEqual, Read(callee), Undefined()});
    const auto root = Add(IfStmt{nil, leave(tail == ForwardTail::kChanged), {}});
    std::vector<StmtId> body{root, Add(IfStmt{absent, leave(false), {}})};
    for (unsigned i = 0; i < count; ++i) {
      const auto first = static_cast<std::uint32_t>(tree.arguments.size());
      tree.arguments.push_back(Add(TreeLiteral{IntegerLiteral{static_cast<std::int32_t>(i)}}));
      auto effect = Add(CallExpr{Add(MemberExpr{Read({0}), tick}), {first, 1}, CallReference::kMember});
      if (mutate) effect = Store(callee, effect);
      auto statement = Add(ExpressionStmt{effect});
      body.push_back(split ? Block({statement}) : statement);
    }
    const auto first = static_cast<std::uint32_t>(tree.arguments.size());
    if (!empty) tree.arguments.push_back(Add(MemberExpr{Read({0}), value}));
    body.push_back(Add(ExpressionStmt{Add(CallExpr{Read(callee), {first, empty ? 0U : 1U},
        CallReference::kGuardedMember})}));
    copies(body, false);
    auto& block = std::get<BlockStmt>(tree.statements[label.value].statement);
    block.first_child = static_cast<std::uint32_t>(tree.children.size());
    block.child_count = static_cast<std::uint32_t>(body.size());
    block.label = LabelId{0};
    tree.children.insert(tree.children.end(), body.begin(), body.end());
    if (tail == ForwardTail::kNone) Body({label});
    else {
      const auto one = Add(TreeLiteral{IntegerLiteral{1}});
      const auto two = Add(TreeLiteral{IntegerLiteral{2}});
      const auto ten = Add(TreeLiteral{IntegerLiteral{10}});
      const auto combined = Add(BinaryExpr{analysis::BinaryOperator::kAdd,
          Add(BinaryExpr{analysis::BinaryOperator::kMultiply, Read(left), ten}), Read(right)});
      Body({Add(ExpressionStmt{Store(left, one)}), Add(ExpressionStmt{Store(right, two)}),
          label, Add(ReturnStmt{combined})});
    }
    return root;
  }

};
NullishSyntax Plan(const FunctionTree& tree){auto result=PlanNullishSyntax(tree);Check(std::holds_alternative<NullishSyntax>(result));return std::get<NullishSyntax>(std::move(result));}
void CheckReplay(const FunctionTree& tree,const NullishSyntax& plan) {

  Check(std::holds_alternative<NullishSyntax>(PlanNullishSyntax(tree)));
}
}
int main() {
  for(const auto count:{1u,200u,201u,400u,800u}) {
    Syntax chain;const auto root=chain.Chain(count);const auto plan=Plan(chain.tree);
    Check(plan.projections[root.value] && std::holds_alternative<OptionalContinuationSyntax>(*plan.projections[root.value]));
    CheckReplay(chain.tree,plan);
    const auto reversed=chain.Reverse(root);const auto reverse_plan=Plan(chain.tree);
    Check(reverse_plan.projections[reversed.value] && std::holds_alternative<OptionalContinuationSyntax>(*reverse_plan.projections[reversed.value]));
    Syntax statements;const auto statement_root=statements.StatementChain(count);const auto statement_plan=Plan(statements.tree);
    Check(statement_plan.statement_projections[statement_root.value] && std::holds_alternative<OptionalContinuationSyntax>(*statement_plan.statement_projections[statement_root.value]));
    CheckReplay(statements.tree,statement_plan);
    Syntax effects;const auto branch=effects.Effects(count);const auto projected=Plan(effects.tree);
    Check(projected.statement_projections[branch.value].has_value());CheckReplay(effects.tree,projected);
    std::cout<<nlohmann::json{{"count",count},{"expression_slots",plan.projections.size()},
        {"statement_slots",statement_plan.statement_projections.size()},{"effects",projected.effects.size()}}<<'\n';
  }
  for(const auto count:{1u,200u,201u,400u,800u})for(const bool split:{false,true})for(const bool discarded:{false,true}) {
    Syntax syntax;const auto root=syntax.StatementChain(count,true,true,false,split,discarded);
    const auto plan=Plan(syntax.tree);
    if(!plan.statement_projections[root.value])std::cerr<<"transport count="<<count<<" split="<<split<<"\n";
    Check(plan.statement_projections[root.value].has_value());CheckReplay(syntax.tree,plan);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
    std::ostringstream printed;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(syntax.tree,printed)));
  }
  // Containment in the continuation is insufficient: this computed key still
  // reads the erased binding. Exercise both embedded and preceding stores.
  for(const bool separated:{false,true})for(const bool argument:{false,true}) {
    Syntax syntax;syntax.StatementChain(2,true,separated,true,false,false,argument);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
    const auto rejected=PlanNullishSyntax(syntax.tree);
    Check(std::holds_alternative<TreeStructureError>(rejected));
    Check(std::get<TreeStructureError>(rejected)==TreeStructureError::kOwnership);
  }
  using Case = Syntax::CopyCase;
  for (auto form : {Case::kBoth, Case::kNested, Case::kPrefixOnly, Case::kTailOnly, Case::kMissing, Case::kChanged, Case::kCaptured}) {
    Syntax syntax;
    const auto root = syntax.CopyTail(form);
    const auto plan = Plan(syntax.tree);
    const bool safe = form == Case::kBoth || form == Case::kNested || form == Case::kPrefixOnly || form == Case::kTailOnly;
    Check(plan.statement_projections[root.value].has_value() == safe);
    if (safe) {
      CheckReplay(syntax.tree, plan);
      std::ostringstream printed;
      Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(syntax.tree, printed)));
      Check(printed.str().find("m?.()") != std::string::npos);
    }
  }
  for(const auto count:{0u,1u,200u,201u,400u,800u})for(const bool split:{false,true}) {
    Syntax syntax;const auto root=syntax.CommonTail(count,split);const auto plan=Plan(syntax.tree);
    Check(plan.statement_projections[root.value].has_value());
    Check(plan.statement_continuations[root.value].has_value());CheckReplay(syntax.tree,plan);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
    std::ostringstream printed;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(syntax.tree,printed)));
  }
  for(const auto count:{1u,200u,201u,400u,800u})for(const bool split:{false,true}) {
    Syntax syntax;const auto root=syntax.ArgumentProgram(count,split);const auto plan=Plan(syntax.tree);
    Check(plan.statement_projections[root.value].has_value());CheckReplay(syntax.tree,plan);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
    std::ostringstream printed;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(syntax.tree,printed)));
  }
  for (const bool split : {false, true}) {
    Syntax syntax;
    const auto first = syntax.Temporary(), second = syntax.Temporary();
    const auto receiver = syntax.Temporary(), result = syntax.Temporary();
    const auto set = syntax.Add(ExpressionStmt{syntax.Store(first, syntax.Undefined())});
    const auto copy = syntax.Add(ExpressionStmt{syntax.Store(second, syntax.Read(first))});
    const auto member = syntax.Add(MemberExpr{syntax.Read(receiver), NameId{2}});
    const auto call = syntax.Add(CallExpr{member, {}, CallReference::kMember});
    const auto store = syntax.Add(ExpressionStmt{syntax.Store(result, call)});
    const auto prefix = split ? syntax.Block({set, copy}) : set;
    const auto arms = split ? syntax.Block({prefix, store}) : syntax.Block({prefix, copy, store});
    const auto nil = syntax.Block({syntax.Add(ExpressionStmt{syntax.Store(result, syntax.Undefined())})});
    const auto root = syntax.Add(IfStmt{syntax.Guard(receiver, syntax.Store(receiver, syntax.Read({0}))), nil, arms});
    syntax.Body({root, syntax.Add(ReturnStmt{syntax.Read(result)})});
    const auto plan = Plan(syntax.tree);
    Check(plan.statement_projections[root.value].has_value());
    std::ostringstream source;
    Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(syntax.tree, source)));
    if (source.str().find("t1") != std::string::npos || source.str().find("t2") != std::string::npos)
      std::cerr << source.str() << '\n';
    Check(source.str().find("t1") == std::string::npos && source.str().find("t2") == std::string::npos);
    std::cout << nlohmann::json{{"mode", "discarded-guard-stores"}, {"source", source.str()}} << '\n';
  }
  for(unsigned barrier=0;barrier<3;++barrier) {
    Syntax syntax;const auto root=syntax.ArgumentProgram(2,false,barrier==0,barrier==1,barrier==2);
    Check(!Plan(syntax.tree).statement_projections[root.value]);
  }
  for (const auto count : {1U, 3U}) for (const bool split : {false, true}) {
    Syntax syntax;
    const auto root = syntax.ForwardGuard(count, split);
    const auto plan = Plan(syntax.tree);
    Check(plan.statement_forms[root.value] == NullishStatementForm::kProgram);
    const auto& projected = std::get<OptionalCallSyntax>(*plan.statement_projections[root.value]);
    Check(projected.effects.has_value());
    std::ostringstream source;
    Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(syntax.tree, source)));
    std::cout << nlohmann::json{{"mode", "forward-guard"}, {"count", count}, {"source", source.str()}} << '\n';
  }
  for (const bool empty : {false, true}) {
    Syntax syntax;
    const auto root = syntax.ForwardGuard(1, false, empty, !empty);
    Check(!Plan(syntax.tree).statement_projections[root.value]);
  }
  for (const bool split : {false, true}) {
    Syntax syntax;
    const auto root = syntax.ForwardGuard(2, split, false, false, Syntax::ForwardTail::kShared);
    const auto plan = Plan(syntax.tree);
    Check(!plan.statement_tail_effects.empty() && plan.statement_tail_effects[root.value]);
    std::ostringstream source;
    Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(syntax.tree, source)));
    std::cout << nlohmann::json{{"mode", "forward-guard-tail"}, {"count", 2}, {"source", source.str()}} << '\n';
  }
  {
    Syntax syntax;
    const auto root = syntax.ForwardGuard(1, false, false, false, Syntax::ForwardTail::kChanged);
    Check(!Plan(syntax.tree).statement_projections[root.value]);
  }
  for(const bool captured:{false,true}) {
    Syntax syntax;const auto root=syntax.Chain(2,!captured,captured);const auto plan=Plan(syntax.tree);
    Check(!plan.projections[root.value]);
  }
  for(const bool captured:{false,true}) {
    Syntax syntax;const auto root=syntax.Effects(3,!captured,captured);const auto plan=Plan(syntax.tree);
    Check(!plan.statement_projections[root.value]);
  }
  {
    Syntax missing;const auto root=missing.Effects(3,false,false,false,false,false,true);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(missing.tree)));
    Check(!Plan(missing.tree).statement_projections[root.value]);
  }
  for(const bool guarded:{false,true}) {
    Syntax loop;const auto root=loop.StatementChain(2,guarded);loop.WrapLoop(root);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(loop.tree)));
    std::ostringstream source;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(loop.tree,source)));
    std::cout<<nlohmann::json{{"mode",guarded ? "guarded-loop-chain" : "loop-chain"},{"source",source.str()}}<<'\n';
  }
  for(const bool computed:{false,true}) for(const bool loop:{false,true}) {
    Syntax split;const auto root=split.Effects(3,false,false,true,true,computed);const auto plan=Plan(split.tree);
    Check(plan.statement_projections[root.value].has_value());
    if(loop)split.WrapLoop(root);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(split.tree)));
    std::ostringstream printed;const auto result=PrintFunctionTree(split.tree,printed);
    Check(std::holds_alternative<PrintedFunction>(result));
    std::cout<<nlohmann::json{{"computed",computed},{"loop",loop},{"source",printed.str()}}<<'\n';
  }
}
