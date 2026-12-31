// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/function_tree.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/super_store.h"
#include "../../../src/source/original_flow.h"
#include "../../../src/source/binding_initializer.h"
#include "abcd/analysis/named_write.h"
#include "abcd/analysis/value_write.h"
#include "../../support/analysis/ssa_fixture.h"
using namespace abcd;
using namespace abcd::source;
using namespace abcd::analysis;
using test::Check;
ValueProgram Graph(std::uint32_t n, bool computed, bool split) {
  ValueProgram g;
  g.values.push_back({EntryDefinition{ReceiverEntry{}},ValueKinds::Language(),{}});
  g.values.push_back({EntryDefinition{ParameterEntry{0}},ValueKinds::Language(),{}});
  const auto use=[&](OpId owner,OperandRole role,ValueOperand value) {
    const UseId id{static_cast<std::uint32_t>(g.uses.size())};
    OperandUse u{owner,role,ReadPurpose::kOperand,value};
    if(const auto* v=std::get_if<ValueId>(&value)) {
      u.next=g.values[v->value].first_use;
      if(u.next)g.uses[u.next->value].previous=id;
      g.values[v->value].first_use=id;
    }
    g.uses.push_back(u);
  };
  for(std::uint32_t i=0;i<=n;++i) {
    const OpId id{i};const UseId first{static_cast<std::uint32_t>(g.uses.size())};
    if(i<n) {
      use(id,OperandRole::kBase,ValueId{0});
      if(computed)use(id,OperandRole::kKey,analysis::IntegerLiteral{1});
      use(id,OperandRole::kStoredValue,ValueId{1});
    } else use(id,OperandRole::kReturnValue,SpecialValue::kUndefined);
    const auto effects=i<n ? LanguageEffect::kHeapRead|LanguageEffect::kHeapWrite|LanguageEffect::kUserCode : LanguageEffect::kNone;
    g.origins.push_back({{i},{i},{}});
    g.ops.push_back({i==n ? ValueOperation{ValueReturn{}} : computed ? ValueOperation{ValuePropertyWrite{PropertyLookup::kSuper}} : ValueOperation{ValueNamedWrite{{0},PropertyLookup::kSuper}},
      {0},i,first,static_cast<std::uint32_t>(g.uses.size()-first.value),{},effects,effects,
      i<n?ExceptionalCompletion::kMayThrow:ExceptionalCompletion::kImpossible,{i}});
  }
  g.blocks={{{0},n+1,{0},0}};
  if(split) {
    g.blocks.clear();
    for(std::uint32_t i=0;i<=n;++i) {
      g.ops[i].block={i};g.ops[i].order=0;
      g.blocks.push_back({{i},1,{static_cast<std::uint32_t>(g.edges.size())},static_cast<std::uint8_t>(i<n?1:0)});
      if(i<n)g.edges.push_back({{i},{i+1},FlowEdgeKind::kFallthrough,0});
    }
  }
  return g;
}
void Source(std::uint32_t n,bool computed,bool split) {
  auto g=Graph(n,computed,split);
  FunctionSyntax syntax{};syntax.callable=CallableKind::kMethod;syntax.strictness=Strictness::kStrict;
  syntax.home_object=HomeObjectBinding::kClass;syntax.parameters.resize(1);syntax.names={u"value"};
  std::vector<ExpressionConstant> constants(g.ops.size());
  if(!computed)for(std::uint32_t i=0;i<n;++i)constants[i]=NameId{0};
  const ExpressionConstants resolved{constants,1,0};
  const auto evaluation=std::get<EvaluationPlan>(BuildEvaluationPlan(g));
  const auto control=std::get<ControlPlan>(BuildControlPlan(g));
  const auto run=[&](){return BuildFunctionTree(g,control,evaluation,syntax,resolved);};
  const auto result=run();
  if(const auto* f=std::get_if<FunctionTreeFailure>(&result)) {std::cerr<<"super store tree failure "<<static_cast<int>(f->kind)<<'\n';std::abort();}
  const auto& good=std::get<ConstructedFunction>(result);
  Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(g,control,evaluation,good.tree,resolved)));
  auto wrong=good.tree;wrong.home_object=HomeObjectBinding::kNone;
  Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(g,control,evaluation,wrong,resolved)));
  wrong=good.tree;
  for(auto& node:wrong.expressions)if(auto* a=std::get_if<AssignmentExpr>(&node.expression)) {a->lookup=PropertyLookup::kObject;break;}
  Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(g,control,evaluation,wrong,resolved)));
  wrong=good.tree;
  for(auto& node:wrong.expressions)if(auto* self=std::get_if<ThisExpr>(&node.expression)){++self->owner.value;break;}
  Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(g,control,evaluation,wrong,resolved)));
  wrong=good.tree;
  for(auto& symbol:wrong.symbols)if(symbol.kind==BindingKind::kParameter){symbol.kind=BindingKind::kLocal;break;}
  Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(g,control,evaluation,wrong,resolved)));
  wrong=good.tree;
  for(auto& node:wrong.expressions)if(auto* a=std::get_if<AssignmentExpr>(&node.expression)) {
    a->value=std::get<MemberTarget>(a->target).base;break;
  }
  Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(g,control,evaluation,wrong,resolved)));
  Check(std::holds_alternative<ConstructedFunction>(run()));
}
void DerivedThisStore() {
  // Exercise the occurrence handoff between operand and projection checks.
  // The receiver certificate is produced separately by derived projection.
  FunctionTree tree{};
  tree.owner = {5};
  tree.callable = CallableKind::kDerivedConstructor;
  tree.home_object = HomeObjectBinding::kClass;
  tree.strictness = Strictness::kStrict;
  tree.names = {u"item"};
  constexpr ExprId base{0}, rhs{1}, access{2};
  tree.expressions = {{ThisExpr{tree.owner}, {0}}, {ThisExpr{tree.owner}, {0}},
      {AssignmentExpr{MemberTarget{base, NameId{0}}, rhs, PropertyLookup::kSuper}, {0}}};
  OriginalFlow original{};
  original.identity = tree.identity;
  original.method = tree.method;
  original.value_revision = tree.value_revision;
  original.cfg_revision = tree.cfg_revision;
  original.values.push_back({OpResult{{0}}, ValueKinds::Language(), UseId{0}});
  original.operations.push_back({.result = ValueId{0}, .life = ValueLife::kLive});
  original.uses.emplace_back(OperandUse{OpId{1}, OperandRole::kBase, ReadPurpose::kOperand, ValueId{0}});
  original.uses.emplace_back(OperandUse{OpId{1}, OperandRole::kStoredValue, ReadPurpose::kOperand, ValueId{0}});
  original.operations.push_back({.first_use = {0}, .use_count = 2, .life = ValueLife::kLive,
      .intrinsic_expression = access});
  BindingInitializers projected{};
  projected.replacements.resize(3);
  projected.transports.resize(3);
  projected.read_sources.resize(3);
  projected.read_literals.resize(3);
  const auto check = [&](bool expected) {
    Check(InitializedSuperThisStore(tree, access, original) == expected);
    Check(ProjectedSuperThisStore(tree, access, original, projected) == expected);
  };
  Check(!SuperStoreRhsCandidates(tree)[rhs.value]);
  check(false);
  original.super_receivers.push_back({access, base, {0}});
  check(true);
  for (const auto id : {base, rhs, access}) {
    projected.replacements[id.value] = ExprId{1};
    Check(!ProjectedSuperThisStore(tree, access, original, projected));
    projected.replacements[id.value].reset();
    projected.transports[id.value] = ExpressionTransport{};
    Check(!ProjectedSuperThisStore(tree, access, original, projected));
    projected.transports[id.value].reset();
  }
  auto& assignment = std::get<AssignmentExpr>(tree.expressions[access.value].expression);
  auto& member = std::get<MemberTarget>(assignment.target);
  member.key = ComputedKey{base};
  check(false);
  member.key = NameId{0};
  original.method = {123};
  check(false);
  original.method = tree.method;
  check(true);
  original.uses[1].operand = ValueId{1};
  check(false);
  original.uses[1].operand = ValueId{0};
  original.super_receivers.front().base = rhs;
  check(false);
  original.super_receivers.front().base = base;
  original.values[0].life = ValueLife::kRemoved;
  check(false);
  original.values[0].life = ValueLife::kLive;
  for (const auto id : {base, rhs}) {
    tree.expressions[id.value].expression = ThisExpr{{6}};
    check(false);
    tree.expressions[id.value].expression = SymbolExpr{{0}};
    check(false);
    tree.expressions[id.value].expression = ThisExpr{tree.owner};
  }
  tree.callable = CallableKind::kMethod;
  check(false);
  tree.callable = CallableKind::kDerivedConstructor;
  check(true);
}
int main() {
  DerivedThisStore();
  static_assert(sizeof(AssignmentExpr)<=sizeof(CallExpr));
  for(auto n:{1U,200U,201U,400U,800U})for(bool computed:{false,true})for(bool split:{false,true})Source(n,computed,split);
  abc::DecodedInstruction d{};d.operand_count=3;d.operands[0]={0,abc::OperandKind::kImmediate};d.operands[1]={5,abc::OperandKind::kString};d.operands[2]={7,abc::OperandKind::kRegister};
  for(auto code:{abc::Opcode::kSTSUPERBYNAME_IMM8_ID16_V8,abc::Opcode::kSTSUPERBYNAME_IMM16_ID16_V8}){
    d.opcode=code;const auto w=std::get<NamedWrite>(LiftNamedWrite(d,8));Check(w.lookup==PropertyLookup::kSuper && w.object.value==7 && w.name.value==5);
    Check(std::get<NamedWriteError>(LiftNamedWrite(d,7))==NamedWriteError::kRegisterRange);
  }
  d.operands[1]={6,abc::OperandKind::kRegister};
  for(auto code:{abc::Opcode::kSTSUPERBYVALUE_IMM8_V8_V8,abc::Opcode::kSTSUPERBYVALUE_IMM16_V8_V8}){
    d.opcode=code;const auto w=std::get<ValueWrite>(LiftValueWrite(d,8));Check(w.lookup==PropertyLookup::kSuper && w.object.value==6);
    auto bad=d;bad.operands[2].kind=abc::OperandKind::kString;Check(std::get<ValueWriteError>(LiftValueWrite(bad,8))==ValueWriteError::kMalformedInstruction);
  }
}
