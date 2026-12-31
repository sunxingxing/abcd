// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/member_installation.h"
#include "../../../src/source/family_print.h"
#include <iostream>
#include <sstream>
#include <source_location>
using namespace abcd;
using namespace abcd::source;
using Installation = MemberInstallation;
void Check(bool ok, std::source_location line = std::source_location::current()) {
  if(!ok) { std::cerr<<"FAIL "<<line.line()<<'\n';std::abort(); }
}
FunctionTree Base(unsigned owner) {
  FunctionTree t{};
  t.owner={owner};
  t.callable=CallableKind::kFunction;
  t.strictness=Strictness::kStrict;
  t.identity.contract=SourceContract::kLanguageSourceV10;
  t.parameter_scope={0}; t.body_scope={1}; t.body={0};
  t.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}}};
  t.origins.emplace_back(OriginalSite{{0},{0}});
  t.statements={{BlockStmt{{1},0,1},{0}},{ReturnStmt{ExprId{0}},{0}}};
  t.children={{1}};
  return t;
}
void Parameter(FunctionTree& t, std::u16string name) {
  const auto i=unsigned(t.symbols.size());
  t.names.push_back(std::move(name));
  t.symbols.push_back({{0},{i},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kMetadata,{}});
  t.parameters.push_back({{i},{},false});
}
ConstructedFamily Build(Installation form, bool computed) {
  auto root=Base(10), child=Base(20);
  Parameter(root,u"destination");Parameter(root,u"getKey");
  root.names.push_back(u"__proto__");
  root.expressions={{FunctionExpr{{20},{0,0}},{0}},{SymbolExpr{{0}},{0}},{CallExpr{{1},{0,0},CallReference::kValue},{0}}};
  if(computed) {
    root.expressions.push_back({SymbolExpr{{1}},{0}});
    root.expressions.push_back({CallExpr{{3},{0,0},CallReference::kValue},{0}});
  }
  const ExprId assignment{unsigned(root.expressions.size())};
  const auto key = computed ? MemberKey{ComputedKey{{4}}} : MemberKey{NameId{2}};
  root.expressions.push_back({AssignmentExpr{MemberTarget{{2},key},{0},analysis::PropertyLookup::kObject,form},{0}});
  root.statements[1].statement=ExpressionStmt{assignment};
  child.callable=CallableKind::kMethod;
  if(form==Installation::kSetter)Parameter(child,u"arg");
  child.inferred_name=NameId{unsigned(child.names.size())};
  child.names.push_back(u"method-name");
  child.expressions={{ThisExpr{{20}},{0}}};
  ConstructedFamily family;
  family.root={1};
  family.members={{std::move(child),{},{}},{std::move(root),{},{}}};
  return family;
}
bool Print(const ConstructedFamily& family,std::string* text=nullptr) {
  std::ostringstream out;
  auto result=PrintFamilyDraft(family,out);
  if(auto* x=std::get_if<TreePrintFailure>(&result)){std::cerr<<"refused "<<int(x->kind)<<'\n';return false;}
  const auto& draft=std::get<PrintedFamilyDraft>(result);
  Check(draft.members[1].approximate);
  Check(draft.members[1].expressions[0].begin>=draft.members[1].expressions[2].end);
  Check(draft.members[1].expressions[0].end>draft.members[1].expressions[0].begin);
  Check(draft.functions[0].begin==draft.members[1].expressions[0].begin);
  if(text)*text=out.str();
  return true;
}
void CheckInstallation() {
  using namespace analysis;
  ValueProgram graph;
  graph.ops.resize(4);
  graph.values.resize(4);
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    graph.ops[i].order = i;
    graph.ops[i].result = ValueId{i};
    graph.values[i].origin = OpResult{OpId{i}};
  }
  graph.ops[0].operation = ValuePropertyRead{};
  auto& method = graph.ops[1];
  method.operation = ValueFunctionCreation{CreationKind::kMethod, {}, 0, HomeObjectInput::kAccumulator, 0};
  method.use_count = 1;
  graph.uses.emplace_back(OpId{1}, OperandRole::kHomeObject, ReadPurpose::kProtocol, ValueId{0});
  auto& flag = graph.ops[2];
  flag.operation = ValueCopy{};
  flag.first_use = {1};
  flag.use_count = 1;
  graph.uses.emplace_back(OpId{2}, OperandRole::kInput, ReadPurpose::kOperand, SpecialValue::kFalse);
  auto& op = graph.ops[3];
  op.operation = ValueDefineAccessor{};
  op.first_use = {2};
  op.use_count = 5;
  graph.uses.emplace_back(OpId{3}, OperandRole::kBase, ReadPurpose::kOperand, ValueId{0});
  graph.uses.emplace_back(OpId{3}, OperandRole::kKey, ReadPurpose::kOperand, analysis::IntegerLiteral{7});
  graph.uses.emplace_back(OpId{3}, OperandRole::kGetter, ReadPurpose::kOperand, ValueId{1});
  graph.uses.emplace_back(OpId{3}, OperandRole::kSetter, ReadPurpose::kOperand, SpecialValue::kUndefined);
  graph.uses.emplace_back(OpId{3}, OperandRole::kNameFlag, ReadPurpose::kProtocol, ValueId{2});
  graph.values[0].first_use = UseId{0};
  graph.uses[0].next = UseId{2};
  graph.uses[2].previous = UseId{0};
  graph.values[1].first_use = UseId{4};
  graph.values[2].first_use = UseId{6};
  const auto kind = [&] { return DynamicInstallation(graph, op); };
  Check(kind() == Installation::kGetter);
  Check(InstallationFlag(graph, graph.uses.back(), SourceContract::kLanguageSourceV10));
  graph.uses[0].operand = ValueId{2};
  Check(kind() == Installation::kNone);
  graph.uses[0].operand = ValueId{0};
  graph.uses[1].operand = SpecialValue::kTrue;
  Check(kind() == Installation::kNone);
  graph.uses[1].operand = SpecialValue::kFalse;
  graph.values[3].first_use = UseId{0};
  Check(kind() == Installation::kNone);
  graph.values[3].first_use.reset();
  graph.uses[4].next = UseId{5};
  Check(kind() == Installation::kNone);
  graph.uses[4].next.reset();
  graph.uses[5].operand = ValueId{1};
  Check(kind() == Installation::kNone);
  graph.uses[4].operand = SpecialValue::kUndefined;
  graph.values[1].first_use = UseId{5};
  Check(kind() == Installation::kSetter);
  std::get<ValueFunctionCreation>(method.operation).length = 2;
  Check(kind() == Installation::kNone);
  op.operation = ValueOwnWrite{OwnWriteKind::kStore, {}, 0};
  op.use_count = 2;
  op.result.reset();
  graph.uses[3].role = OperandRole::kStoredValue;
  graph.uses[3].operand = ValueId{1};
  graph.values[1].first_use = UseId{3};
  Check(kind() == Installation::kMethod);
  method.block = {1};
  Check(kind() == Installation::kNone);
}
int main(){
  CheckInstallation();
  for(auto form:{Installation::kGetter,Installation::kSetter,Installation::kMethod}) for(bool computed:{false,true}){
    auto family=Build(form,computed);
    std::string text;
    Check(Print(family,&text));
    const auto dest=text.find("destination()");
    Check(dest!=text.npos && dest==text.rfind("destination()"));
    if(computed){
      const auto key=text.find("getKey()");
      Check(dest<key && key==text.rfind("getKey()") && key<text.find("method-name"));
    }else Check(text.find("\"__proto__\"")!=text.npos);
    Check((text.find("get: f")!=text.npos)==(form==Installation::kGetter));
    Check((text.find("set: f")!=text.npos)==(form==Installation::kSetter));
    Check((text.find("writable: true")!=text.npos)==(form==Installation::kMethod));
    Check(text.find("Prototype members may be non-enumerable")!=text.npos);
    family.members[0].tree.inferred_name.reset();
    Check(Print(family));
    auto& root=family.members[1].tree;
    root.statements[1].statement=ReturnStmt{ExprId{unsigned(root.expressions.size()-1)}};
    Check(!Print(family));
  }
  auto family=Build(Installation::kGetter,true);
  Parameter(family.members[0].tree,u"param");
  Check(!Print(family));
  family=Build(Installation::kGetter,true);
  auto& method=family.members[0].tree;
  method.home_object=HomeObjectBinding::kObject;
  method.expressions.push_back({MemberExpr{{0},NameId{0},analysis::PropertyLookup::kSuper},{0}});
  method.statements[1].statement=ReturnStmt{ExprId{1}};
  Check(!Print(family));
  family=Build(Installation::kSetter,true);
  family.members[0].tree.callable=CallableKind::kAsyncMethod;
  Check(!Print(family));
  family=Build(Installation::kMethod,false);
  family.members[1].tree.identity.contract=SourceContract::kLanguageSourceV9;
  for (bool use_super : {false, true}) {
    auto nested=Build(Installation::kMethod,true);
    auto& method=nested.members[0].tree;
    method.expressions={{FunctionExpr{{30},{0,0}},{0}}};
    auto arrow=Base(30);
    arrow.callable=CallableKind::kArrow;
    arrow.expressions={{TreeLiteral{NullLiteral{}},{0}}};
    if(use_super){
      arrow.home_object=HomeObjectBinding::kLexicalClass;
      Parameter(arrow,u"x");
      arrow.expressions={{SymbolExpr{{0}},{0}},{MemberExpr{{0},NameId{0},analysis::PropertyLookup::kSuper},{0}}};
      arrow.statements[1].statement=ReturnStmt{ExprId{1}};
    }
    nested.members.push_back({std::move(arrow),{},{}});
    Check(Print(nested)==!use_super);
  }
  Check(!Print(family));
}
