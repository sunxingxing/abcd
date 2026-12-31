// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/evaluation_aliases.h"
#include "../../../src/source/object_rest_plan.h"
#include "../../../src/source/object_rest_surface.h"
#include "abcd/analysis/object_rest.h"
#include "abcd/analysis/exception_edge.h"
#include "abcd/analysis/value_import.h"
#include "../../../src/analysis/operand_view.h"
#include "../../../src/analysis/value_flow.h"
#include <cstdlib>
#include <iostream>
using namespace abcd;using namespace abcd::analysis;using namespace abcd::source;
namespace {
void Check(bool x){if(!x)std::abort();}
void DiscardedArrayDefault() {
  FunctionTree tree{};
  tree.expressions = {{SymbolExpr{{0}}, {0}}, {TreeLiteral{UndefinedLiteral{}}, {0}},
      {BinaryExpr{BinaryOperator::kStrictEqual, {0}, {1}}, {0}}, {EmptyArrayExpr{}, {0}}};
  tree.statements = {{BlockStmt{{0}, 0, 1, {}}, {0}}, {ExpressionStmt{{3}}, {0}}};
  tree.children = {{1}};
  IfStmt branch{{2}, {0}, {}};
  const auto match = [&] { return MatchDiscardedRestDefault(tree, branch); };
  const auto result = match();
  Check(result && result->target == SymbolId{0} && result->test == ExprId{0} && result->fallback == ExprId{3});
  branch.alternate = StmtId{1};
  Check(!match());
  branch.alternate.reset();
  auto& test = std::get<BinaryExpr>(tree.expressions[2].expression);
  test.operation = BinaryOperator::kEqual;
  Check(!match());
  test.operation = BinaryOperator::kStrictNotEqual;
  Check(!match());
  test.operation = BinaryOperator::kStrictEqual;
  tree.expressions[1].expression = TreeLiteral{NullLiteral{}};
  Check(!match());
  tree.expressions[1].expression = TreeLiteral{UndefinedLiteral{}};
  auto& block = std::get<BlockStmt>(tree.statements[0].statement);
  block.child_count = 2;
  Check(!match());
  block.child_count = 1;
  Check(match().has_value());
  tree.expressions[3].expression = SymbolExpr{{0}};
  Check(!match());
}
struct Fixture{ValueProgram g;EvaluationPlan p;};
Fixture Make(std::uint32_t count, bool split_keys = false, bool same_source = true, bool selected = false, std::uint32_t prefix = 0){
 Fixture f;auto& g=f.g;g.values.push_back({EntryDefinition{ParameterEntry{0}},ValueKinds::Language(),{}});
 auto add=[&](ValueOperation operation,std::uint32_t block,std::vector<std::pair<OperandRole,ValueOperand>> inputs,bool result,LanguageEffect effects=LanguageEffect::kNone,ExceptionalCompletion exceptional=ExceptionalCompletion::kImpossible){OpId id{static_cast<std::uint32_t>(g.ops.size())};UseId first{static_cast<std::uint32_t>(g.uses.size())};std::optional<ValueId> value;if(result){value=ValueId{static_cast<std::uint32_t>(g.values.size())};g.values.push_back({OpResult{id,{}},std::holds_alternative<ValueString>(operation)?ValueKinds::String():ValueKinds::Language(),{}});}for(const auto& [role,input]:inputs){UseId use{static_cast<std::uint32_t>(g.uses.size())};g.uses.push_back({id,role,ReadPurpose::kOperand,input});if(const auto* v=std::get_if<ValueId>(&input)){auto old=g.values[v->value].first_use;g.uses.back().next=old;if(old)g.uses[old->value].previous=use;g.values[v->value].first_use=use;}}const auto order=g.blocks[block].op_count++;g.origins.push_back({{id.value},{id.value},{}});g.ops.push_back({operation,{block},order,first,static_cast<std::uint32_t>(inputs.size()),value,effects,effects,exceptional,{id.value}});if(exceptional!=ExceptionalCompletion::kImpossible)g.exceptional_exits.push_back({id,{id.value},effects,{}});return value;};
 g.blocks.resize(selected ? 5 : 4);
 if (selected) {
   // Two different incoming parameters select the source before the guards.
   g.values[0].origin = PhiDefinition{{2}};
   for (std::uint32_t i = 1; i <= 2; ++i) {
     g.values.push_back({EntryDefinition{ParameterEntry{i}}, ValueKinds::Language(),
         UseId{static_cast<std::uint32_t>(g.uses.size())}});
     g.uses.emplace_back(ValueId{0}, OperandRole::kPhiInput, ReadPurpose::kOperand, ValueId{i}, EdgeId{i});
   }
   add(ValueBranch{UnaryOperator::kToBoolean}, 4, {{OperandRole::kCondition, ValueId{1}}}, false);
 }
 g.blocks[0].first_op={static_cast<std::uint32_t>(g.ops.size())};
 auto n=add(ValueBinary{BinaryOperator::kStrictNotEqual},0,{{OperandRole::kLeft,ValueId{0}},{OperandRole::kRight,SpecialValue::kNull}},true);add(ValueBranch{UnaryOperator::kToBoolean},0,{{OperandRole::kCondition,*n}},false);
 g.blocks[1].first_op={static_cast<std::uint32_t>(g.ops.size())};auto u=add(ValueBinary{BinaryOperator::kStrictNotEqual},1,{{OperandRole::kLeft,ValueId{0}},{OperandRole::kRight,SpecialValue::kUndefined}},true);add(ValueBranch{UnaryOperator::kToBoolean},1,{{OperandRole::kCondition,*u}},false);
 g.blocks[2].first_op={static_cast<std::uint32_t>(g.ops.size())};
 std::vector<std::pair<OperandRole,ValueOperand>> keys{{OperandRole::kBase,ValueId{0}}};
 const auto read_effects = LanguageEffect::kHeapRead | LanguageEffect::kUserCode;
 const auto base = [&] {
   return selected ? *add(ValueCopy{}, 2, {{OperandRole::kInput, ValueId{0}}}, true) : ValueId{0};
 };
 if (prefix) {
   std::vector<ValueId> copies;
   for (std::uint32_t i = 0; i < prefix; ++i) copies.push_back(base());
   for (const auto copy : copies)
     add(ValueNamedRead{abc::PoolIndex{0}}, 2, {{OperandRole::kBase, copy}},
         true, read_effects, ExceptionalCompletion::kMayThrow);
 }
 for(std::uint32_t i=0;i<count;++i) {
   const auto key = add(ValueString{abc::PoolIndex{i}},2,{},true);
   keys.push_back({OperandRole::kArgument,*key});
   if(split_keys) {
     const auto selected = add(ValueString{abc::PoolIndex{count+i}},2,{},true);
     const auto receiver = same_source ? ValueId{0} : *selected;
     add(ValuePropertyRead{},2,{{OperandRole::kBase,receiver},{OperandRole::kKey,*selected}},
         true,read_effects,ExceptionalCompletion::kMayThrow);
   } else {
     add(ValueNamedRead{abc::PoolIndex{i}},2,{{OperandRole::kBase,base()}},
         true,read_effects,ExceptionalCompletion::kMayThrow);
   }
 }
 keys.front().second = base();
 if(!count)keys.push_back({OperandRole::kArgument,SpecialValue::kUndefined});auto rest=add(ValueObjectRest{count?count:1},2,keys,true,LanguageEffect::kHeapRead|LanguageEffect::kHeapWrite|LanguageEffect::kAllocation|LanguageEffect::kUserCode,ExceptionalCompletion::kMayThrow);add(ValueReturn{},2,{{OperandRole::kReturnValue,*rest}},false);
 g.blocks[3].first_op={static_cast<std::uint32_t>(g.ops.size())};add(ValueThrow{ThrowKind::kPatternNonCoercible},3,{},false,LanguageEffect::kAllocation,ExceptionalCompletion::kAlwaysThrow);
 g.edges={{{0},{1},FlowEdgeKind::kTaken,0},{{0},{3},FlowEdgeKind::kFallthrough,1},{{1},{2},FlowEdgeKind::kTaken,0},{{1},{3},FlowEdgeKind::kFallthrough,1}};g.blocks[0].first_edge={0};g.blocks[0].edge_count=2;g.blocks[1].first_edge={2};g.blocks[1].edge_count=2;g.blocks[2].first_edge={4};g.blocks[3].first_edge={4};
 if (selected) {
   g.blocks[4] = {{0}, 1, {4}, 2};
   g.edges.push_back({{4}, {0}, FlowEdgeKind::kTaken, 0});
   g.edges.push_back({{4}, {0}, FlowEdgeKind::kFallthrough, 1});
 }
 f.p.operations.resize(g.ops.size());f.p.aliases.resize(g.values.size());for(std::uint32_t i=0;i<g.values.size();++i)f.p.aliases[i]={i};return f;
}
Fixture Phased(Fixture f) {
 auto old=f.g.blocks;auto arcs=f.g.edges;auto& g=f.g;g.blocks.clear();g.edges.clear();g.phases.clear();
 for(std::uint32_t i=0;i<g.ops.size();++i){auto& op=g.ops[i];const auto old_block=op.block.value;const auto terminal=op.order+1==old[old_block].op_count;
  op.block={2*i};op.order=0;
  if(op.result)std::get<OpResult>(g.values[op.result->value].origin).commit=WorkBlockId{2*i+1};
  const auto before_edge=static_cast<std::uint32_t>(g.edges.size());
  const bool normal=op.exceptional!=ExceptionalCompletion::kAlwaysThrow;
  if(normal)g.edges.push_back({{2*i},{2*i+1},FlowEdgeKind::kFallthrough,0});
  g.blocks.push_back({{i},1,{before_edge},static_cast<std::uint8_t>(normal)});
  g.phases.push_back({{2*i},{i},ExceptionPhase::kBefore,OpId{i}});
  const auto first=static_cast<std::uint32_t>(g.edges.size());
  if(normal){if(terminal){for(std::uint32_t a=0;a<old[old_block].edge_count;++a){const auto& edge=arcs[old[old_block].first_edge.value+a];g.edges.push_back({{2*i+1},{2*old[edge.target.value].first_op.value},edge.kind,edge.successor});}}
   else g.edges.push_back({{2*i+1},{2*(i+1)},FlowEdgeKind::kFallthrough,0});}
  g.blocks.push_back({{i+1},0,{first},static_cast<std::uint8_t>(g.edges.size()-first)});
  g.phases.push_back({{2*i+1},{i},ExceptionPhase::kCommit,OpId{i},normal?PhaseReachability::kReachable:PhaseReachability::kUnreachable});
 }
 return f;
}
bool Proves(const Fixture& f){try{return BuildObjectRests(f.g,f.p).entries.size()==1;}catch(TreeStructureError){return false;}}
void SelectedBases() {
  auto fixture = Phased(Make(1, false, true, true));
  auto& g = fixture.g;
  Check(std::holds_alternative<PhasedValueFlowProof>(VerifyPhasedValueFlow(g)));
  auto& p = fixture.p;
  p.aliases.clear();
  Check(std::holds_alternative<EvaluationAliasesBuilt>(BuildEvaluationAliases(g, p)));
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationAliases(g, p)));
  Check(Proves(fixture));
  for (const auto& op : g.ops) {
    if (!std::holds_alternative<ValueCopy>(op.operation)) continue;
    Check(p.aliases[op.result->value] == ValueId{0});
    auto& edge = g.edges[g.blocks[op.block.value].first_edge.value];
    edge.kind = FlowEdgeKind::kException;
    Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationAliases(g, p)));
    edge.kind = FlowEdgeKind::kFallthrough;
  }
  // Only the first copy in the long prefix reaches its own reader
  // without crossing another Get. All later copies must remain snapshots.
  constexpr std::uint32_t count = 4096;
  auto chain = Phased(Make(1, false, true, true, count));
  Check(std::holds_alternative<PhasedValueFlowProof>(VerifyPhasedValueFlow(chain.g)));
  chain.p.aliases.clear();
  Check(std::holds_alternative<EvaluationAliasesBuilt>(BuildEvaluationAliases(chain.g, chain.p)));
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationAliases(chain.g, chain.p)));
  std::uint32_t seen = 0;
  for (const auto& op : chain.g.ops) {
    if (!std::holds_alternative<ValueCopy>(op.operation)) continue;
    Check((chain.p.aliases[op.result->value] == ValueId{0}) == (seen == 0 || seen >= count));
    ++seen;
  }
  Check(seen == count + 2);
}
}
int main(){
 SelectedBases();
 DiscardedArrayDefault();
 {SemanticInstruction intrinsic{};intrinsic.operation=ThrowOperation{ScalarValue{SpecialValue::kUndefined},ThrowKind::kPatternNonCoercible};intrinsic.effects.exceptional=ExceptionalCompletion::kAlwaysThrow;auto edge=ResolveExceptionEdge(intrinsic,{});Check(edge&&std::holds_alternative<PendingException>(edge->exception));intrinsic.operation=ThrowOperation{ScalarValue{SpecialValue::kUndefined}};edge=ResolveExceptionEdge(intrinsic,{});Check(edge&&std::holds_alternative<ThrownValue>(edge->exception));}

 for(auto count : {1U,2U,200U,201U,400U}) {
   Check(!Proves(Make(count, true, false)));
   for(bool phased : {false,true}) {
     const auto fixture = phased ? Phased(Make(count,true)) : Make(count,true);
     auto proof = BuildObjectRests(fixture.g,fixture.p);
     Check(proof.entries.size() == 1 && proof.entries.front().fields.size() == count);
     for(const auto& field : proof.entries.front().fields) {
       Check(field.extraction_key && field.read);
       const auto id = std::get<ValueId>(*field.extraction_key);
       Check(id != std::get<ValueId>(field.key));
       const auto definition = std::get<OpResult>(fixture.g.values[id.value].origin).op;
       Check(proof.placements[definition.value] == ObjectRestPlacement::kSnapshot);
     }
     Check(VerifyObjectRests(fixture.g,fixture.p,proof));
     proof.entries.front().fields.front().extraction_key.reset();
     Check(!VerifyObjectRests(fixture.g,fixture.p,proof));
   }
 }
 for(bool wide:{false,true})for(auto count:{1U,200U,201U,400U,800U}) {
  if(!wide&&count>256)continue;
  const auto code=wide?abc::Opcode::kWIDE_CREATEOBJECTWITHEXCLUDEDKEYS_PREF_IMM16_V8_V8:abc::Opcode::kCREATEOBJECTWITHEXCLUDEDKEYS_IMM8_V8_V8;
  const auto raw=static_cast<std::uint32_t>(code);std::vector<std::uint8_t> bytes{static_cast<std::uint8_t>(raw)};if(wide)bytes.push_back(raw>>8);bytes.push_back((count-1)&255);if(wide)bytes.push_back((count-1)>>8);bytes.push_back(1);bytes.push_back(3);
  auto decoded=std::get<abc::DecodedInstruction>(abc::DecodeInstruction(bytes,abc::ProfileId::kDynamic2400));
  const auto semantic=std::get<SemanticInstruction>(LiftSemanticInstruction({{0},decoded},abc::ProfileId::kDynamic2400,count+4));
  const auto& op=std::get<ObjectRest>(semantic.operation);Check(op.count==count&&op.first.value==3&&op.object.value==1);
  auto operands=std::get<OperandView>(OperandView::Build(semantic));Check(operands.Count()==count+1);Check(operands.At(0)->role==OperandRole::kBase);Check(std::get<abc::RegisterId>(operands.At(count)->value).value==count+2);Check(!operands.At(count+1));
  Check(std::holds_alternative<ScalarError>(LiftObjectRest(decoded,count+2)));auto wrong=decoded;wrong.operands[2].raw_bits=256;Check(std::get<ScalarError>(LiftObjectRest(wrong,2000))==ScalarError::kMalformedInstruction);
 }

 for(auto count:{0U,1U,200U,201U,400U,800U}){auto f=Make(count);auto split=Phased(f);if(!Proves(split)){auto flow=VerifyPhasedValueFlow(split.g);std::cerr<<"phased failed count="<<count<<" availability="<<(std::holds_alternative<ValueAvailabilityError>(flow)?int(std::get<ValueAvailabilityError>(flow)):-1)<<"\n";}Check(Proves(split));auto proof=BuildObjectRests(f.g,f.p);Check(proof.entries.size()==1&&proof.entries[0].fields.size()==count);Check(VerifyObjectRests(f.g,f.p,proof));auto omitted=proof; if(count){omitted.entries[0].fields.pop_back();Check(!VerifyObjectRests(f.g,f.p,omitted));} if(count>1){auto swapped=proof;std::swap(swapped.entries[0].fields[0],swapped.entries[0].fields[1]);Check(!VerifyObjectRests(f.g,f.p,swapped));} auto duplicated=proof;duplicated.entries.push_back(duplicated.entries.front());Check(!VerifyObjectRests(f.g,f.p,duplicated));auto forged=std::move(proof);++forged.entries[0].source.value;Check(!VerifyObjectRests(f.g,f.p,forged));
 auto wrong=f;wrong.g.edges[0].target={2};Check(!Proves(wrong));wrong=f;std::get<ValueBinary>(wrong.g.ops[0].operation).op=BinaryOperator::kStrictEqual;Check(!Proves(wrong));
 wrong=f;wrong.g.exceptional_exits.clear();Check(!Proves(wrong));
 if(count){wrong=f;wrong.g.exceptional_exits.front().handler=ValueHandler{{{0},{0},{123}},{3}};Check(!Proves(wrong));wrong=f;for(auto& op:wrong.g.ops)if(auto* read=std::get_if<ValueNamedRead>(&op.operation)){++read->name.value;break;}Check(!Proves(wrong));}
 }
 std::cout<<"object-rest identity, guard, key, mutation passed\n";
}
