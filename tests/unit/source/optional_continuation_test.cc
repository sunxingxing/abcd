// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/tree_printer.h"
#include "../../../src/source/nullish_syntax.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <source_location>
using namespace abcd;
using namespace abcd::source;
namespace {
void Check(bool value,const std::source_location at=std::source_location::current()){if(!value){std::cerr<<at.line()<<": check failed\n";std::abort();}}
enum class Adverse { kNone,kDifferentExit,kExtraEffect,kLaterRead,kSharedEntry };
enum class CopyTail { kNone, kEquivalent, kSharedNullRoutes, kDifferentValue, kEscapingRead };
enum class TransferScope { kLoop, kSwitch, kSwitchFallthrough, kFunction, kBlock, kBlockSkip };
enum class ArgumentSetup { kInline, kSaved, kOverwriteCallee };
enum class Completion { kLoopOrSwitch, kReturn, kThrow, kSavedReturn };
struct Syntax {
  FunctionTree tree{};StmtId loop,root;ExprId call;
  ExprId E(TreeExpression e){const ExprId id{static_cast<std::uint32_t>(tree.expressions.size())};tree.expressions.push_back({std::move(e),{0}});return id;}
  StmtId S(TreeStatement s){const StmtId id{static_cast<std::uint32_t>(tree.statements.size())};tree.statements.push_back({std::move(s),{0}});return id;}
  StmtId B(const std::vector<StmtId>& children){
    const ScopeId scope{static_cast<std::uint32_t>(tree.scopes.size())};tree.scopes.push_back({ScopeKind::kBlock,{}});
    const auto first=static_cast<std::uint32_t>(tree.children.size());tree.children.insert(tree.children.end(),children.begin(),children.end());
    return S(BlockStmt{scope,first,static_cast<std::uint32_t>(children.size())});
  }
  ExprId Invoke(unsigned symbol){return E(CallExpr{E(SymbolExpr{{symbol}}),{0,0},CallReference::kValue});}
  Syntax(unsigned count,bool nested,bool split,bool reverse,Adverse adverse=Adverse::kNone,
      CopyTail copies=CopyTail::kNone, unsigned copy_count=0, TransferScope flow=TransferScope::kLoop,
      bool forward_labels=false, Completion completion=Completion::kLoopOrSwitch,
      ArgumentSetup setup=ArgumentSetup::kInline){
    tree.owner={0};tree.callable=CallableKind::kFunction;tree.strictness=Strictness::kStrict;
    tree.parameter_scope={0};tree.body_scope={1};tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}}};
    tree.origins={OriginalSite{{0},{0}}};tree.names={u"object",u"argument",u"tick",u"callee",u"m"};
    for(unsigned i=0;i<3;++i){tree.symbols.push_back({{0},{i},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kSynthesized,{}});tree.parameters.push_back({{i},{},false});}
    const bool private_callee = forward_labels || setup != ArgumentSetup::kInline;
    tree.symbols.push_back({{1},{3},private_callee ? BindingKind::kCompilerTemporary : BindingKind::kLocal,
        DeclarationKind::kLet,NameEvidence::kSynthesized,
        private_callee ? std::optional{TemporaryReason::kCrossRegionValue} : std::nullopt});
    const bool function = flow == TransferScope::kFunction;
    tree.body=S(BlockStmt{{1},0,0});if (!function) loop=S(LoopStmt{{}});
    const auto declaration=S(DeclarationStmt{{3},{}});
    const bool selection = flow == TransferScope::kSwitch || flow == TransferScope::kSwitchFallthrough;
    const bool labeled_block = flow == TransferScope::kBlock || flow == TransferScope::kBlockSkip;
    if (selection || labeled_block) tree.labels.push_back(loop);
    const auto transfer = [&](bool different = false) {
      if (completion != Completion::kLoopOrSwitch) {
        const auto value = E(SymbolExpr{{different ? 1u : 2u}});
        return completion == Completion::kReturn ? S(ReturnStmt{value}) : S(ThrowStmt{value});
      }
      if (different) return selection ? S(ReturnStmt{}) : S(BreakStmt{loop,{}});
      return selection || labeled_block ? S(BreakStmt{loop,LabelId{0}}) : S(ContinueStmt{loop,{}});
    };
    std::vector<StmtId> declarations{declaration};
    std::optional<SymbolId> state, escaping;
    const auto binding = [&](std::u16string_view prefix, BindingKind kind) {
      const auto id = SymbolId{static_cast<std::uint32_t>(tree.symbols.size())};
      const auto name = NameId{static_cast<std::uint32_t>(tree.names.size())};
      auto spelling = std::u16string(prefix);
      for (const char digit : std::to_string(id.value)) spelling.push_back(digit);
      tree.names.push_back(std::move(spelling));
      tree.symbols.push_back({{1},name,kind,DeclarationKind::kLet,NameEvidence::kSynthesized,
          kind == BindingKind::kCompilerTemporary ? std::optional{TemporaryReason::kCrossRegionValue} : std::nullopt});
      declarations.push_back(S(DeclarationStmt{id,{}}));
      return id;
    };
    if (copies != CopyTail::kNone) state = binding(u"state", BindingKind::kLocal);
    const auto append_tail = [&](std::vector<StmtId>& list, unsigned arm) {
      if (!state) return;
      auto rhs = E(TreeLiteral{IntegerLiteral{copies == CopyTail::kDifferentValue && arm == 0 ? 25 : 24}});
      for (unsigned i = 0; i < copy_count; ++i) {
        const auto local = binding(u"copy", BindingKind::kCompilerTemporary);
        list.push_back(S(ExpressionStmt{E(AssignmentExpr{SymbolTarget{local},rhs})}));
        rhs = E(SymbolExpr{local});
        if (arm == 0 && copies == CopyTail::kEscapingRead) escaping = local;
      }
      list.push_back(S(ExpressionStmt{E(AssignmentExpr{SymbolTarget{*state},rhs})}));
    };
    std::vector<StmtId> suffix;
    const auto argument = Invoke(1);
    if (setup == ArgumentSetup::kInline) tree.arguments.push_back(argument);
    else {
      const auto slot = setup == ArgumentSetup::kSaved ? binding(u"arg", BindingKind::kCompilerTemporary)
                                                       : SymbolId{3};
      suffix.push_back(S(ExpressionStmt{E(AssignmentExpr{SymbolTarget{slot}, argument})}));
      tree.arguments.push_back(E(SymbolExpr{slot}));
    }
    call=E(CallExpr{E(SymbolExpr{{3}}),{0,1},CallReference::kGuardedMember});
    const auto save_result = [&](std::vector<StmtId>& arm, ExprId value, bool different) {
      for (unsigned i = 0; i <= copy_count; ++i) {
        const auto local = binding(u"saved", BindingKind::kCompilerTemporary);
        arm.push_back(S(ExpressionStmt{E(AssignmentExpr{SymbolTarget{local}, value})}));
        value = E(SymbolExpr{local});
      }
      if (adverse == Adverse::kExtraEffect) arm.push_back(S(ExpressionStmt{Invoke(2)}));
      return different ? S(ThrowStmt{value}) : S(ReturnStmt{value});
    };
    if (completion == Completion::kSavedReturn) {
      const auto exit = save_result(suffix, call, false);
      suffix.push_back(exit);
    } else {
      suffix.push_back(S(ExpressionStmt{call}));
      if (adverse == Adverse::kExtraEffect) suffix.push_back(S(ExpressionStmt{Invoke(2)}));
      if (adverse == Adverse::kLaterRead) suffix.push_back(S(ExpressionStmt{E(SymbolExpr{{3}})}));
      append_tail(suffix, 2);
      if (flow != TransferScope::kSwitchFallthrough) suffix.push_back(transfer());
    }
    std::vector<std::pair<ExprId,StmtId>> tests;
    for(unsigned i=0;i<count;++i)for(const bool nil:{true,false}) {
      if (copies==CopyTail::kSharedNullRoutes && !nil) continue;
      const auto reference=i==0 && nil ? E(AssignmentExpr{SymbolTarget{{3}},E(MemberExpr{E(SymbolExpr{{0}}),NameId{4}})}) : E(SymbolExpr{{3}});
      const auto literal=nil ? E(TreeLiteral{NullLiteral{}}) : E(TreeLiteral{UndefinedLiteral{}});
      auto condition=E(BinaryExpr{analysis::BinaryOperator::kStrictEqual,reference,literal});
      if (copies==CopyTail::kSharedNullRoutes) {
        const auto undefined=E(BinaryExpr{analysis::BinaryOperator::kStrictEqual,
            E(SymbolExpr{{3}}),E(TreeLiteral{UndefinedLiteral{}})});
        condition=E(LogicalExpr{TreeLogical::kOr,condition,undefined});
      }
      const bool different_exit = adverse==Adverse::kDifferentExit && i==0 && nil;
      std::vector<StmtId> arm;
      const auto exit = completion == Completion::kSavedReturn
          ? save_result(arm, E(TreeLiteral{UndefinedLiteral{}}), different_exit)
          : transfer(different_exit);
      append_tail(arm, nil ? 0 : 1);
      arm.push_back(exit);
      tests.emplace_back(condition,B(arm));
    }
    std::vector<StmtId> body;
    if(nested) {
      auto tail=B(suffix);
      for(auto i=tests.size();i-->0;)tail=B({S(IfStmt{tests[i].first,tests[i].second,tail})});
      root=tree.children[std::get<BlockStmt>(tree.statements[tail.value].statement).first_child];body.push_back(tail);
    } else {
      for (const auto& [condition, exit] : tests) {
        if (forward_labels) {
          // The present value breaks past the nullish arm, while the arm
          // itself performs its original loop or switch transfer.
          const auto label = LabelId{static_cast<std::uint32_t>(tree.labels.size())};
          const auto wrapper = B({});
          tree.labels.push_back(wrapper);
          std::get<BinaryExpr>(tree.expressions[condition.value].expression).operation =
              analysis::BinaryOperator::kStrictNotEqual;
          const auto branch = S(IfStmt{condition,B({S(BreakStmt{wrapper,label})}),{}});
          if (body.empty()) root = branch;
          auto& block = std::get<BlockStmt>(tree.statements[wrapper.value].statement);
          block.label = label;
          block.first_child = static_cast<std::uint32_t>(tree.children.size());
          block.child_count = 2;
          tree.children.insert(tree.children.end(), {branch, exit});
          body.push_back(wrapper);
        } else {
          const auto branch=S(IfStmt{condition,exit,{}});
          if(body.empty())root=branch;
          body.push_back(split ? B({branch}) : branch);
        }
      }
      if(adverse==Adverse::kSharedEntry)body[0]=S(IfStmt{Invoke(2),B({body[0]}),{}});
      if(split)body.push_back(B(suffix));else body.insert(body.end(),suffix.begin(),suffix.end());
    }
    if (labeled_block) {
      if (flow == TransferScope::kBlockSkip)
        body = {S(IfStmt{Invoke(2),B(body),{}}),S(DebuggerStmt{})};
      const ScopeId scope{static_cast<std::uint32_t>(tree.scopes.size())};
      tree.scopes.push_back({ScopeKind::kBlock,{}});
      tree.statements[loop.value].statement = BlockStmt{scope,static_cast<std::uint32_t>(tree.children.size()),
          static_cast<std::uint32_t>(body.size()),LabelId{0}};
      tree.children.insert(tree.children.end(),body.begin(),body.end());
    } else if (selection) {
      const auto matches = E(BinaryExpr{analysis::BinaryOperator::kStrictEqual,
          E(SymbolExpr{{2}}),E(TreeLiteral{BooleanLiteral{true}})});
      const auto first = S(SwitchCaseStmt{matches,B(body)});
      const auto fallback = S(SwitchCaseStmt{{},B({S(ReturnStmt{E(TreeLiteral{IntegerLiteral{19}})})})});
      tree.statements[loop.value].statement = SwitchStmt{B({first,fallback}),LabelId{0}};
    } else if (!function) {
      const auto header=S(IfStmt{E(UnaryExpr{TreeUnary::kNot,Invoke(2)}),B({S(BreakStmt{loop,{}})}),{}});
      body.insert(body.begin(),header);std::get<LoopStmt>(tree.statements[loop.value].statement).body=B(body);
    }
    if (function) declarations.insert(declarations.end(), body.begin(), body.end());
    else declarations.push_back(loop);
    if (labeled_block) declarations.push_back(S(ReturnStmt{}));
    if (state) declarations.push_back(S(ReturnStmt{E(SymbolExpr{escaping.value_or(*state)})}));
    auto& root_block=std::get<BlockStmt>(tree.statements[tree.body.value].statement);
    root_block.first_child=static_cast<std::uint32_t>(tree.children.size());root_block.child_count=static_cast<std::uint32_t>(declarations.size());
    tree.children.insert(tree.children.end(),declarations.begin(),declarations.end());
    std::vector<std::pair<StmtId,ScopeId>> pending{{tree.body,{0}}};
    for(std::size_t at=0;at<pending.size();++at){const auto [id,scope]=pending[at];const auto& node=tree.statements[id.value].statement;
      if(const auto* block=std::get_if<BlockStmt>(&node)){tree.scopes[block->scope.value].parent=scope;for(unsigned j=0;j<block->child_count;++j)pending.emplace_back(tree.children[block->first_child+j],block->scope);}
      else if(const auto* branch=std::get_if<IfStmt>(&node)){pending.emplace_back(branch->consequent,scope);if(branch->alternate)pending.emplace_back(*branch->alternate,scope);}
      else if(const auto* iteration=std::get_if<LoopStmt>(&node))pending.emplace_back(iteration->body,scope);
      else if(const auto* selection=std::get_if<SwitchStmt>(&node))pending.emplace_back(selection->body,scope);
      else if(const auto* clause=std::get_if<SwitchCaseStmt>(&node))pending.emplace_back(clause->body,scope);
    }
    if(reverse){const auto map=[&](StmtId id){return StmtId{static_cast<std::uint32_t>(tree.statements.size()-1-id.value)};};
      std::reverse(tree.statements.begin(),tree.statements.end());for(auto& record:tree.statements){
        if(auto* branch=std::get_if<IfStmt>(&record.statement)){branch->consequent=map(branch->consequent);if(branch->alternate)branch->alternate=map(*branch->alternate);}
        if(auto* iteration=std::get_if<LoopStmt>(&record.statement))iteration->body=map(iteration->body);
        if(auto* selection=std::get_if<SwitchStmt>(&record.statement))selection->body=map(selection->body);
        if(auto* clause=std::get_if<SwitchCaseStmt>(&record.statement))clause->body=map(clause->body);
        if(auto* transfer=std::get_if<ContinueStmt>(&record.statement))transfer->target=map(transfer->target);
        if(auto* transfer=std::get_if<BreakStmt>(&record.statement))transfer->target=map(transfer->target);
      }
      for(auto& label:tree.labels)label=map(label);
      for(auto& child:tree.children)child=map(child);tree.body=map(tree.body);if(!function)loop=map(loop);root=map(root);
    }
  }
};
}
int main(int argc,char**) {
  // A projected optional call owns several original breaks. Only
  // remove its representative when the list has the same normal exit.
  for (bool reverse : {false,true}) for (bool skip : {false,true}) {
    Syntax syntax(1,false,false,reverse,Adverse::kNone,CopyTail::kNone,0,
                  skip ? TransferScope::kBlockSkip : TransferScope::kBlock);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
    const auto plan = std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));
    const auto transfer = plan.statement_transfers[syntax.root.value];
    Check(transfer.has_value());
    std::ostringstream text;
    auto printed = PrintFunctionTree(syntax.tree,text);
    Check(std::holds_alternative<PrintedFunction>(printed));
    const auto& positions = std::get<PrintedFunction>(printed);
    const auto range = positions.statements[transfer->value];
    const auto source = text.str();
    Check(source.find("?.(") != std::string::npos);
    Check((source.find("exit0:") != std::string::npos) == skip);
    if (skip) {
      Check(source.substr(range.begin,range.end-range.begin) == "break exit0;");
      Check(range.end < source.find("debugger;"));
    } else {
      Check(range.begin == range.end && positions.statement_extents[transfer->value] == GeneratedExtent::kBoundary);
      Check(positions.expressions[syntax.call.value].end <= range.begin);
    }
  }
  // The nullish and invocation paths use distinct private return slots.
  // A changed completion or observable operation must defeat coalescing.
  for (const auto adverse : {Adverse::kNone, Adverse::kDifferentExit, Adverse::kExtraEffect}) {
    for (const unsigned copies : {0u, 3u, 200u, 201u, 402u}) {
      Syntax syntax(1, false, true, copies != 0, adverse, CopyTail::kNone, copies,
          TransferScope::kFunction, false, Completion::kSavedReturn);
      Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
      const auto plan = std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));
      Check(plan.statement_assignments[syntax.root.value].has_value() == (adverse == Adverse::kNone));

    }
  }
  for(unsigned count:{1u,200u,201u,402u})for(bool nested:{false,true})for(bool split:{false,true})for(bool reverse:{false,true}){
    Syntax syntax(count,nested,split,reverse);Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
    const auto result=PlanNullishSyntax(syntax.tree);Check(std::holds_alternative<NullishSyntax>(result));const auto& plan=std::get<NullishSyntax>(result);
    Check(plan.statement_forms[syntax.root.value]==NullishStatementForm::kProgram);Check(plan.statement_transfers[syntax.root.value].has_value());
    std::ostringstream text;const auto printed=PrintFunctionTree(syntax.tree,text);
    if(const auto* error=std::get_if<TreePrintFailure>(&printed))std::cerr<<"print failure "<<unsigned(*error)<<'\n';
    Check(std::holds_alternative<PrintedFunction>(printed));const auto& positions=std::get<PrintedFunction>(printed);
    const auto transfer=*plan.statement_transfers[syntax.root.value];const auto range=positions.statements[transfer.value];
    Check(range.begin<range.end);Check(text.str().substr(range.begin,range.end-range.begin).find("continue")!=std::string::npos);
    const auto call_range=positions.expressions[syntax.call.value];Check(call_range.begin<call_range.end && call_range.end<range.begin);
    if(argc>1)std::cout<<nlohmann::json{{"count",count},{"nested",nested},{"split",split},{"reverse",reverse},{"source",text.str()}}<<'\n';
  }
  for(auto adverse:{Adverse::kDifferentExit,Adverse::kExtraEffect,Adverse::kLaterRead,Adverse::kSharedEntry}) {
    Syntax syntax(1,false,true,true,adverse);Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
    const auto planned=PlanNullishSyntax(syntax.tree);Check(std::holds_alternative<NullishSyntax>(planned));
    const auto& plan=std::get<NullishSyntax>(planned);Check(std::none_of(plan.statement_forms.begin(),plan.statement_forms.end(),[](auto form){return form==NullishStatementForm::kProgram;}));
  }
  for (const auto flow : {TransferScope::kLoop, TransferScope::kFunction})
    for (const auto completion : {Completion::kReturn, Completion::kThrow})
      for (const bool nested : {false, true})
        for (const auto adverse : {Adverse::kNone, Adverse::kDifferentExit}) {
          Syntax syntax(1,nested,true,true,adverse,CopyTail::kNone,0,flow,false,completion);
          Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
          const auto plan = std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));
          const auto transfer = plan.statement_transfers[syntax.root.value];
          Check(transfer.has_value() == (adverse == Adverse::kNone));
          if (!transfer) continue;
          std::ostringstream text;
          const auto printed = PrintFunctionTree(syntax.tree,text);
          Check(std::holds_alternative<PrintedFunction>(printed));
          const auto& positions = std::get<PrintedFunction>(printed);
          const auto range = positions.statements[transfer->value];
          Check(range.begin < range.end && positions.expressions[syntax.call.value].end < range.begin);
          const auto keyword = completion == Completion::kReturn ? "return tick;" : "throw tick;";
          Check(text.str().substr(range.begin, range.end - range.begin) == keyword);
          for (std::size_t i = 0; i < plan.statement_omitted_by.size(); ++i) {
            if (i == transfer->value || plan.statement_omitted_by[i] != syntax.root) continue;
            const auto& statement = syntax.tree.statements[i].statement;
            std::optional<ExprId> value;
            if (const auto* returned = std::get_if<ReturnStmt>(&statement)) value = returned->value;
            else if (const auto* thrown = std::get_if<ThrowStmt>(&statement)) value = thrown->value;
            if (value) Check(positions.expression_extents[value->value] == GeneratedExtent::kBoundary);
          }
        }
  for (const auto setup : {ArgumentSetup::kSaved, ArgumentSetup::kOverwriteCallee}) {
    for (const bool reverse : {false, true}) {
      Syntax syntax(1, false, true, reverse, Adverse::kNone, CopyTail::kEquivalent, 2,
                    TransferScope::kLoop, false, Completion::kLoopOrSwitch, setup);
      Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
      const auto plan = std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));
      const auto root = syntax.root.value;
      if (setup == ArgumentSetup::kOverwriteCallee) {
        Check(!plan.statement_projections[root]);
        continue;
      }
      Check(plan.statement_tail_effects.size() > root && plan.statement_tail_effects[root]);
      Check(plan.statement_transfers[root].has_value());
      std::ostringstream text;
      Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(syntax.tree, text)));
      if (argc > 1) std::cout << nlohmann::json{{"copyTail", true}, {"source", text.str()}} << '\n';
    }
  }
  // Compiler-private moves can use different slots on each route. The
  // shared continuation must preserve its observable store and transfer.
  for (const unsigned count : {1u, 3u, 200u, 201u, 402u}) {
    Syntax syntax(1,count==3,true,count!=1,Adverse::kNone,CopyTail::kEquivalent,count);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
    const auto plan=std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));
    Check(plan.statement_forms[syntax.root.value]==NullishStatementForm::kProgram);
    Check(plan.statement_tail_effects[syntax.root.value].has_value());
    if(count>3)continue;
    std::ostringstream text;
    Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(syntax.tree,text)));
    if(argc>1)std::cout<<nlohmann::json{{"copyTail",true},{"source",text.str()}}<<'\n';
  }
  for(const auto copies:{CopyTail::kDifferentValue,CopyTail::kEscapingRead}) {
    Syntax syntax(1,false,true,false,Adverse::kNone,copies,2);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
    const auto plan=std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));
    Check(plan.statement_forms[syntax.root.value]!=NullishStatementForm::kProgram);
  }
  {
    Syntax syntax(1,false,true,false,Adverse::kNone,CopyTail::kSharedNullRoutes,3);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
    const auto plan=std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));
    Check(plan.statement_forms[syntax.root.value]==NullishStatementForm::kProgram);
    Check(plan.statement_tail_effects[syntax.root.value].has_value());
  }
  // A common break is distinct from an iteration continuation and retains its span.
  {
    Syntax syntax(1,false,true,false);
    for(auto& record:syntax.tree.statements)if(const auto* transfer=std::get_if<ContinueStmt>(&record.statement))
      record.statement=BreakStmt{transfer->target,transfer->label};
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
    const auto plan=std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));
    Check(plan.statement_forms[syntax.root.value]==NullishStatementForm::kProgram);
    const auto transfer=*plan.statement_transfers[syntax.root.value];
    Check(std::holds_alternative<BreakStmt>(syntax.tree.statements[transfer.value].statement));
    std::ostringstream text;const auto printed=PrintFunctionTree(syntax.tree,text);Check(std::holds_alternative<PrintedFunction>(printed));
    const auto range=std::get<PrintedFunction>(printed).statements[transfer.value];
    Check(text.str().substr(range.begin,range.end-range.begin)=="break;");
  }
  // Case dispatch and fallthrough are separate from the guarded body's break.
  for (const bool nested : {false,true}) for (const bool split : {false,true}) {
    Syntax syntax(1,nested,split,split,Adverse::kNone,CopyTail::kNone,0,TransferScope::kSwitch);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
    const auto plan=std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));
    Check(plan.statement_forms[syntax.root.value]==NullishStatementForm::kProgram);
    const auto transfer=*plan.statement_transfers[syntax.root.value];
    Check(std::get<BreakStmt>(syntax.tree.statements[transfer.value].statement).target==syntax.loop);
    std::ostringstream text;
    const auto printed=PrintFunctionTree(syntax.tree,text);
    Check(std::holds_alternative<PrintedFunction>(printed));
    const auto& positions=std::get<PrintedFunction>(printed);
    const auto range=positions.statements[transfer.value];
    const auto call=positions.expressions[syntax.call.value];
    Check(call.begin<call.end && call.end<range.begin);
    Check(text.str().substr(range.begin,range.end-range.begin)=="break;");
    if(argc>1)std::cout<<nlohmann::json{{"switchCase",true},{"source",text.str()}}<<'\n';
  }
  for (const auto& [flow,adverse] : {
           std::pair{TransferScope::kSwitchFallthrough,Adverse::kNone},
           std::pair{TransferScope::kSwitch,Adverse::kDifferentExit}}) {
    Syntax syntax(1,false,true,true,adverse,CopyTail::kNone,0,flow);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(syntax.tree)));
    const auto plan=std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));
    Check(plan.statement_forms[syntax.root.value]!=NullishStatementForm::kProgram);
  }
  for (const auto flow : {TransferScope::kLoop, TransferScope::kSwitch}) {
    for (const auto adverse : {Adverse::kNone, Adverse::kDifferentExit, Adverse::kExtraEffect}) {
      Syntax labeled(1,false,false,true,adverse,CopyTail::kEquivalent,1,flow,true);
      Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(labeled.tree)));
      const auto plan=std::get<NullishSyntax>(PlanNullishSyntax(labeled.tree));
      const auto transfer=plan.statement_transfers[labeled.root.value];
      Check(transfer.has_value()==(adverse==Adverse::kNone));
      if (!transfer) continue;
      std::ostringstream text;
      const auto printed=PrintFunctionTree(labeled.tree,text);
      Check(std::holds_alternative<PrintedFunction>(printed));
      const auto& positions=std::get<PrintedFunction>(printed);
      const auto range=positions.statements[transfer->value];
      Check(positions.expressions[labeled.call.value].end<range.begin && range.begin<range.end);
      Check(text.str().substr(range.begin,range.end-range.begin)==
          (flow==TransferScope::kLoop ? "continue;" : "break;"));
      if (argc>1) std::cout<<nlohmann::json{{"copyTail",true},{"switchCase",flow==TransferScope::kSwitch},
          {"source",text.str()}}<<'\n';
    }
  }
  for (const unsigned count : {200u, 201u, 402u}) {
    Syntax labeled(count,false,false,true,Adverse::kNone,CopyTail::kNone,0,TransferScope::kLoop,true);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(labeled.tree)));
    const auto plan=std::get<NullishSyntax>(PlanNullishSyntax(labeled.tree));
    Check(plan.statement_transfers[labeled.root.value].has_value());

  }
  // A projection inside a binding scope cannot consume an outside sibling.
  {
    Syntax syntax(1,false,true,false);
    const auto loop_body=std::get<LoopStmt>(syntax.tree.statements[syntax.loop.value].statement).body;
    const auto& body=std::get<BlockStmt>(syntax.tree.statements[loop_body.value].statement);
    const auto wrapper=syntax.tree.children[body.first_child+1];
    const auto scope=std::get<BlockStmt>(syntax.tree.statements[wrapper.value].statement).scope;
    const SymbolId local{static_cast<std::uint32_t>(syntax.tree.symbols.size())};
    const NameId local_name{static_cast<std::uint32_t>(syntax.tree.names.size())};syntax.tree.names.push_back(u"scoped");
    syntax.tree.symbols.push_back({scope,local_name,BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kSynthesized,{}});
    const auto declaration=syntax.S(DeclarationStmt{local,{}});
    auto& block=std::get<BlockStmt>(syntax.tree.statements[wrapper.value].statement);
    const auto index=block.first_child;block.child_count=2;
    syntax.tree.children[index]=declaration;syntax.tree.children.insert(syntax.tree.children.begin()+index+1,syntax.root);
    for(auto& record:syntax.tree.statements)if(auto* other=std::get_if<BlockStmt>(&record.statement);other && other->first_child>index)++other->first_child;
    const auto checked=VerifyTreeStructure(syntax.tree);if(const auto* error=std::get_if<TreeStructureError>(&checked))std::cerr<<"structure "<<unsigned(*error)<<"\n";Check(std::holds_alternative<TreeStructure>(checked));
    const auto plan=std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));
    Check(plan.statement_forms[syntax.root.value]!=NullishStatementForm::kProgram);
  }
  // Preserve the original labelled transfer when all arms leave an inner loop.
  {
    Syntax syntax(1,false,true,false);
    const auto outer=syntax.S(LoopStmt{{},LabelId{0}});syntax.tree.labels.push_back(outer);
    for(auto& record:syntax.tree.statements)if(auto* transfer=std::get_if<ContinueStmt>(&record.statement)){
      transfer->target=outer;transfer->label=LabelId{0};
    }
    const auto outer_body=syntax.B({syntax.loop});
    const auto scope=std::get<BlockStmt>(syntax.tree.statements[outer_body.value].statement).scope;
    syntax.tree.scopes[scope.value].parent=syntax.tree.body_scope;
    const auto inner_body=std::get<LoopStmt>(syntax.tree.statements[syntax.loop.value].statement).body;
    syntax.tree.scopes[std::get<BlockStmt>(syntax.tree.statements[inner_body.value].statement).scope.value].parent=scope;
    std::get<LoopStmt>(syntax.tree.statements[outer.value].statement).body=outer_body;
    const auto& body=std::get<BlockStmt>(syntax.tree.statements[syntax.tree.body.value].statement);
    syntax.tree.children[body.first_child+1]=outer;
    const auto checked=VerifyTreeStructure(syntax.tree);if(const auto* error=std::get_if<TreeStructureError>(&checked))std::cerr<<"structure "<<unsigned(*error)<<"\n";Check(std::holds_alternative<TreeStructure>(checked));
    const auto plan=std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));
    Check(plan.statement_forms[syntax.root.value]==NullishStatementForm::kProgram);
    const auto transfer=*plan.statement_transfers[syntax.root.value];
    Check(std::get<ContinueStmt>(syntax.tree.statements[transfer.value].statement).target==outer);
    std::ostringstream text;const auto printed=PrintFunctionTree(syntax.tree,text);
    Check(std::holds_alternative<PrintedFunction>(printed));
    const auto range=std::get<PrintedFunction>(printed).statements[transfer.value];
    Check(text.str().substr(range.begin,range.end-range.begin).find("continue loop")!=std::string::npos);
  }
  Syntax syntax(201,false,true,true);const auto plan=std::get<NullishSyntax>(PlanNullishSyntax(syntax.tree));

  Check(std::holds_alternative<NullishSyntax>(PlanNullishSyntax(syntax.tree)));


}
