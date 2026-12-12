// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/cell_parameter_default.h"
#include "../../../src/source/default_body.h"
#include "../../../src/source/parameter_recovery.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/default_signature.h"
#include "../../../src/source/default_functions.h"
#include "../../../src/source/function_tree.h"
#include "../../../src/source/function_abi.h"
#include "../../../src/source/capture_aliases.h"
#include "../../../src/source/cell_parameter_default_json.h"
#include "../../../src/source/family_route_failure.h"
#include "../../../tools/record_failure_json.h"
#include "../../../src/analysis/value_flow.h"
#include <algorithm>
#include <bit>
#include <iostream>
#include <source_location>
#include <cstdlib>
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
namespace {
void Check(bool ok,std::source_location at=std::source_location::current()) {if(!ok){std::cerr<<"cell_parameter_default_test:"<<at.line()<<'\n';std::abort();}}
void Relink(ValueProgram& g) {
  for(auto& v:g.values)v.first_use.reset();std::vector<std::optional<UseId>> last(g.values.size());
  for(std::uint32_t i=0;i<g.uses.size();++i){auto& u=g.uses[i];u.previous.reset();u.next.reset();
    if(u.life!=ValueLife::kLive)continue;if(const auto* v=std::get_if<ValueId>(&u.operand)) {
      u.previous=last[v->value];if(u.previous)g.uses[u.previous->value].next=UseId{i};else g.values[v->value].first_use=UseId{i};last[v->value]=UseId{i};}}
}
struct Builder {
  ValueProgram g;
  WorkBlockId block;
  void Block(){block={static_cast<std::uint32_t>(g.blocks.size())};g.blocks.push_back({{static_cast<std::uint32_t>(g.ops.size())},0,{static_cast<std::uint32_t>(g.edges.size())},0});}
  void Edge(WorkBlockId target,FlowEdgeKind kind){auto& b=g.blocks[block.value];g.edges.push_back({block,target,kind,b.edge_count++});}
  OpId Op(ValueOperation value,std::initializer_list<std::pair<OperandRole,ValueOperand>> inputs={},bool result=false,
      LanguageEffect effects=LanguageEffect::kNone,bool throws=false) {
    const OpId id{static_cast<std::uint32_t>(g.ops.size())};const UseId first{static_cast<std::uint32_t>(g.uses.size())};
    for(auto [role,v]:inputs)g.uses.push_back({id,role,ReadPurpose::kOperand,v});
    std::optional<ValueId> out;
    if(result){out=ValueId{static_cast<std::uint32_t>(g.values.size())};g.values.push_back({OpResult{id},ValueKinds::Language()});}
    g.ops.push_back({value,block,g.blocks[block.value].op_count++,first,static_cast<std::uint32_t>(inputs.size()),out,
      effects,throws?effects:LanguageEffect::kNone,throws?ExceptionalCompletion::kMayThrow:ExceptionalCompletion::kImpossible,{id.value}});
    g.origins.push_back({{id.value},{id.value},abc::CodeOffset{id.value+100}});
    g.input.sites.push_back(id);
    if(throws)g.exceptional_exits.push_back({id,{id.value},effects,{}});
    return id;
  }
  ValueId Result(OpId id){return *g.ops[id.value].result;}
  ValueOperand Copy(ValueOperand v,bool copies){return copies?ValueOperand{Result(Op(ValueCopy{},{{OperandRole::kInput,v}},true))}:v;}
};
enum class Adverse { kNone, kDuplicateGuard, kDoubleRead, kProvidedRead, kPrefixObservation, kMissingGuard, kBypass, kInitializerObservation, kRepeatedStore, kMissingArmStore };
using TestLiteral = std::variant<ValueOperand, abc::PoolIndex>;
constexpr auto kCreationEffects = LanguageEffect::kEnvironmentRead | LanguageEffect::kModuleRead |
    LanguageEffect::kHeapRead | LanguageEffect::kAllocation;
ValueProgram Chain(std::uint32_t count,bool copies=false,bool split=false,Adverse adverse=Adverse::kNone,bool provided_split=false,bool function=false,bool mixed=false,
    std::optional<TestLiteral> literal={}, std::optional<ValueOperand> local_initializer={},
    bool hoisted_function = false, bool member_read = false) {
  Builder b;for(std::uint32_t i=0;i<count;++i)b.g.values.push_back({EntryDefinition{ParameterEntry{i}},ValueKinds::Language()});
  const auto locals = static_cast<std::uint16_t>(count + (local_initializer.has_value() || hoisted_function));
  b.Block();const auto environment=b.Op(ValueEnvironmentPush{locals,{}},{},true,LanguageEffect::kEnvironmentWrite);
  b.g.values[b.Result(environment).value].domain=ValueKinds::Environment();
  std::optional<std::size_t> bypass;
  if(adverse==Adverse::kBypass){
    b.Op(ValueBranch{UnaryOperator::kTrueOrNonzeroNumber},{{OperandRole::kCondition,SpecialValue::kTrue}});
    b.Edge({b.block.value+1},FlowEdgeKind::kTaken);bypass=b.g.edges.size();b.Edge({0},FlowEdgeKind::kFallthrough);b.Block();
  }
  if(adverse==Adverse::kPrefixObservation)b.Op(ValueDebugger{},{},false,LanguageEffect::kGuard);
  const LexicalAddress body_local{{0},{static_cast<std::uint16_t>(count)}};
  if (hoisted_function)
    local_initializer = b.Result(b.Op(ValueFunctionCreation{CreationKind::kFunction,{2},0,
        HomeObjectInput::kCurrentFunction,0}, {}, true, kCreationEffects, true));
  if (local_initializer && adverse!=Adverse::kMissingArmStore) {
    const auto value=b.Copy(*local_initializer,copies);
    b.Op(ValueLexicalStore{body_local},{{OperandRole::kStoredValue,value}},false,LanguageEffect::kLexicalWrite|LanguageEffect::kEnvironmentRead);
    if (adverse==Adverse::kRepeatedStore)
      b.Op(ValueLexicalStore{body_local},{{OperandRole::kStoredValue,SpecialValue::kNull}},false,LanguageEffect::kLexicalWrite|LanguageEffect::kEnvironmentRead);
  }
  for(std::uint32_t i=0;i<count;++i){
    if(adverse==Adverse::kProvidedRead)b.Op(ValueLexicalLoad{{{1},{0}}},{},true,LanguageEffect::kLexicalRead|LanguageEffect::kEnvironmentRead);
    const LexicalAddress local{{0},{static_cast<std::uint16_t>(i)}};
    b.Op(ValueLexicalStore{local},{{OperandRole::kStoredValue,b.Copy(ValueId{i},copies)}},false,LanguageEffect::kLexicalWrite|LanguageEffect::kEnvironmentRead);
    auto test=b.Result(b.Op(ValueLexicalLoad{local},{},true,LanguageEffect::kLexicalRead|LanguageEffect::kEnvironmentRead));
    const auto compared=b.Copy(test,copies);
    if(split){b.Edge({b.block.value+1},FlowEdgeKind::kFallthrough);b.Block();}
    auto comparison=b.Result(b.Op(ValueBinary{BinaryOperator::kStrictEqual},{{OperandRole::kLeft,compared},{OperandRole::kRight,SpecialValue::kUndefined}},true));
    b.Op(ValueBranch{UnaryOperator::kTrueOrNonzeroNumber},{{OperandRole::kCondition,b.Copy(comparison,copies)}});
    const auto header=b.block.value;const auto join=header+(split?4U:2U)+(provided_split?1U:0U);
    b.Edge({header+(provided_split?2U:1U)},FlowEdgeKind::kTaken);b.Edge({provided_split?header+1:join},FlowEdgeKind::kFallthrough);
    if(provided_split){b.Block();b.Op(ValueNop{});b.Edge({join},FlowEdgeKind::kFallthrough);}
    b.Block();
    if (local_initializer && adverse==Adverse::kMissingArmStore)
      b.Op(ValueLexicalStore{body_local},{{OperandRole::kStoredValue,*local_initializer}},false,LanguageEffect::kLexicalWrite|LanguageEffect::kEnvironmentRead);
    const bool function_source=function&&(!mixed||i%2==0);
    ValueOperand read;
    if (literal) {
      if (const auto* value=std::get_if<ValueOperand>(&*literal)) read=b.Copy(*value,copies);
      else read=b.Result(b.Op(ValueString{std::get<abc::PoolIndex>(*literal)},{},true));
    } else if (function_source) {
      read=b.Result(b.Op(ValueFunctionCreation{CreationKind::kFunction,{1},0,HomeObjectInput::kCurrentFunction,0},{},true,kCreationEffects,true));
    } else {
      read=b.Result(b.Op(ValueLexicalLoad{{{1},{0}}},{},true,LanguageEffect::kLexicalRead|LanguageEffect::kEnvironmentRead));
    }
    if(b.g.blocks.back().op_count==0)b.Op(ValueNop{});
    if(adverse==Adverse::kDoubleRead)b.Op(ValueLexicalLoad{{{1},{0}}},{},true,LanguageEffect::kLexicalRead|LanguageEffect::kEnvironmentRead);
    auto rhs=b.Copy(read,copies);
    if(adverse==Adverse::kInitializerObservation)b.Op(ValueGuard{abc::PoolIndex{18}},
        {{OperandRole::kGuardValue,b.Copy(rhs,!std::holds_alternative<ValueId>(rhs))}},false,LanguageEffect::kGuard,true);
    if(split){b.Edge({b.block.value+1},FlowEdgeKind::kFallthrough);b.Block();}
    if(!function_source&&!literal&&adverse!=Adverse::kMissingGuard)b.Op(ValueGuard{abc::PoolIndex{17}},{{OperandRole::kGuardValue,rhs}},false,LanguageEffect::kGuard,true);
    if(function_source||literal||adverse==Adverse::kMissingGuard)b.Op(ValueNop{});
    if(split){b.Edge({b.block.value+1},FlowEdgeKind::kFallthrough);b.Block();}
    if(adverse==Adverse::kDuplicateGuard)b.Op(ValueGuard{abc::PoolIndex{17}},{{OperandRole::kGuardValue,rhs}},false,LanguageEffect::kGuard,true);
    if (member_read) rhs = b.Result(b.Op(ValueNamedRead{{21}}, {{OperandRole::kBase, rhs}}, true,
        LanguageEffect::kHeapRead | LanguageEffect::kUserCode, true));
    b.Op(ValueLexicalStore{local},{{OperandRole::kStoredValue,rhs}},false,LanguageEffect::kLexicalWrite|LanguageEffect::kEnvironmentRead);
    b.Edge({join},FlowEdgeKind::kFallthrough);b.Block();
  }
  if(bypass)b.g.edges[*bypass].target=b.block;
  if(local_initializer)b.Op(ValueLexicalLoad{body_local},{},true,LanguageEffect::kLexicalRead|LanguageEffect::kEnvironmentRead);
  for(std::uint32_t i=0;i<count;++i)b.Op(ValueLexicalLoad{{{0},{static_cast<std::uint16_t>(i)}}},{},true,LanguageEffect::kLexicalRead|LanguageEffect::kEnvironmentRead);
  b.Op(ValueReturn{},{{OperandRole::kReturnValue,SpecialValue::kUndefined}});Relink(b.g);return b.g;
}
struct Input {
  ValueEnvironments environments;CellPlan cells;ParameterPlan parameters;
  template<class T,class E> static T Take(std::variant<T,E> r,std::source_location at=std::source_location::current()) {
    if(const auto* e=std::get_if<E>(&r)){std::cerr<<"input error "<<static_cast<unsigned>(*e)<<" at "<<at.line()<<'\n';std::abort();}
    return std::get<T>(std::move(r));
  }
  Input(const ValueProgram& g,std::uint32_t n)
      : environments(Take(BuildValueEnvironments(g))),
        cells(Take(BuildCellPlan(g,environments))),
        parameters(Take(BuildParameterPlan(g,n))) {}

};
CellParameterDefaultProof Build(const ValueProgram& g,const Input& in) {
  auto r=CellParameterDefaultProof::Build(g,in.environments,in.cells,in.parameters,0);
  if(const auto* f=std::get_if<CellParameterDefaultFailure>(&r))std::cerr<<"proof refusal "<<static_cast<unsigned>(f->kind)<<" op "<<(f->location.operation?f->location.operation->value:99999)<<'\n';
  Check(std::holds_alternative<CellParameterDefaultProof>(r));return std::get<CellParameterDefaultProof>(std::move(r));
}
void Scale() {
  for(auto n:{1U,2U,200U,201U,400U,800U}) {
    auto g=Chain(n,true,true);Input in(g,n);auto proof=Build(g,in);Check(proof.Defaults().size()==n);
    auto v=VerifyCellParameterDefaults(g,in.environments,in.cells,in.parameters,0,proof.Defaults());Check(std::holds_alternative<CellParameterDefaultCost>(v));
    const auto cost=proof.Cost();Check(cost.allocated_bytes<static_cast<std::size_t>(n+1)*60000);
    auto exact=CellParameterDefaultProof::Build(g,in.environments,in.cells,in.parameters,0,{cost.allocated_bytes,cost.work});Check(std::holds_alternative<CellParameterDefaultProof>(exact));
    auto short_bytes=CellParameterDefaultProof::Build(g,in.environments,in.cells,in.parameters,0,{cost.allocated_bytes-1,cost.work});
    Check(std::get<CellParameterDefaultFailure>(short_bytes).kind==CellParameterDefaultError::kResourceLimit);
    auto short_work=CellParameterDefaultProof::Build(g,in.environments,in.cells,in.parameters,0,{cost.allocated_bytes,cost.work-1});
    Check(std::get<CellParameterDefaultFailure>(short_work).kind==CellParameterDefaultError::kWorkLimit);
    const auto vc=std::get<CellParameterDefaultCost>(v);
    Check(std::holds_alternative<CellParameterDefaultCost>(VerifyCellParameterDefaults(g,in.environments,in.cells,in.parameters,0,proof.Defaults(),{vc.allocated_bytes,vc.work})));
    Check(std::holds_alternative<CellParameterDefaultFailure>(VerifyCellParameterDefaults(g,in.environments,in.cells,in.parameters,0,proof.Defaults(),{vc.allocated_bytes-1,vc.work})));
  }
}
void Variants() {
  for(bool copy:{false,true})for(bool split:{false,true}) {
    auto g=Chain(2,copy,split);Input in(g,2);auto proof=Build(g,in);Check(proof.Defaults().size()==2);
    // Change the SSA numbering without changing any semantic entry identity.
    std::swap(g.values[0],g.values[1]);
    for(auto& use:g.uses)if(auto* v=std::get_if<ValueId>(&use.operand);v&&v->value<2)v->value=1-v->value;
    Relink(g);Input reordered(g,2);Check(Build(g,reordered).Defaults().size()==2);
  }
  for(auto mode:{Adverse::kDuplicateGuard,Adverse::kDoubleRead,Adverse::kProvidedRead,Adverse::kPrefixObservation,Adverse::kMissingGuard,Adverse::kBypass}) {
    auto g=Chain(1,false,true,mode);Input in(g,1);
    Check(std::holds_alternative<CellParameterDefaultFailure>(CellParameterDefaultProof::Build(g,in.environments,in.cells,in.parameters,0)));
  }
}
void RetainedMemberDefault() {
  for (const bool copies : {false, true}) for (const bool split : {false, true}) {
    auto graph = Chain(1, copies, split, Adverse::kNone, split, false, false, {}, {}, false, true);
    Input input(graph, 1);
    std::optional<RetainedCellParameterDefault> retained;
    const auto proof = CellParameterDefaultProof::Build(graph, input.environments, input.cells,
        input.parameters, 0, {}, &retained);
    Check(std::get<CellParameterDefaultFailure>(proof).kind == CellParameterDefaultError::kOuterBinding);
    Check(retained && retained->Matches(graph, 0));
    auto residual = DefaultBody::BuildLengthMarker(graph, input.parameters, 0, {}, &*retained);
    auto& body = std::get<DefaultBody>(residual);
    const auto signature = body.Signature();
    Check(signature.Defaults().size() == 1 && signature.Operations().empty());
    Check(body.Graph().ops.size() == graph.ops.size() && body.Graph().uses.size() == graph.uses.size() &&
        body.Graph().edges.size() == graph.edges.size() &&
        body.Graph().exceptional_exits.size() == graph.exceptional_exits.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& before = graph.ops[i];
      const auto& after = body.Graph().ops[i];
      Check(after.operation == before.operation && after.origin == before.origin && after.life == before.life &&
          after.block == before.block && after.exceptional == before.exceptional);
    }
    for (std::size_t i = 0; i < graph.exceptional_exits.size(); ++i) {
      const auto& before = graph.exceptional_exits[i];
      const auto& after = body.Graph().exceptional_exits[i];
      Check(after.op == before.op && after.origin == before.origin &&
          after.before_throw == before.before_throw && after.handler == before.handler);
    }

    auto other = graph;
    Input other_input(other, 1);
    Check(std::get<DefaultBodyError>(DefaultBody::BuildLengthMarker(other, other_input.parameters,
        0, {}, &*retained)) == DefaultBodyError::kRevision);
    // The same initializer effects on the provided edge do not establish a
    // default, even with matching length metadata and an undefined test.
    for (auto& op : other.ops) if (auto* branch = std::get_if<ValueBranch>(&op.operation))
      branch->predicate = UnaryOperator::kFalseOrZero;
    const auto changed = CellParameterDefaultProof::Build(other, other_input.environments,
        other_input.cells, other_input.parameters, 0, {}, &retained);
    Check(std::holds_alternative<CellParameterDefaultFailure>(changed) && !retained);
  }
}
void RetainedLocalInitializers() {
  for (const auto value : {SpecialValue::kUndefined, SpecialValue::kFalse}) {
    for (const bool copies : {false, true}) {
      auto graph=Chain(2,copies,true,Adverse::kNone,true,false,false,{},ValueOperand{value});
      Input input(graph,2);
      const auto body=DefaultBody::BuildCellParameter(graph,input.environments,input.cells,input.parameters,0);
      const auto* residual=std::get_if<DefaultBody>(&body);
      Check(residual && std::holds_alternative<CellParameterDefaultCost>(residual->VerifyCellParameterSource({})));
      const auto store=std::find_if(residual->Graph().ops.begin(),residual->Graph().ops.end(),[](const auto& op) {
        const auto* write=std::get_if<ValueLexicalStore>(&op.operation);
        return write && write->address.slot.value==2;
      });
      Check(store!=residual->Graph().ops.end() && store->life==ValueLife::kLive);
    }
  }
  for (const auto adverse : {Adverse::kRepeatedStore, Adverse::kMissingArmStore}) {
    auto graph=Chain(1,true,true,adverse,false,false,false,{},ValueOperand{SpecialValue::kUndefined});
    Input input(graph,1);
    const auto proof=CellParameterDefaultProof::Build(graph,input.environments,input.cells,input.parameters,0);
    const auto* failure=std::get_if<CellParameterDefaultFailure>(&proof);
    Check(failure && failure->kind==CellParameterDefaultError::kPrefixObservation);
  }
}
void RetainedHoistedFunction() {
  const auto instance = [](std::uint32_t count, std::optional<TestLiteral> literal) {
    return Chain(count,true,true,Adverse::kNone,true,false,false,literal,{},true);
  };
  for (const auto count : {1U, 2U, 200U, 201U, 400U}) {
    auto graph = instance(count, ValueOperand{SpecialValue::kFalse});
    Input input(graph,count);
    const auto body = Input::Take(DefaultBody::BuildCellParameter(
        graph,input.environments,input.cells,input.parameters,0));
    Check(std::holds_alternative<CellParameterDefaultCost>(body.VerifyCellParameterSource({})));
    Check(body.Signature().Defaults().size() == count && body.SignatureCreations().empty());
    Check(body.Graph().exceptional_exits.size() == 1);
    const auto origin = graph.exceptional_exits.front();
    Check(body.Graph().exceptional_exits.front().op == origin.op &&
        body.Graph().ops[origin.op.value].life == ValueLife::kLive);
  }
  // A guarded capture default may throw before the original creation would.
  auto effectful = instance(1, {});
  Input input(effectful,1);
  const auto refused = CellParameterDefaultProof::Build(
      effectful,input.environments,input.cells,input.parameters,0);
  Check(std::get<CellParameterDefaultFailure>(refused).kind == CellParameterDefaultError::kPrefixObservation);
}
void FunctionDefaults() {
  for(auto n:{1U,200U,201U,400U,800U})for(bool copies:{false,true})for(bool split:{false,true}) {
    auto g=Chain(n,copies,split,Adverse::kNone,split,true);Input in(g,n);auto proof=Build(g,in);
    Check(proof.Defaults().size()==n);
    const auto checked=VerifyCellParameterDefaults(g,in.environments,in.cells,in.parameters,0,proof.Defaults());
    Check(std::holds_alternative<CellParameterDefaultCost>(checked));
    const auto cost=proof.Cost();
    Check(std::holds_alternative<CellParameterDefaultProof>(CellParameterDefaultProof::Build(g,in.environments,in.cells,in.parameters,0,{cost.allocated_bytes,cost.work})));
    Check(std::get<CellParameterDefaultFailure>(CellParameterDefaultProof::Build(g,in.environments,in.cells,in.parameters,0,{cost.allocated_bytes-1,cost.work})).kind==CellParameterDefaultError::kResourceLimit);
    Check(std::get<CellParameterDefaultFailure>(CellParameterDefaultProof::Build(g,in.environments,in.cells,in.parameters,0,{cost.allocated_bytes,cost.work-1})).kind==CellParameterDefaultError::kWorkLimit);
    auto residual=DefaultBody::BuildCellParameter(g,in.environments,in.cells,in.parameters,0);
    Check(std::holds_alternative<DefaultBody>(residual));auto& body=std::get<DefaultBody>(residual);
    Check(body.SignatureCreations().size()==n&&body.SignatureCaptures().empty());
    Check(body.SignatureExceptions().size()==n&&body.Graph().exceptional_exits.empty());
    const auto residual_checked=body.VerifyCellParameterSource({});
    Check(std::holds_alternative<CellParameterDefaultCost>(residual_checked));
    const auto residual_cost=std::get<CellParameterDefaultCost>(residual_checked);
    // Nested planners need transient scratch beyond their retained result sizes.
    // This cost is not a minimum peak-memory budget or an RSS measurement.
    Check(std::holds_alternative<CellParameterDefaultCost>(body.VerifyCellParameterSource({SemanticBudget{}.bytes,residual_cost.work})));
    Check(std::get<CellParameterDefaultFailure>(body.VerifyCellParameterSource({0,residual_cost.work})).kind==CellParameterDefaultError::kResourceLimit);
    Check(std::get<CellParameterDefaultFailure>(body.VerifyCellParameterSource({SemanticBudget{}.bytes,residual_cost.work-1})).kind==CellParameterDefaultError::kWorkLimit);
    Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(body.Graph())));
    auto exact=DefaultBody::BuildCellParameter(g,in.environments,in.cells,in.parameters,0,{body.AllocatedBytes(),body.Work()});
    Check(std::holds_alternative<DefaultBody>(exact));
    Check(std::get<DefaultBodyError>(DefaultBody::BuildCellParameter(g,in.environments,in.cells,in.parameters,0,{body.AllocatedBytes()-1,body.Work()}))==DefaultBodyError::kResourceLimit);
    Check(std::get<DefaultBodyError>(DefaultBody::BuildCellParameter(g,in.environments,in.cells,in.parameters,0,{body.AllocatedBytes(),body.Work()-1}))==DefaultBodyError::kWorkLimit);
    for(const auto& creation:body.SignatureCreations()) {
      Check(body.CreationAt(creation.site)==&creation);
      Check(!body.Graph().input.sites[creation.site.value]);
      Check(body.Graph().ops[creation.creation.value].life==ValueLife::kRemoved);
      Check(std::holds_alternative<ValueFunctionCreation>(body.CellParameterOriginal()->ops[creation.creation.value].operation));
    }
    std::vector<FunctionBinding> signature_bindings;
    for (const auto& creation : body.SignatureCreations())
      signature_bindings.push_back({creation.creation, {creation.parameter + 1}});
    std::sort(signature_bindings.begin(), signature_bindings.end(), [](const auto& a, const auto& b) { return a.Key() < b.Key(); });
    const auto partition = PartitionDefaultFunctions(body, signature_bindings);
    Check(std::holds_alternative<DefaultFunctions>(partition));
    const auto& functions = std::get<DefaultFunctions>(partition);
    Check(functions.body.empty() && functions.signature.size() == n);
    Check(std::holds_alternative<std::uint64_t>(VerifyDefaultFunctions(body, signature_bindings, functions)));
    auto wrong_owner = functions;
    ++wrong_owner.signature.back().parameter.value;
    Check(std::get<DefaultSignatureError>(VerifyDefaultFunctions(body, signature_bindings, wrong_owner)) == DefaultSignatureError::kPlacement);
    FunctionTree tree;
    Check(std::get<DefaultSignatureError>(BuildDefaultSignature(body,tree))==DefaultSignatureError::kContext);
    Check(std::get<DefaultSignatureError>(VerifyDefaultSignature(body,tree))==DefaultSignatureError::kContext);
    if(n!=1)continue;
    auto diagnostic=DiagnoseCellParameterDefaults(g,in.environments,in.cells,in.parameters,0,{1},{});
    Check(diagnostic.verified&&diagnostic.creation&&!diagnostic.evidence.outer);
    auto json=CellParameterDefaultJson(diagnostic);Check(json.contains("creation")&&!json.contains("read")&&!json.contains("guard"));
    auto parsed=ParseCellParameterDefault(json);Check(parsed&&parsed->creation->operation==diagnostic.creation->operation);
    json["outer"]={{"depth",0},{"slot",0}};Check(!ParseCellParameterDefault(json));
    std::vector<CellParameterDefault> records(proof.Defaults().begin(),proof.Defaults().end());
    auto wrong=records;std::get<CellParameterFunction>(wrong[0].source).creation=wrong[0].test;
    Check(std::holds_alternative<CellParameterDefaultFailure>(VerifyCellParameterDefaults(g,in.environments,in.cells,in.parameters,0,wrong)));
    wrong=records;std::swap(wrong[0].missing,wrong[0].provided);
    Check(std::holds_alternative<CellParameterDefaultFailure>(VerifyCellParameterDefaults(g,in.environments,in.cells,in.parameters,0,wrong)));
    auto changed=g;changed.exceptional_exits.front().handler=ValueHandler{{},{records[0].join}};
    Check(std::holds_alternative<CellParameterDefaultFailure>(VerifyCellParameterDefaults(changed,in.environments,in.cells,in.parameters,0,records)));
    changed=g;changed.exceptional_exits.clear();
    Check(std::holds_alternative<CellParameterDefaultFailure>(VerifyCellParameterDefaults(changed,in.environments,in.cells,in.parameters,0,records)));
    // A default function escaping through an additional use is not private initialization.
    changed=g;const auto initializer=*g.ops[records[0].Initializer().value].result;
    changed.uses.back().operand=initializer;Relink(changed);
    Check(std::holds_alternative<CellParameterDefaultFailure>(CellParameterDefaultProof::Build(changed,in.environments,in.cells,in.parameters,0)));
  }
  for(auto adverse:{Adverse::kProvidedRead,Adverse::kPrefixObservation,Adverse::kBypass,Adverse::kInitializerObservation}) {
    auto g=Chain(1,true,true,adverse,true,true);Input in(g,1);
    Check(std::holds_alternative<CellParameterDefaultFailure>(CellParameterDefaultProof::Build(g,in.environments,in.cells,in.parameters,0)));
  }
}
void AggregateDefaults() {
  for (auto count : {1U, 200U, 201U, 400U, 800U}) {
    auto graph = Chain(count, true, true, Adverse::kNone, true, true);
    bool array = true;
    for (auto& op : graph.ops) {
      if (!std::holds_alternative<ValueFunctionCreation>(op.operation)) continue;
      op.operation = array ? ValueOperation{ValueArrayAllocation{}} : ValueOperation{ValueObjectAllocation{}};
      op.normal = LanguageEffect::kAllocation;
      op.before_throw = array ? LanguageEffect::kNone : LanguageEffect::kAllocation;
      op.exceptional = array ? ExceptionalCompletion::kImpossible : ExceptionalCompletion::kMayThrow;
      array = !array;
    }
    for (auto& exit : graph.exceptional_exits)
      exit.before_throw = graph.ops[exit.op.value].before_throw;
    std::erase_if(graph.exceptional_exits, [](const auto& exit) {
      return exit.before_throw == LanguageEffect::kNone;
    });
    Input input(graph, count);
    const auto proof = Build(graph, input);
    Check(proof.Defaults().size() == count);
    const auto body = Input::Take(DefaultBody::BuildCellParameter(
        graph, input.environments, input.cells, input.parameters, 0));
    Check(body.SignatureCreations().empty() && body.SignatureCaptures().empty() &&
        body.SignatureExceptions().size() == count / 2 && body.Graph().exceptional_exits.empty());
    Check(std::holds_alternative<CellParameterDefaultCost>(body.VerifyCellParameterSource({})));
    for (std::size_t i = 0; i < count; ++i) {
      const auto kind = i % 2 == 0 ? AggregateKind::kArray : AggregateKind::kObject;
      Check(body.Signature().Defaults()[i].empty_aggregate == kind);
      Check(body.Graph().ops[proof.Defaults()[i].Initializer().value].life == ValueLife::kRemoved);
    }
    auto forged = std::vector<CellParameterDefault>(proof.Defaults().begin(), proof.Defaults().end());
    std::get<CellParameterAllocation>(forged.front().source).kind = AggregateKind::kObject;
    Check(std::holds_alternative<CellParameterDefaultFailure>(
        VerifyCellParameterDefaults(graph, input.environments, input.cells, input.parameters, 0, forged)));
  }
}
void LiteralDefaults() {
  const TestLiteral literals[]{ValueOperand{SpecialValue::kFalse},ValueOperand{SpecialValue::kNull},
      ValueOperand{analysis::IntegerLiteral{17}},ValueOperand{Float64Bits{std::bit_cast<std::uint64_t>(-0.0)}},
      abc::PoolIndex{42}};
  for (const auto& literal : literals) for (bool copies : {false,true}) for (bool split : {false,true}) {
    auto g=Chain(2,copies,split,Adverse::kNone,split,false,false,literal);
    Input input(g,2);
    const auto proof=Build(g,input);
    const auto body=Input::Take(DefaultBody::BuildCellParameter(g,input.environments,input.cells,input.parameters,0));
    Check(std::holds_alternative<CellParameterDefaultCost>(body.VerifyCellParameterSource({})));
    Check(body.SignatureExceptions().empty()&&body.SignatureCreations().empty());
    const auto* pool=std::get_if<abc::PoolIndex>(&literal);
    Check(body.SignatureConstants().size()==(pool?2:0));
    for (const auto& d : proof.Defaults()) {
      const auto& observed=std::get<CellParameterLiteral>(d.source);
      Check(observed.materialization.has_value()==(copies||pool));
      Check(body.Graph().ops[d.Initializer().value].life==ValueLife::kRemoved);
      Check(body.Graph().ops[d.initial_store.value].life==ValueLife::kLive);
    }
    auto forged=std::vector<CellParameterDefault>(proof.Defaults().begin(),proof.Defaults().end());
    std::get<CellParameterLiteral>(forged.front().source).value=std::get<CellParameterLiteral>(forged.back().source).value;
    if(pool)std::get<CellParameterLiteral>(forged.front().source).value=abc::PoolIndex{43};
    Check(std::holds_alternative<CellParameterDefaultFailure>(
        VerifyCellParameterDefaults(g,input.environments,input.cells,input.parameters,0,forged)));
    const auto diagnostic=DiagnoseCellParameterDefaults(g,input.environments,input.cells,input.parameters,0,{1},{});
    const auto json=CellParameterDefaultJson(diagnostic);
    const auto parsed=ParseCellParameterDefault(json);
    Check(parsed&&parsed->literal&&parsed->literal->operation==proof.Defaults().front().Initializer());
    auto bad=Chain(2,copies,split,Adverse::kInitializerObservation,split,false,false,literal);
    Input adverse(bad,2);
    Check(std::holds_alternative<CellParameterDefaultFailure>(
        CellParameterDefaultProof::Build(bad,adverse.environments,adverse.cells,adverse.parameters,0)));
  }
}
void CreationResidualMutations() {
  auto g=Chain(2,true,true,Adverse::kNone,true,true,true);Input in(g,2);
  auto body=std::get<DefaultBody>(DefaultBody::BuildCellParameter(g,in.environments,in.cells,in.parameters,0));
  Check(body.SignatureCreations().size()==1&&body.SignatureCaptures().size()==1&&body.SignatureExceptions().size()==2);
  const auto reject=[&]{Check(std::holds_alternative<CellParameterDefaultFailure>(body.VerifyCellParameterSource({})));};
  const auto accept=[&]{Check(std::holds_alternative<CellParameterDefaultCost>(body.VerifyCellParameterSource({})));};
  accept();
  auto& creation=const_cast<SignatureCreation&>(body.SignatureCreations()[0]);
  const auto saved=creation;creation.parameter=1;reject();creation=saved;
  creation.site.value++;reject();creation=saved;
  creation.creation=body.ParameterCommits()[0].store;reject();creation=saved;
  auto& graph=const_cast<ValueProgram&>(body.Graph());
  graph.input.sites[creation.site.value]=creation.creation;reject();graph.input.sites[creation.site.value].reset();
  auto& origin=graph.origins[graph.ops[creation.creation.value].origin.value];
  auto old=origin;origin.pc.value++;reject();origin=old;
  auto& exception=const_cast<ValueExceptionalExit&>(body.SignatureExceptions()[0]);
  auto saved_exit=exception;exception.op=body.SignatureExceptions()[1].op;reject();exception=saved_exit;
  accept();
  auto& tombstone=graph.ops[creation.creation.value];tombstone.normal=LanguageEffect::kAllocation;reject();tombstone.normal=LanguageEffect::kNone;
  accept();Check(!body.CreationAt({static_cast<std::uint32_t>(g.input.sites.size())}));
  auto& environment=const_cast<ValueEnvironments&>(*body.CreationEnvironments());
  ++environment.revision.value;reject();--environment.revision.value;
  auto& allocation=const_cast<OpId&>(body.CreationAllocations()[0]);const auto original_allocation=allocation;
  allocation=body.ParameterCommits()[0].store;reject();allocation=original_allocation;accept();
  auto mismatched=g;mismatched.input.sites[saved.site.value]=body.ParameterCommits()[0].store;
  Input mismatched_input(mismatched,2);
  Check(std::get<DefaultBodyError>(DefaultBody::BuildCellParameter(mismatched,mismatched_input.environments,mismatched_input.cells,mismatched_input.parameters,0))==DefaultBodyError::kOrigin);
  // An initializer with no exceptional completion has no invented signature exit.
  auto normal=Chain(1,true,true,Adverse::kNone,true,true);Input original(normal,1);auto proof=Build(normal,original);
  auto& op=normal.ops[proof.Defaults()[0].Initializer().value];op.exceptional=ExceptionalCompletion::kImpossible;op.before_throw=LanguageEffect::kNone;
  normal.exceptional_exits.clear();Input input(normal,1);
  auto nonthrowing=std::get<DefaultBody>(DefaultBody::BuildCellParameter(normal,input.environments,input.cells,input.parameters,0));
  Check(nonthrowing.SignatureExceptions().empty());
  Check(std::holds_alternative<CellParameterDefaultCost>(nonthrowing.VerifyCellParameterSource({})));
}
void Mutations() {
  auto g=Chain(2);Input in(g,2);auto proof=Build(g,in);std::vector<CellParameterDefault> original(proof.Defaults().begin(),proof.Defaults().end());
  const auto reject=[&](const auto& records){Check(std::holds_alternative<CellParameterDefaultFailure>(VerifyCellParameterDefaults(g,in.environments,in.cells,in.parameters,0,records)));};
  auto d=original;std::swap(d[0].local,std::get<CellParameterCapture>(d[0].source).cell);reject(d);
  d=original;d[0].parameter=1;reject(d);
  d=original;std::swap(d[0],d[1]);reject(d);
  d=original;std::get<CellParameterCapture>(d[0].source).guard=std::get<CellParameterCapture>(d[0].source).read;reject(d);
  d=original;d[0].fallback_store=d[1].fallback_store;reject(d);
  d=original;std::swap(d[0].missing,d[0].provided);reject(d);
  d=original;d[0].destination.allocation=d[0].initial_store;reject(d);
  d=original;d[0].join={0};reject(d);
  auto changed=g;changed.exceptional_exits.erase(changed.exceptional_exits.begin());
  Check(std::holds_alternative<CellParameterDefaultFailure>(VerifyCellParameterDefaults(changed,in.environments,in.cells,in.parameters,0,original)));
  changed=g;changed.exceptional_exits.front().handler=ValueHandler{{},{original.back().join}};
  Check(std::holds_alternative<CellParameterDefaultFailure>(VerifyCellParameterDefaults(changed,in.environments,in.cells,in.parameters,0,original)));
  changed=g;changed.ops[std::get<CellParameterCapture>(original[0].source).guard.value].operation=ValueNop{};
  Check(std::holds_alternative<CellParameterDefaultFailure>(VerifyCellParameterDefaults(changed,in.environments,in.cells,in.parameters,0,original)));
  // Rebuild storage after changing actual input, not just the proposed certificate.
  changed=g;std::get<ValueLexicalStore>(changed.ops[original[0].fallback_store.value].operation).address.slot.value=1;
  Input wrong(changed,2);Check(std::holds_alternative<CellParameterDefaultFailure>(CellParameterDefaultProof::Build(changed,wrong.environments,wrong.cells,wrong.parameters,0)));
  changed=g;changed.ops[original[0].comparison.value].normal=LanguageEffect::kGuard;
  Check(std::holds_alternative<CellParameterDefaultFailure>(VerifyCellParameterDefaults(changed,in.environments,in.cells,in.parameters,0,original)));
}
void Residual() {
  for(auto n:{2U,200U,201U,400U,800U})for(bool split:{false,true}) {
    auto g=Chain(n,true,split,Adverse::kNone,split);Input in(g,n);
    auto result=DefaultBody::BuildCellParameter(g,in.environments,in.cells,in.parameters,0);
    Check(std::holds_alternative<DefaultBody>(result));
    const auto& body=std::get<DefaultBody>(result);Check(body.CellParameters()!=nullptr);
    Check(body.SignatureCaptures().size()==n);Check(body.SignatureExceptions().size()==n);
    Check(body.ParameterCommits().size()==n);
    Check(std::holds_alternative<CellParameterDefaultCost>(body.VerifyCellParameterSource({})));
    auto exact=DefaultBody::BuildCellParameter(g,in.environments,in.cells,in.parameters,0,{body.AllocatedBytes(),body.Work()});
    Check(std::holds_alternative<DefaultBody>(exact));
    auto bytes=DefaultBody::BuildCellParameter(g,in.environments,in.cells,in.parameters,0,{body.AllocatedBytes()-1,body.Work()});
    Check(std::get<DefaultBodyError>(bytes)==DefaultBodyError::kResourceLimit);
    auto work=DefaultBody::BuildCellParameter(g,in.environments,in.cells,in.parameters,0,{body.AllocatedBytes(),body.Work()-1});
    Check(std::get<DefaultBodyError>(work)==DefaultBodyError::kWorkLimit);
    for(const auto& d:body.CellParameters()->Defaults()) {
      Check(body.Graph().ops[d.initial_store.value].life==ValueLife::kLive);
      Check(body.Graph().ops[std::get<CellParameterCapture>(d.source).read.value].life==ValueLife::kRemoved);
      Check(body.Graph().ops[std::get<CellParameterCapture>(d.source).guard.value].life==ValueLife::kRemoved);
    }
    Check(body.Graph().exceptional_exits.empty());
    Check(std::holds_alternative<ValueFlowProof>(VerifyValueFlow(body.Graph())));
  }
}
void Signature(unsigned count=2) {
  auto g=Chain(count,false,false);Input in(g,count);
  auto body=std::get<DefaultBody>(DefaultBody::BuildCellParameter(g,in.environments,in.cells,in.parameters,0));
  std::vector<IncomingCell> entries;for(const auto& c:body.SignatureCaptures())entries.push_back(c.storage);
  auto planned=BuildEvaluationPlan(body.Graph(),{},IncomingCells::kConditional,{},{},{},{},ClosureWrites::kLanguage,{},{},entries);
  if(const auto* e=std::get_if<EvaluationFailure>(&planned)){std::cerr<<"evaluation "<<static_cast<unsigned>(e->kind)<<" op "<<(e->evaluation.location.operation?e->evaluation.location.operation->value:9999)<<" cause ";std::visit([](const auto& c){if constexpr(std::is_enum_v<std::decay_t<decltype(c)>>)std::cerr<<static_cast<unsigned>(c);},e->evaluation.plan_cause);std::cerr<<'\n';}
  Check(std::holds_alternative<EvaluationPlan>(planned));auto evaluation=std::get<EvaluationPlan>(std::move(planned));
  auto controlled=BuildControlPlan(body.Graph());Check(std::holds_alternative<ControlPlan>(controlled));auto control=std::get<ControlPlan>(std::move(controlled));
  FunctionSyntax syntax{{},{1},{1},CallableKind::kFunction,Strictness::kStrict,
      {{NameId{0},NameEvidence::kDebugRange},{NameId{1},NameEvidence::kDebugRange}},{u"a",u"b",u"outer"},{}};
  syntax.parameters.clear();syntax.names.clear();
  for(unsigned i=0;i<count;++i){syntax.parameters.push_back({NameId{i},NameEvidence::kDebugRange});const auto name=std::to_string(i);std::u16string text=u"p";for(char c:name)text.push_back(c);syntax.names.push_back(text);}
  syntax.names.push_back(u"outer");
  const auto cell=FindCell(evaluation.cells->cells,entries[0]);Check(cell.has_value());
  syntax.captures.push_back({*cell,{{0},{0}},NameId{count}});
  std::vector<ExpressionConstant> constants(body.Graph().ops.size());
  auto built=BuildFunctionTree(body.Graph(),control,evaluation,std::move(syntax),{constants,count+1});
  Check(std::holds_alternative<ConstructedFunction>(built));auto tree=std::get<ConstructedFunction>(std::move(built)).tree;
  DefaultSignatureContext context{control,evaluation};
  auto verified=BuildDefaultSignature(body,tree,{},&context);
  if(const auto* e=std::get_if<DefaultSignatureError>(&verified))std::cerr<<"signature "<<static_cast<unsigned>(*e)<<'\n';
  Check(std::holds_alternative<DefaultSignatureProof>(verified));
  Check(std::holds_alternative<DefaultSignatureProof>(VerifyDefaultSignature(body,tree,{},&context)));
  auto wrong=tree;wrong.expressions[wrong.parameters[0].initializer->value].expression=SymbolExpr{wrong.parameters[0].symbol};
  Check(std::holds_alternative<DefaultSignatureError>(VerifyDefaultSignature(body,wrong,{},&context)));
  wrong=tree;std::swap(wrong.parameters[0].initializer,wrong.parameters[1].initializer);
  Check(std::holds_alternative<DefaultSignatureError>(VerifyDefaultSignature(body,wrong,{},&context)));
  wrong=tree;wrong.names[wrong.symbols[wrong.parameters[0].symbol.value].name.value]=u"outer";
  Check(std::holds_alternative<DefaultSignatureError>(VerifyDefaultSignature(body,wrong,{},&context)));
  wrong=tree;wrong.signature.pop_back();
  Check(std::holds_alternative<DefaultSignatureError>(VerifyDefaultSignature(body,wrong,{},&context)));
  auto semantics=VerifyTreeSemantics(body.Graph(),control,evaluation,tree,{constants,count+1});
  Check(std::holds_alternative<TreeSemantics>(semantics));auto flow=std::move(std::get<TreeSemantics>(semantics).flow);
  Check(std::holds_alternative<DefaultSignatureProof>(RetainParameterDefaults(body,tree,flow,context,{})));
  std::vector<std::optional<SymbolId>> aliases(tree.symbols.size());
  std::vector<std::optional<PrimitiveId>> literals(tree.symbols.size());
  std::vector<std::optional<ExprId>> replacements(tree.expressions.size());
  std::vector<std::uint8_t> omitted(tree.statements.size()),normal(tree.expressions.size());
  std::vector<ExpressionEvaluation> evaluations(tree.expressions.size(),ExpressionEvaluation::kRequired);
  LegacyFlowProjection projection{aliases,literals,replacements,omitted,evaluations,normal};projection.original=flow.original.get();
  auto recovered=BuildRecoveryFlow(tree,projection);
  if(const auto* e=std::get_if<TreeStructureError>(&recovered))std::cerr<<"recovery "<<static_cast<unsigned>(*e)<<'\n';
  Check(std::holds_alternative<RecoveryFlow>(recovered));
  auto& recovery=std::get<RecoveryFlow>(recovered);Check(recovery.parameter_defaults.size()==count);
  const auto exact=BuildRecoveryFlow(tree,projection,{recovery.allocated_bytes,recovery.work});Check(std::holds_alternative<RecoveryFlow>(exact));
  Check(std::get<TreeStructureError>(BuildRecoveryFlow(tree,projection,{recovery.allocated_bytes-1,recovery.work}))==TreeStructureError::kResourceLimit);
  Check(std::get<TreeStructureError>(BuildRecoveryFlow(tree,projection,{recovery.allocated_bytes,recovery.work-1}))==TreeStructureError::kWorkLimit);
  const auto rejected=[&](const RecoveryFlow& mutated){try{TreeCheckBudget b({});VerifyParameterDefaultFlow(tree,mutated,b);return false;}catch(TreeStructureError){return true;}};
  auto mutation=recovery;mutation.parameter_defaults[0].missing=mutation.parameter_defaults[0].provided;Check(rejected(mutation));
  mutation=recovery;mutation.parameter_defaults[0].caller_exception=mutation.entry;Check(rejected(mutation));
  mutation=recovery;mutation.parameter_defaults[0].initialized=mutation.parameter_defaults[0].missing;Check(rejected(mutation));
  mutation=recovery;mutation.parameter_defaults.push_back(mutation.parameter_defaults[0]);Check(rejected(mutation));
  mutation=recovery;const auto decision=mutation.parameter_defaults[0].decision;
  mutation.edges[*mutation.events[decision.value].outgoing].to=mutation.parameter_defaults[0].missing;Check(rejected(mutation));
  mutation=recovery;const auto action=*mutation.actions[mutation.parameter_defaults[0].initializer.value];
  for(auto& edge:mutation.edges)if(edge.from==action.before&&edge.completion==FlowCompletion::kThrow)edge.to=mutation.entry;
  Check(rejected(mutation));
  mutation=recovery;const auto provided=mutation.parameter_defaults[0].provided;
  mutation.edges[*mutation.events[provided.value].outgoing].to=mutation.terminal;Check(rejected(mutation));
  mutation=recovery;auto extra=mutation.edges[*mutation.events[provided.value].outgoing];extra.outgoing=mutation.events[provided.value].outgoing;
  mutation.events[provided.value].outgoing=mutation.edges.size();mutation.edges.push_back(extra);Check(rejected(mutation));
  // Mutation of the residual commit must not be accepted by the independent
  // source/residual verifier, even though its original certificate is sealed.
  auto& graph=const_cast<ValueProgram&>(body.Graph());const auto commit=body.ParameterCommits()[0];
  const auto use=graph.ops[commit.store.value].first_use;const auto saved=graph.uses[use.value].operand;
  graph.uses[use.value].operand=body.ParameterCommits()[1].initialized_entry;
  Check(std::holds_alternative<CellParameterDefaultFailure>(body.VerifyCellParameterSource({})));
  graph.uses[use.value].operand=saved;
  auto exceptions=body.SignatureExceptions();auto& exit=const_cast<ValueExceptionalExit&>(exceptions[0]);exit.handler=ValueHandler{{},{0}};
  Check(std::holds_alternative<CellParameterDefaultFailure>(body.VerifyCellParameterSource({})));
}
enum class DefaultCapture { kNone, kOuter, kBodyLocal };
void FunctionSignature(unsigned count, bool mixed, DefaultCapture captured, bool creation_throws = true,
                       bool copies = true, bool split = true) {
  auto g = Chain(count, copies, split, Adverse::kNone, true, true, mixed);
  if (!creation_throws) {
    for (auto& op : g.ops) if (std::holds_alternative<ValueFunctionCreation>(op.operation)) {
      op.exceptional = ExceptionalCompletion::kImpossible; op.before_throw = LanguageEffect::kNone;
    }
    std::erase_if(g.exceptional_exits, [&](const auto& exit) {
      return std::holds_alternative<ValueFunctionCreation>(g.ops[exit.op.value].operation);
    });
  }
  Input input(g, count);
  const auto body = std::get<DefaultBody>(DefaultBody::BuildCellParameter(
      g, input.environments, input.cells, input.parameters, 0));
  std::vector<IncomingCell> entries;
  for (const auto& capture : body.SignatureCaptures()) entries.push_back(capture.storage);
  std::vector<CellStorage> demands;
  if (captured == DefaultCapture::kOuter) demands.push_back(IncomingCell{{0}, {0}});
  auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(body.Graph(), {},
      IncomingCells::kConditional, {}, {}, {}, {}, ClosureWrites::kLanguage, {}, {}, entries,
      nullptr, {}, {}, nullptr, {}, {}, demands));
  auto control = std::get<ControlPlan>(BuildControlPlan(body.Graph()));
  FunctionSyntax syntax{{}, {1}, {1}, CallableKind::kFunction, Strictness::kStrict};
  for (unsigned i = 0; i < count; ++i) {
    syntax.parameters.push_back({NameId{i}, NameEvidence::kDebugRange});
    std::u16string name = u"p"; for (char c : std::to_string(i)) name.push_back(c);
    syntax.names.push_back(name);
  }
  if (!entries.empty() || !demands.empty()) {
    const auto cell = FindCell(evaluation.cells->cells, IncomingCell{{0}, {0}}); Check(cell.has_value());
    syntax.captures.push_back({*cell, {{0}, {0}}, NameId{count}});
    syntax.names.push_back(u"outer");
  }
  const auto name_count = static_cast<std::uint32_t>(syntax.names.size());
  std::vector<ExpressionConstant> constants(body.Graph().ops.size());
  auto built = BuildFunctionTree(body.Graph(), control, evaluation, std::move(syntax), {constants, name_count});
  Check(std::holds_alternative<ConstructedFunction>(built));
  auto tree = std::get<ConstructedFunction>(std::move(built)).tree;
  std::vector<FunctionBinding> bindings;
  for (const auto& creation : body.SignatureCreations()) {
    FunctionBinding binding{creation.creation, {creation.parameter + 2}};
    if (captured != DefaultCapture::kNone) {
      const CellStorage storage = captured == DefaultCapture::kOuter ? CellStorage{IncomingCell{{0}, {0}}} : CellStorage{AllocatedCell{{0}, {0}}};
      const auto cell = FindCell(evaluation.cells->cells, storage); Check(cell.has_value());
      binding.captures.push_back(*cell);
    }
    bindings.push_back(std::move(binding));
  }
  std::sort(bindings.begin(), bindings.end(), [](const auto& a, const auto& b) { return a.Key() < b.Key(); });
  const auto partition = std::get<DefaultFunctions>(PartitionDefaultFunctions(body, bindings));
  DefaultSignatureContext context{control, evaluation, nullptr, nullptr, partition.signature};
  const auto residual_tree = tree;
  const auto signature = BuildDefaultSignature(body, tree, {}, &context);
  if (captured == DefaultCapture::kBodyLocal) {
    Check(std::get<DefaultSignatureError>(signature) == DefaultSignatureError::kStructure);
    const auto original_cell = FindCell(input.cells, AllocatedCell{{0}, {0}});
    Check(original_cell.has_value());
    for (auto& binding : bindings) binding.captures = {*original_cell};
    const DefaultCaptureBindings body_bindings{input.cells, bindings};
    const auto retained = Input::Take(DefaultBody::BuildCellParameter(
        g, input.environments, input.cells, input.parameters, 0, {}, &body_bindings));
    Check(retained.SignatureCreations().empty() && retained.Signature().Operations().empty());
    const auto kept = Input::Take(PartitionDefaultFunctions(retained, bindings));
    Check(kept.body.size() == bindings.size() && kept.signature.empty());
    Check(retained.Graph().exceptional_exits.size() == g.exceptional_exits.size());
    for (const auto& binding : bindings) {
      Check(retained.Graph().ops[binding.creation.value].life == ValueLife::kLive);
      Check(retained.Graph().ops[binding.creation.value].block == g.ops[binding.creation.value].block);
    }
    return;
  }
  if (const auto* error = std::get_if<DefaultSignatureError>(&signature)) std::cerr << "function signature " << static_cast<unsigned>(*error) << '\n';
  Check(std::holds_alternative<DefaultSignatureProof>(signature));
  Check(std::holds_alternative<DefaultSignatureProof>(VerifyDefaultSignature(body, tree, {}, &context)));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, count + 3, abc::DecodeCallFlags({})));
  const auto abi = BuildFunctionAbi(body.Graph(), tree, frame, 0);
  Check(std::holds_alternative<ConstructedAbi>(abi));
  Check(std::get<ConstructedAbi>(abi).abi.length == 0);
  Check(std::get<FunctionAbiError>(BuildFunctionAbi(body.Graph(), tree, frame, 1)) == FunctionAbiError::kLength);
  const auto& first = partition.signature.front();
  const auto expression = *tree.parameters[first.parameter.value].initializer;
  const auto& function = std::get<FunctionExpr>(tree.expressions[expression.value].expression);
  Check(function.child == first.binding.child && function.captures.count == first.binding.captures.size());
  auto wrong = tree; ++std::get<FunctionExpr>(wrong.expressions[expression.value].expression).child.value;
  Check(std::holds_alternative<DefaultSignatureError>(VerifyDefaultSignature(body, wrong, {}, &context)));
  wrong = tree; wrong.expressions[expression.value].expression = TreeLiteral{UndefinedLiteral{}};
  Check(std::holds_alternative<DefaultSignatureError>(VerifyDefaultSignature(body, wrong, {}, &context)));
  auto incorrect = partition.signature; ++incorrect[0].binding.creation.value;
  auto wrong_context = context; wrong_context.functions = incorrect;
  Check(std::holds_alternative<DefaultSignatureError>(VerifyDefaultSignature(body, tree, {}, &wrong_context)));
  incorrect = partition.signature; incorrect[0].parameter = {count};
  wrong_context.functions = incorrect;
  Check(std::holds_alternative<DefaultSignatureError>(VerifyDefaultSignature(body, tree, {}, &wrong_context)));
  auto missing = context; missing.functions = {};
  Check(std::holds_alternative<DefaultSignatureError>(VerifyDefaultSignature(body, tree, {}, &missing)));
  auto duplicate = partition.signature; duplicate.push_back(duplicate.front());
  auto extra = context; extra.functions = duplicate;
  Check(std::holds_alternative<DefaultSignatureError>(VerifyDefaultSignature(body, tree, {}, &extra)));
  if (captured == DefaultCapture::kOuter) {
    if (const auto original_cell = FindCell(input.cells, IncomingCell{{0}, {0}})) {
      auto original = bindings;
      for (auto& binding : original) binding.captures = {*original_cell};
      const DefaultCaptureBindings body_bindings{input.cells, original};
      const auto projected = Input::Take(DefaultBody::BuildCellParameter(
          g, input.environments, input.cells, input.parameters, 0, {}, &body_bindings));
      Check(projected.SignatureCreations().size() == body.SignatureCreations().size());
    }
    incorrect = partition.signature;
    const auto local = FindCell(evaluation.cells->cells, AllocatedCell{{0}, {0}}); Check(local.has_value());
    incorrect[0].binding.captures[0] = *local; wrong_context.functions = incorrect;
    Check(std::holds_alternative<DefaultSignatureError>(VerifyDefaultSignature(body, tree, {}, &wrong_context)));
    wrong = tree; wrong.closure_captures[function.captures.first] = tree.parameters[0].symbol;
    Check(std::holds_alternative<DefaultSignatureError>(VerifyDefaultSignature(body, wrong, {}, &context)));
  }
  auto semantics = VerifyTreeSemantics(body.Graph(), control, evaluation, tree, {constants, name_count});
  Check(std::holds_alternative<TreeSemantics>(semantics));
  auto flow = std::move(std::get<TreeSemantics>(semantics).flow);
  Check(std::holds_alternative<DefaultSignatureProof>(RetainParameterDefaults(body, tree, flow, context, {})));
  for (const auto& binding : partition.signature) {
    std::uint64_t examined = 0;
    const auto located = FunctionCreationExpression({tree, flow}, binding.binding.creation, &examined);
    Check(located == tree.parameters[binding.parameter.value].initializer);
    Check(examined <= 2 + std::bit_width(partition.signature.size()));
    CaptureCells cells{}; cells.identity = tree.identity; cells.parent = tree.method;
    cells.parent_revision = tree.value_revision; cells.parent_cfg = tree.cfg_revision;
    cells.creation = binding.binding.creation;
    for (std::size_t i = 0; i < binding.binding.captures.size(); ++i)
      cells.targets.push_back({CellId{static_cast<std::uint32_t>(i)}, ParentCell{binding.binding.captures[i]}});
    const auto aliases = BindCaptureAliases(cells, {tree, flow}, binding.binding.child);
    Check(std::holds_alternative<CaptureAliases>(aliases));
    Check(std::get<CaptureAliases>(aliases).aliases.size() == binding.binding.captures.size());
  }
  auto duplicated_flow = flow; duplicated_flow.expressions[first.binding.creation.value] = expression;
  std::uint64_t examined = 0;
  Check(!FunctionCreationExpression({tree, duplicated_flow}, first.binding.creation, &examined));
  auto wrong_signature = tree; wrong_signature.parameters[first.parameter.value].initializer.reset();
  Check(!FunctionCreationExpression({wrong_signature, flow}, first.binding.creation, &examined));
  const auto invalid_index = [&](const OriginalParameterDefaults& defaults) {
    try { TreeCheckBudget budget({}); VerifyParameterDefaultInput(tree, defaults, budget); }
    catch (TreeStructureError) { return true; } return false;
  };
  auto defaults = *flow.original->parameter_defaults;
  defaults.creation_entries.pop_back(); Check(invalid_index(defaults));
  defaults = *flow.original->parameter_defaults;
  defaults.creation_entries.front() = defaults.entries.size(); Check(invalid_index(defaults));
  if (defaults.creation_entries.size() > 1) {
    defaults = *flow.original->parameter_defaults;
    defaults.creation_entries[1] = defaults.creation_entries[0]; Check(invalid_index(defaults));
    defaults = *flow.original->parameter_defaults;
    std::swap(defaults.creation_entries.front(), defaults.creation_entries.back()); Check(invalid_index(defaults));
  }
  std::vector<std::optional<SymbolId>> aliases(tree.symbols.size());
  std::vector<std::optional<PrimitiveId>> literals(tree.symbols.size());
  std::vector<std::optional<ExprId>> replacements(tree.expressions.size());
  std::vector<std::uint8_t> omitted(tree.statements.size()), normal(tree.expressions.size());
  std::vector<ExpressionEvaluation> evaluations(tree.expressions.size(), ExpressionEvaluation::kRequired);
  LegacyFlowProjection projection{aliases, literals, replacements, omitted, evaluations, normal};
  projection.original = flow.original.get();
  auto recovered = BuildRecoveryFlow(tree, projection);
  if (const auto* error = std::get_if<TreeStructureError>(&recovered)) std::cerr << "function recovery " << static_cast<unsigned>(*error) << '\n';
  Check(std::holds_alternative<RecoveryFlow>(recovered));
  const auto& recovery = std::get<RecoveryFlow>(recovered);
  Check(recovery.parameter_defaults.size() == count);
  const auto action = *recovery.actions[expression.value];
  Check(recovery.events[action.before.value].kind == FlowEventKind::kEvaluation);
  Check(recovery.events[action.before.value].effects->normal == LanguageEffect::kAllocation);
  Check(recovery.events[action.before.value].effects->exceptional == ExceptionalCompletion::kImpossible);
  const auto rejected = [&](const RecoveryFlow& changed) {
    try { TreeCheckBudget budget({}); VerifyParameterDefaultFlow(tree, changed, budget); }
    catch (TreeStructureError) { return true; } return false;
  };
  auto incomplete_elsewhere = recovery; incomplete_elsewhere.unit_captures_complete = false;
  Check(!rejected(incomplete_elsewhere));
  auto mutation = recovery; mutation.events[action.before.value].effects->normal = LanguageEffect::kNone;
  Check(rejected(mutation));
  mutation = recovery; mutation.events[action.before.value].read = tree.parameters[0].symbol;
  Check(rejected(mutation));
  mutation = recovery; mutation.actions[expression.value]->normal = recovery.parameter_defaults[first.parameter.value].provided;
  Check(rejected(mutation));
  mutation = recovery; mutation.events[action.before.value].effects->exceptional = ExceptionalCompletion::kMayThrow;
  Check(rejected(mutation));
  if (captured == DefaultCapture::kOuter) {
    mutation = recovery; Check(!mutation.unit_captures.empty()); mutation.unit_captures.pop_back();
    Check(rejected(mutation));
    mutation = recovery; mutation.unit_captures[0].binding = tree.parameters[0].symbol;
    Check(rejected(mutation));
  }
  auto wrong_input = tree; ++std::get<FunctionExpr>(wrong_input.expressions[expression.value].expression).child.value;
  bool invalid = false;
  try { TreeCheckBudget budget({}); VerifyParameterDefaultInput(wrong_input, *flow.original->parameter_defaults, budget); }
  catch (TreeStructureError) { invalid = true; }
  Check(invalid);
  SemanticBudget recovery_budget; recovery_budget.work = recovery.work;
  Check(std::holds_alternative<RecoveryFlow>(BuildRecoveryFlow(tree, projection, recovery_budget)));
  --recovery_budget.work;
  Check(std::get<TreeStructureError>(BuildRecoveryFlow(tree, projection, recovery_budget)) == TreeStructureError::kWorkLimit);
  auto exact_tree = residual_tree;
  SemanticBudget exact; exact.work = std::get<DefaultSignatureProof>(signature).work;
  Check(std::holds_alternative<DefaultSignatureProof>(BuildDefaultSignature(body, exact_tree, exact, &context)));
  exact_tree = residual_tree; --exact.work;
  Check(std::get<DefaultSignatureError>(BuildDefaultSignature(body, exact_tree, exact, &context)) == DefaultSignatureError::kWorkLimit);
  const auto verified = std::get<DefaultSignatureProof>(VerifyDefaultSignature(body, tree, {}, &context));
  exact = {}; exact.work = verified.work;
  Check(std::holds_alternative<DefaultSignatureProof>(VerifyDefaultSignature(body, tree, exact, &context)));
  --exact.work;
  Check(std::get<DefaultSignatureError>(VerifyDefaultSignature(body, tree, exact, &context)) == DefaultSignatureError::kWorkLimit);
  exact = {}; exact.bytes = 0; exact_tree = residual_tree;
  Check(std::get<DefaultSignatureError>(BuildDefaultSignature(body, exact_tree, exact, &context)) == DefaultSignatureError::kResourceLimit);
  Check(std::get<DefaultSignatureError>(VerifyDefaultSignature(body, tree, exact, &context)) == DefaultSignatureError::kResourceLimit);
}
void Json() {
  auto g=Chain(1);Input in(g,1);
  const auto diagnosis=DiagnoseCellParameterDefaults(g,in.environments,in.cells,in.parameters,0,{777},{});
  Check(diagnosis.verified);
  Check(diagnosis.guard.pc && diagnosis.guard.working_pc && diagnosis.guard.pc->value==diagnosis.guard.working_pc->value+100);
  static_assert(std::is_trivially_copyable_v<CellParameterDefaultFailure>);
  static_assert(std::is_trivially_copyable_v<CellParameterDefaultDiagnostic>);
  const auto encoded=CellParameterDefaultJson(diagnosis);
  const auto decoded=ParseCellParameterDefault(nlohmann::json::parse(encoded.dump()));
  Check(decoded&&CellParameterDefaultJson(*decoded)==encoded);
  auto malformed=encoded;malformed["guard"]["pc"]=-1;Check(!ParseCellParameterDefault(malformed));
  malformed=encoded;malformed["outer"]["slot"]=UINT32_MAX;Check(!ParseCellParameterDefault(malformed));

  for(unsigned reason=0;reason<=static_cast<unsigned>(CellParameterDefaultError::kWorkLimit);++reason) {
    CellParameterDefaultDiagnostic d;d.evidence.kind=static_cast<CellParameterDefaultError>(reason);d.evidence.parameter=0;
    d.evidence.location.pc=abc::CodeOffset{0};d.evidence.location.working_pc=abc::CodeOffset{12};d.evidence.location.method=abc::EntityOffset{44};
    FamilyTreeFailure f{{0},FunctionAbiError::kLength};f.cell_parameter_default=d;
    const auto route=FamilyRouteFailure(FamilyPrepareFailure{f});Check(route.cell_parameter_default.has_value());Check(route.failure_class==RouteFailureClass::kUnproved);
    MethodRouteReceipt receipt;
    receipt.identity.file_size=4096;receipt.identity.file_hash.bytes[0]=1;
    receipt.identity.abc_version={{12,0,6,0}};receipt.identity.profile=abc::ProfileId::kDynamic1206;
    receipt.method=abc::EntityOffset{777};receipt.record=abc::EntityOffset{111};receipt.route=SourceRoute::kValueTree;
    receipt.stage=SourceStage::kValuesVerified;receipt.work_revision=0;receipt.coverage=Coverage::kUnsupported;receipt.failure=route;
    const auto serialized=SerializeRouteReceipt(receipt);Check(std::holds_alternative<std::string>(serialized));
    const auto read=ParseRouteReceipt(std::get<std::string>(serialized));Check(std::holds_alternative<MethodRouteReceipt>(read));
    Check(std::get<MethodRouteReceipt>(read).failure->cell_parameter_default.has_value());
    Check(CellParameterDefaultJson(*std::get<MethodRouteReceipt>(read).failure->cell_parameter_default)==CellParameterDefaultJson(d));
    Check(route.causes.entries[0].domain==FailureDomain<FunctionAbiError>());
    auto json=CellParameterDefaultJson(*route.cell_parameter_default);auto parsed=ParseCellParameterDefault(nlohmann::json::parse(json.dump()));Check(parsed.has_value());Check(CellParameterDefaultJson(*parsed)==json);
    nlohmann::json a,b;tools::DescribeRecordFailure(RouteRefusal{route},a);RecordProgramFailure rf{RecordProgramError::kFunction,{}};rf.cell_parameter_default=d;tools::DescribeRecordFailure(rf,b);
    Check(a["source_failure"]["cell_parameter_default"]==b["source_cell_parameter_default"]);
    for(const auto kind:{FamilyTreeError::kResourceLimit,FamilyTreeError::kWorkLimit}) {
      f.cause=kind;const auto classified=FamilyRouteFailure(FamilyPrepareFailure{f});
      Check(classified.failure_class==(kind==FamilyTreeError::kResourceLimit?RouteFailureClass::kMemoryLimit:RouteFailureClass::kWorkLimit));
    }
    d.evidence.location.pc.reset();d.evidence.location.working_pc.reset();Check(!CellParameterDefaultJson(d)["location"].contains("pc"));
  }
}
}
int main(){
  for (auto n : {2U, 200U, 201U, 400U, 800U}) FunctionSignature(n, false, DefaultCapture::kNone);
  FunctionSignature(2, true, DefaultCapture::kNone);
  FunctionSignature(2, true, DefaultCapture::kOuter);
  FunctionSignature(2, false, DefaultCapture::kOuter);
  FunctionSignature(2, true, DefaultCapture::kOuter, false);
  for (const bool copies : {false, true}) for (const bool split : {false, true})
    FunctionSignature(2, false, DefaultCapture::kBodyLocal, true, copies, split);
  for (auto n : {200U, 201U, 400U}) FunctionSignature(n, false, DefaultCapture::kBodyLocal);
  AggregateDefaults();
  LiteralDefaults();
  RetainedLocalInitializers();
  RetainedHoistedFunction();
  RetainedMemberDefault();
static_assert(!std::is_default_constructible_v<CellParameterDefaultProof>);Scale();Variants();FunctionDefaults();CreationResidualMutations();Mutations();Residual();Signature();for(unsigned n:{200U,201U,400U,800U})Signature(n);Json();}
