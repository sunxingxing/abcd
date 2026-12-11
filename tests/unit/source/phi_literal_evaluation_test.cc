// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/evaluation_plan.h"
#include "../../../src/source/evaluation_sequence.h"
#include "../../../src/source/call_plan.h"
#include "../../../src/source/selection_arm_coverage.h"
#include "../../../src/source/reference_arguments.h"
#include "../../../src/source/construction_dependencies.h"
#include "../../../src/source/selection_dependencies.h"
#include "../../../src/source/logical_evaluation.h"
#include "../../../src/source/module_evaluation.h"
#include "../../../src/source/tree_checks.h"
#include "analysis/ssa_fixture.h"
#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_simplify.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
constexpr SemanticBudget kBudget{256ULL*1024*1024,100'000'000};
enum class Barrier { kNone, kLoopBeforeAllocation, kBeforeAllocation, kBeforeField, kBeforeExit, kObserveAfterField };
ValueProgram Graph(unsigned count=1,bool copies=false,bool split=false,unsigned shift=0,
    Barrier barrier=Barrier::kNone,bool retained=false,bool optional_field=false,bool optional_condition=false) {
  std::vector<std::uint8_t> bytes;
  const auto reg=[&](unsigned n){return static_cast<std::uint8_t>(n+shift);};
  const auto emit=[&](abc::Opcode op){const auto n=static_cast<unsigned>(op);bytes.push_back(n);if(n>UINT8_MAX)bytes.push_back(n>>8);};
  const auto load=[&](unsigned n){emit(abc::Opcode::kLDA_V8);bytes.push_back(reg(n));};
  const auto save=[&](unsigned n){emit(abc::Opcode::kSTA_V8);bytes.push_back(reg(n));};
  const auto branch=[&](abc::Opcode op){const auto at=bytes.size();emit(op);bytes.insert(bytes.end(),{0,0});return at;};
  const auto bind=[&](std::size_t at){const auto distance=bytes.size()-at;test::Check(distance<INT16_MAX);bytes[at+1]=distance;bytes[at+2]=distance>>8;};
  const auto corridor=[&]{if(split){emit(abc::Opcode::kJMP_IMM8);bytes.push_back(2);}};
  const auto optional_read=[&](unsigned input,unsigned output) {
    load(input);save(output);
    emit(abc::Opcode::kLDNULL);emit(abc::Opcode::kSTRICTEQ_IMM8_V8);bytes.insert(bytes.end(),{0,reg(output)});
    const auto nil=branch(abc::Opcode::kJNEZ_IMM16);
    corridor();emit(abc::Opcode::kLDUNDEFINED);emit(abc::Opcode::kSTRICTEQ_IMM8_V8);bytes.insert(bytes.end(),{0,reg(output)});
    const auto undefined=branch(abc::Opcode::kJNEZ_IMM16);
    load(output);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,1,0});
    const auto end=branch(abc::Opcode::kJMP_IMM16);
    bind(nil);bind(undefined);emit(abc::Opcode::kLDUNDEFINED);bind(end);save(output);
  };
  for(unsigned i=0;i<count;++i) {
    load(4);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,0,0});save(0);
    if(retained){load(5);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,1,0});save(2);}
    if(optional_condition)optional_read(6,3);else load(6);emit(abc::Opcode::kISTRUE);
    if(barrier==Barrier::kLoopBeforeAllocation)save(3);
    const auto skip=branch(abc::Opcode::kJEQZ_IMM16);
    if(barrier==Barrier::kLoopBeforeAllocation) {
      const auto head=bytes.size();load(3);const auto done=branch(abc::Opcode::kJEQZ_IMM16);
      const auto back=branch(abc::Opcode::kJMP_IMM16);
      const auto distance=static_cast<std::int16_t>(static_cast<std::ptrdiff_t>(head)-static_cast<std::ptrdiff_t>(back));
      bytes[back+1]=static_cast<std::uint16_t>(distance);bytes[back+2]=static_cast<std::uint16_t>(distance)>>8;bind(done);
    }
    corridor();if(barrier==Barrier::kBeforeAllocation)emit(abc::Opcode::kDEBUGGER);
    emit(abc::Opcode::kCREATEOBJECTWITHBUFFER_IMM8_ID16);bytes.insert(bytes.end(),{0,0,0});save(1);
    if(!retained){if(optional_field)optional_read(5,2);else{load(5);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,1,0});save(2);}}
    if(copies){emit(abc::Opcode::kMOV_V8_V8);bytes.insert(bytes.end(),{reg(3),reg(2)});load(3);}
    emit(abc::Opcode::kLDNULL);emit(abc::Opcode::kSTRICTEQ_IMM8_V8);bytes.insert(bytes.end(),{0,reg(2)});
    const auto nil=branch(abc::Opcode::kJNEZ_IMM16);
    emit(abc::Opcode::kLDUNDEFINED);emit(abc::Opcode::kSTRICTEQ_IMM8_V8);bytes.insert(bytes.end(),{0,reg(2)});
    const auto undefined=branch(abc::Opcode::kJNEZ_IMM16);
    load(2);const auto join=branch(abc::Opcode::kJMP_IMM16);
    bind(nil);bind(undefined);emit(abc::Opcode::kLDAI_IMM32);bytes.insert(bytes.end(),{0,0,0,0});
    bind(join);save(2);corridor();load(2);
    if(barrier==Barrier::kBeforeField)emit(abc::Opcode::kDEBUGGER);
    emit(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8);bytes.insert(bytes.end(),{0,1,0,reg(1)});
    corridor();
    if(barrier==Barrier::kBeforeExit)emit(abc::Opcode::kDEBUGGER);
    if(barrier==Barrier::kObserveAfterField) {
      load(1);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,1,0});
    }
    load(1);if(copies){save(3);load(3);}const auto exit=branch(abc::Opcode::kJMP_IMM16);
    bind(skip);emit(abc::Opcode::kLDUNDEFINED);bind(exit);save(2);
    load(0);emit(abc::Opcode::kCALLTHIS1_IMM8_V8_V8);bytes.insert(bytes.end(),{0,reg(4),reg(2)});
  }
  emit(abc::Opcode::kRETURN);
  const auto body=test::Body(bytes);
  const auto semantic=std::get<SemanticMethod>(BuildSemanticMethod(body,abc::ProfileId::kDynamic1206,shift+7));
  const auto proof=VerifySemanticSource(body,semantic,shift+7,shift+4,{},CapturedValues::kReject,
      {},ClosureWrites::kUnknown,{},CallResultValues::kLanguage);
  test::Check(std::holds_alternative<SemanticProof>(proof));
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(shift+4,3,{false,false,false,false}));
  auto imported=ImportNormalValues(body,semantic,std::get<SemanticProof>(proof),frame);
  test::Check(std::holds_alternative<ValueProgram>(imported));
  auto graph=std::get<ValueProgram>(std::move(imported));
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph,graph.revision)));
  return graph;
}
EvaluationPlan Plan(const ValueProgram& graph,unsigned expected) {
  auto result=BuildEvaluationPlan(graph,kBudget);
  if(const auto* error=std::get_if<EvaluationFailure>(&result))
    std::cerr<<"evaluation "<<unsigned(error->kind)<<" obligation "<<unsigned(error->evaluation.obligation)<<'\n';
  test::Check(std::holds_alternative<EvaluationPlan>(result));
  auto plan=std::get<EvaluationPlan>(std::move(result));
  unsigned found=0;
  for(std::size_t i=0;i<plan.logical_objects.size();++i)if(plan.logical_objects[i]) {
    ++found;const auto& placement=plan.operations[i];
    test::Check(placement.kind==EvaluationKind::kPhiInput && placement.consumer);
    test::Check(std::holds_alternative<ValueId>(graph.uses[placement.consumer->value].owner));
  }
  if(found!=expected) {
    std::cerr<<"objects "<<found<<" expected "<<expected<<'\n';
    for(std::size_t i=0;i<graph.ops.size();++i)std::cerr<<i<<" block "<<graph.ops[i].block.value<<" op "<<graph.ops[i].operation.index()<<" kind "<<unsigned(plan.operations[i].kind)<<'\n';
  }
  test::Check(found==expected);
  test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph,plan,kBudget)));
  return plan;
}
std::vector<EvaluationUses> ConstructionUseCensus(const ValueProgram& graph,
    const EvaluationPlan& plan, TreeCheckBudget& budget) {
  std::vector<std::uint8_t> allocations(graph.ops.size());
  if (plan.literals) for (const auto& object : plan.literals->objects)
    allocations[object.allocation.value] = object.form == LiteralForm::kExpression;
  const auto modules = std::get<ModuleEvaluationIndex>(IndexModuleEvaluations(graph, plan.modules));
  return IndexEvaluationUses(graph, plan, modules, allocations, EvaluationMemberOwners(plan),
      plan.cells ? &*plan.cells : nullptr, plan.receiver_guards, budget);
}
std::uint64_t Coverage(const ValueProgram& graph,const EvaluationPlan& plan,unsigned expected,std::uint64_t* dependency_work=nullptr) {
  const auto control=std::get<ControlPlan>(BuildControlPlan(graph,kBudget));
  TreeCheckBudget regions_budget(kBudget);
  const auto regions=FindSelectionExpressions(graph,control,plan,regions_budget,nullptr,{},true,ConstructionArmDiscovery::kExisting);
  const auto candidates=FindSelectionExpressions(graph,control,plan,regions_budget,nullptr,{},true,
      ConstructionArmDiscovery::kCandidates);
  unsigned proposals=0;
  for(const auto& region:candidates)if(!region.constructions.empty()) {
    ++proposals;test::Check(region.constructions.size()==1);
    test::Check(!region.arm_prefixes.empty());
    for(const auto branch:region.arm_prefixes) {
      const auto child=std::find_if(candidates.begin(),candidates.end(),[&](const auto& r){return r.branch==branch;});
      test::Check(child!=candidates.end() && child->prefix_parent==region.branch);
    }
  }
  test::Check(proposals>0);
  for(const auto& region:regions)test::Check(region.constructions.empty());
  TreeCheckBudget budget(kBudget);
  const SelectionArmCoverage coverage(graph,plan,candidates,budget);
  TreeCheckBudget dependency_budget(kBudget);
  auto pending=plan;
  for(std::size_t i=0;i<graph.ops.size();++i)pending.operations[i]=BeforeLogicalFusion(graph,plan,i);
  pending.logical_objects.clear();pending.logical_values.clear();
  const std::vector<std::uint8_t> pinned(graph.ops.size());
  const auto use_census = ConstructionUseCensus(graph, pending, regions_budget);
  const ClosedPureOperands closed{use_census, pinned};
  {
    const auto retained=dependency_budget.ActiveBytes();
    ConstructionDependencies dependencies(graph,pending,candidates,closed,dependency_budget);
    for(const auto& region:candidates)if(!region.constructions.empty())test::Check(!dependencies.Ready(region));
    pending=plan;
    for(std::size_t i=0;i<graph.ops.size();++i)dependencies.Refresh(OpId{static_cast<std::uint32_t>(i)});
    for(std::size_t i=0;i<graph.values.size();++i)dependencies.Refresh(ValueId{static_cast<std::uint32_t>(i)});
    unsigned ready=0;
    for(const auto& region:candidates)if(!region.constructions.empty())ready+=dependencies.Ready(region);
    if(ready!=expected)std::cerr<<"ready "<<ready<<" expected "<<expected<<'\n';
    test::Check(ready==expected);
    if(expected) {
      const auto field=std::find_if(pending.operations.begin(),pending.operations.end(),[](const auto& op){return op.kind==EvaluationKind::kInitializer;})-pending.operations.begin();
      test::Check(field<pending.operations.size());
      const auto saved=pending.operations[field];pending.operations[field]={EvaluationKind::kRoot,{},{}};
      dependencies.Refresh(OpId{static_cast<std::uint32_t>(field)});
      unsigned after=0;for(const auto& region:candidates)if(!region.constructions.empty())after+=dependencies.Ready(region);
      test::Check(after+1==ready);
      pending.operations[field]=saved;dependencies.Refresh(OpId{static_cast<std::uint32_t>(field)});
      after=0;for(const auto& region:candidates)if(!region.constructions.empty())after+=dependencies.Ready(region);
      test::Check(after==ready);
    }
    test::Check(dependency_budget.ActiveBytes()>retained);
  }
  test::Check(dependency_budget.ActiveBytes()==0);
  if(dependency_work)*dependency_work=dependency_budget.Work();
  unsigned found=0;std::optional<OpId> branch;
  for(std::size_t i=0;i<graph.ops.size();++i) {
    if(std::holds_alternative<ValueBranch>(graph.ops[i].operation))branch=OpId{static_cast<std::uint32_t>(i)};
    if(plan.logical_objects.empty() || !plan.logical_objects[i])continue;
    test::Check(branch.has_value());
    const auto& header=graph.blocks[graph.ops[branch->value].block.value];
    bool covered=false;
    for(std::uint32_t e=0;e<header.edge_count;++e)
      covered|=coverage.Covers(EdgeId{header.first_edge.value+e},OpId{static_cast<std::uint32_t>(i)});
    found+=covered;
  }
  if(found!=expected)std::cerr<<"arm coverage "<<found<<" expected "<<expected<<'\n';
  test::Check(found==expected);
  test::Check(!coverage.Covers(EdgeId{static_cast<std::uint32_t>(graph.edges.size())},OpId{0}));
  test::Check(!coverage.Covers(EdgeId{0},OpId{static_cast<std::uint32_t>(graph.ops.size())}));
  return budget.Work();
}
ConstructionArmInput& FirstArmInput(EvaluationPlan& plan) {
  auto& arm = plan.construction_selections.front().arms.front();
  if (auto* input = std::get_if<ConstructionArmInput>(&arm)) return *input;
  return std::get<ConstructionArmInterval>(arm).input;
}
void Variations() {
  for(bool copies:{false,true})for(bool split:{false,true})for(unsigned shift:{0,7})for(bool retained:{false,true}) {
    const auto graph=Graph(1,copies,split,shift,Barrier::kNone,retained);const auto plan=Plan(graph,1);
    Coverage(graph,plan,1);
    if(!retained)test::Check(plan.construction_selections.size()==1);
    if(!plan.construction_selections.empty()) {
      auto missing=plan;missing.construction_selections.clear();
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,missing,kBudget)));
      auto duplicate=plan;duplicate.construction_selections.push_back(plan.construction_selections.front());
      const auto duplicate_result=VerifyEvaluationPlan(graph,duplicate,kBudget);
      test::Check(std::holds_alternative<EvaluationFailure>(duplicate_result));
      // A rejected certificate is an ownership failure, not memory exhaustion.
      test::Check(std::get<EvaluationFailure>(duplicate_result).kind==EvaluationError::kOwnership);
      auto invalid=plan;invalid.construction_selections.front().branch=OpId{static_cast<std::uint32_t>(graph.ops.size())};
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,invalid,kBudget)));
      invalid = plan;
      FirstArmInput(invalid).entry =
          EdgeId{static_cast<std::uint32_t>(graph.edges.size())};
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, invalid, kBudget)));
      invalid = plan;
      FirstArmInput(invalid).input =
          UseId{static_cast<std::uint32_t>(graph.uses.size())};
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, invalid, kBudget)));
    }
    const auto prefix=Graph(1,copies,split,shift,Barrier::kBeforeAllocation,retained);
    const auto blocked=Plan(prefix,1);Coverage(prefix,blocked,0);
    test::Check(blocked.construction_selections.empty());
    const auto at=std::find_if(plan.logical_objects.begin(),plan.logical_objects.end(),[](const auto& value){return value.has_value();})-plan.logical_objects.begin();
    auto wrong=plan;wrong.operations[at].consumer.reset();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,wrong,kBudget)));
    wrong=plan;wrong.operations[at].kind=EvaluationKind::kInline;
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,wrong,kBudget)));
    wrong=plan;wrong.logical_objects[at].reset();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,wrong,kBudget)));
  }
  for(const auto barrier:{Barrier::kBeforeField,Barrier::kBeforeExit,Barrier::kObserveAfterField})
    for(bool split:{false,true})Plan(Graph(1,true,split,7,barrier),0);
}
void JointConstructions() {
  for(bool condition:{false,true})for(bool copies:{false,true})for(bool split:{false,true})for(unsigned shift:{0,7}) {
    const auto graph=Graph(1,copies,split,shift,Barrier::kNone,false,true,condition);
    const auto plan=Plan(graph,1);
    test::Check(plan.joint_selection_uses.size()==1 && plan.construction_selections.size()==1);
    test::Check(std::holds_alternative<JointLocalOwner>(plan.joint_selection_uses.front().owner));
    test::Check(std::holds_alternative<CallPlan>(BuildCallPlan(graph,plan,kBudget)));
    auto missing=plan;missing.joint_selection_uses.front().owner=JointLiteralOwner{OpId{UINT32_MAX}};
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,missing,kBudget)));
    missing=plan;missing.joint_selection_uses.clear();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,missing,kBudget)));
    const auto value=plan.joint_selection_uses.front().value;
    missing=plan;missing.operations[missing.logical_values[value.value]->value]={EvaluationKind::kRoot,{},{}};
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,missing,kBudget)));
  }
  std::uint64_t previous=0;
  for(unsigned count:{200,201,400,800}) {
    const auto graph=Graph(count,false,true,0,Barrier::kNone,false,true,true);
    const auto plan=Plan(graph,count);
    test::Check(plan.joint_selection_uses.size()==count && plan.construction_selections.size()==count);
    test::Check(std::ranges::all_of(plan.joint_selection_uses, [](const auto& proof) {
      return std::holds_alternative<JointLocalOwner>(proof.owner);
    }));
    test::Check(std::holds_alternative<CallPlan>(BuildCallPlan(graph,plan,kBudget)));
    if(previous)test::Check(plan.work<previous*3);previous=plan.work;
    std::cout<<"joint constructions "<<count<<" work="<<plan.work<<'\n';
  }
}
void PrefixDependencies() {
  const auto graph=Graph(1,true,true,7,Barrier::kNone,false,true,true);
  const auto plan=Plan(graph,1);
  const auto control=std::get<ControlPlan>(BuildControlPlan(graph,kBudget));
  TreeCheckBudget regions_budget(kBudget);
  const auto regions=FindSelectionExpressions(graph,control,plan,regions_budget);
  std::vector<const SelectionRegion*> all;
  const SelectionRegion* outer=nullptr;
  for(const auto& region:regions) {
    all.push_back(&region);
    if(!region.constructions.empty())outer=&region;
  }
  test::Check(outer!=nullptr);
  const std::array<const SelectionRegion*,1> route{outer};
  const auto exercise=[&](TreeCheckBudget& budget) {
    SelectionDependencies dependencies(graph,regions,budget);
    test::Check(!dependencies.PrefixesReady(outer->branch));
    test::Check(!dependencies.Ready(route));
    test::Check(dependencies.Ready(all));
    // A successful query is not publication, and must restore every prefix.
    test::Check(!dependencies.PrefixesReady(outer->branch));
    test::Check(!dependencies.Ready(route));
    for(const auto& region:regions)dependencies.Publish(region);
    test::Check(dependencies.PrefixesReady(outer->branch));
    test::Check(dependencies.Ready(route));
    test::Check(budget.ActiveBytes()<budget.Bytes());
  };
  TreeCheckBudget measured(kBudget);exercise(measured);
  test::Check(measured.ActiveBytes()==0);
  const SemanticBudget exact{measured.Bytes(),measured.Work()};
  TreeCheckBudget accepted(exact);exercise(accepted);
  test::Check(accepted.ActiveBytes()==0 && accepted.Work()==exact.work);
  for(const bool bytes:{false,true}) {
    auto limit=exact;if(bytes)--limit.bytes;else --limit.work;
    TreeCheckBudget bounded(limit);bool caught=false;
    try {exercise(bounded);}
    catch(TreeStructureError error) {caught=error==(bytes?TreeStructureError::kResourceLimit:TreeStructureError::kWorkLimit);}
    test::Check(caught);
  }
  TreeCheckBudget invalid_budget(kBudget);
  SelectionDependencies dependencies(graph,regions,invalid_budget);
  auto invalid=*outer;invalid.branch=OpId{static_cast<std::uint32_t>(graph.ops.size())};
  const std::array<const SelectionRegion*,1> invalid_route{&invalid};
  bool caught=false;
  try {dependencies.Ready(invalid_route);}
  catch(TreeStructureError error) {caught=error==TreeStructureError::kOwnership;}
  test::Check(caught);
  auto cyclic=regions;
  for(auto& region:cyclic)if(region.branch==outer->branch)region.prefix_parent=region.branch;
  TreeCheckBudget cycle_budget(kBudget);caught=false;
  try {SelectionDependencies cycle(graph,cyclic,cycle_budget);}
  catch(TreeStructureError error) {caught=error==TreeStructureError::kOwnership;}
  test::Check(caught);
}
void PureControlBarrier() {
  const auto graph=Graph(1,false,false,0,Barrier::kLoopBeforeAllocation);
  const auto plan=Plan(graph,1);
  test::Check(plan.construction_selections.empty());
  const auto control=std::get<ControlPlan>(BuildControlPlan(graph,kBudget));
  test::Check(!control.loops.empty());
  TreeCheckBudget budget(kBudget);
  const auto candidates=FindSelectionExpressions(graph,control,plan,budget,nullptr,{},true,ConstructionArmDiscovery::kCandidates);
  for(const auto& region:candidates)test::Check(region.constructions.empty());
}
void CoverageBudgets() {
  const auto graph=Graph();const auto plan=Plan(graph,1);
  const auto control=std::get<ControlPlan>(BuildControlPlan(graph,kBudget));
  TreeCheckBudget region_budget(kBudget);
  const auto regions=FindSelectionExpressions(graph,control,plan,region_budget);
  TreeCheckBudget measured(kBudget);
  {const SelectionArmCoverage index(graph,plan,regions,measured);}
  test::Check(measured.ActiveBytes()<measured.Bytes());
  const SemanticBudget exact{measured.Bytes(),measured.Work()};
  TreeCheckBudget accepted(exact);
  {const SelectionArmCoverage index(graph,plan,regions,accepted);}
  test::Check(accepted.Work()==exact.work && accepted.Bytes()==exact.bytes);
  for(const bool bytes:{false,true}) {
    auto limit=exact;if(bytes)--limit.bytes;else --limit.work;
    TreeCheckBudget bounded(limit);bool caught=false;
    try {const SelectionArmCoverage index(graph,plan,regions,bounded);}
    catch(TreeStructureError error) {caught=error==(bytes?TreeStructureError::kResourceLimit:TreeStructureError::kWorkLimit);}
    test::Check(caught);
  }
  const auto candidates=FindSelectionExpressions(graph,control,plan,region_budget,nullptr,{},true,ConstructionArmDiscovery::kCandidates);
  const std::vector<std::uint8_t> pinned(graph.ops.size());
  const auto use_census = ConstructionUseCensus(graph, plan, region_budget);
  const ClosedPureOperands closed{use_census, pinned};
  TreeCheckBudget dependency_measured(kBudget);
  {const ConstructionDependencies dependencies(graph,plan,candidates,closed,dependency_measured);}
  test::Check(dependency_measured.ActiveBytes()==0);
  const SemanticBudget dependency_exact{dependency_measured.Bytes(),dependency_measured.Work()};
  TreeCheckBudget dependency_accepted(dependency_exact);
  {const ConstructionDependencies dependencies(graph,plan,candidates,closed,dependency_accepted);}
  test::Check(dependency_accepted.ActiveBytes()==0 && dependency_accepted.Work()==dependency_exact.work);
  for(const bool bytes:{false,true}) {
    auto limit=dependency_exact;if(bytes)--limit.bytes;else --limit.work;
    TreeCheckBudget bounded(limit);bool caught=false;
    try {const ConstructionDependencies dependencies(graph,plan,candidates,closed,bounded);}
    catch(TreeStructureError error) {caught=error==(bytes?TreeStructureError::kResourceLimit:TreeStructureError::kWorkLimit);}
    test::Check(caught);
  }
  for(std::size_t i=0;i<plan.operations.size();++i) {
    if(plan.operations[i].kind!=EvaluationKind::kInitializer &&
        plan.operations[i].kind!=EvaluationKind::kLogicalValue)continue;
    auto missing=plan;missing.operations[i]={EvaluationKind::kRoot,{},{}};
    const bool outer = std::any_of(plan.construction_selections.begin(), plan.construction_selections.end(),
        [&](const auto& selection) { return selection.branch.value == i; });
    Coverage(graph,missing,outer?1:0);
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,missing,kBudget)));
  }
}
ValueProgram ExpressionGraph(unsigned count, bool copies=false, bool split=false,
    unsigned shift=0, bool foreign=false) {
  std::vector<std::uint8_t> bytes;
  const auto reg=[&](unsigned n){return static_cast<std::uint8_t>(n+shift);};
  const auto emit=[&](abc::Opcode op){const auto n=static_cast<unsigned>(op);bytes.push_back(n);if(n>UINT8_MAX)bytes.push_back(n>>8);};
  const auto load=[&](unsigned n){emit(abc::Opcode::kLDA_V8);bytes.push_back(reg(n));};
  const auto save=[&](unsigned n){emit(abc::Opcode::kSTA_V8);bytes.push_back(reg(n));};
  const auto jump=[&](abc::Opcode op){const auto at=bytes.size();emit(op);bytes.insert(bytes.end(),{0,0});return at;};
  const auto bind=[&](std::size_t at){const auto d=bytes.size()-at;test::Check(d<INT16_MAX);bytes[at+1]=d;bytes[at+2]=d>>8;};
  const auto corridor=[&]{if(split){emit(abc::Opcode::kJMP_IMM8);bytes.push_back(2);}};
  const auto read=[&](unsigned object,std::uint8_t name){load(object);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,name,0});};
  for(unsigned i=0;i<count;++i) {
    read(4,0);save(0);load(6);emit(abc::Opcode::kISTRUE);
    const auto alternate=jump(abc::Opcode::kJEQZ_IMM16);
    corridor();read(5,1);save(2);load(2);emit(abc::Opcode::kISTRUE);
    const auto fallback=jump(abc::Opcode::kJEQZ_IMM16);
    load(2);const auto joined=jump(abc::Opcode::kJMP_IMM16);
    bind(fallback);corridor();if(foreign)emit(abc::Opcode::kDEBUGGER);read(5,2);
    bind(joined);save(1);
    if(copies){emit(abc::Opcode::kMOV_V8_V8);bytes.insert(bytes.end(),{reg(3),reg(1)});load(3);}
    else load(1);
    const auto outer=jump(abc::Opcode::kJMP_IMM16);
    bind(alternate);corridor();read(5,3);bind(outer);save(1);
    load(0);emit(abc::Opcode::kCALLTHIS1_IMM8_V8_V8);bytes.insert(bytes.end(),{0,reg(4),reg(1)});
  }
  emit(abc::Opcode::kRETURN);
  const auto body=test::Body(bytes);
  const auto semantic=std::get<SemanticMethod>(BuildSemanticMethod(body,abc::ProfileId::kDynamic1206,shift+7));
  const auto proof=VerifySemanticSource(body,semantic,shift+7,shift+4,{},CapturedValues::kReject,
      {},ClosureWrites::kUnknown,{},CallResultValues::kLanguage);
  test::Check(std::holds_alternative<SemanticProof>(proof));
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(shift+4,3,{false,false,false,false}));
  auto imported=ImportNormalValues(body,semantic,std::get<SemanticProof>(proof),frame);
  test::Check(std::holds_alternative<ValueProgram>(imported));
  auto graph=std::get<ValueProgram>(std::move(imported));
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph,graph.revision)));
  return graph;
}
void ExpressionArms() {
  const auto run=[&](unsigned count,bool copies=false,bool split=false,unsigned shift=0,bool foreign=false) {
    const auto graph=ExpressionGraph(count,copies,split,shift,foreign);
    const auto result=BuildEvaluationPlan(graph,kBudget);
    test::Check(std::holds_alternative<EvaluationPlan>(result));
    const auto& plan=std::get<EvaluationPlan>(result);
    test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph,plan,kBudget)));
    test::Check(std::holds_alternative<CallPlan>(BuildCallPlan(graph,plan,kBudget))==!foreign);
    TreeCheckBudget ownership(kBudget);
    const ReferenceArguments references(graph,plan,ownership);
    std::size_t forwarded=0;
    for(const auto& use:graph.uses) {
      const auto* value=std::get_if<ValueId>(&use.operand);
      if(use.life==ValueLife::kLive && std::holds_alternative<ValueId>(use.owner) && value &&
          std::holds_alternative<PhiDefinition>(graph.values[value->value].origin) && references.Contains(use)) ++forwarded;
    }
    if(!foreign)test::Check(forwarded>=count);
    TreeCheckBudget owner_exact({ownership.Bytes(),ownership.Work()});
    const ReferenceArguments repeated(graph,plan,owner_exact);
    test::Check(references.value_roots==repeated.value_roots);
    for(const bool bytes:{false,true}) {
      TreeCheckBudget short_budget({ownership.Bytes()-(bytes?1:0),ownership.Work()-(bytes?0:1)});
      bool denied=false;
      try {const ReferenceArguments refused(graph,plan,short_budget);}
      catch(TreeStructureError e){denied=e==(bytes?TreeStructureError::kResourceLimit:TreeStructureError::kWorkLimit);}
      test::Check(denied);
    }
    TreeCheckBudget measured(kBudget);
    {const SelectionArmCoverage coverage(graph,plan,{},measured);}
    const SemanticBudget exact{measured.Bytes(),measured.Work()};
    TreeCheckBudget admitted(exact);
    {const SelectionArmCoverage coverage(graph,plan,{},admitted);}
    for(const bool bytes:{false,true}) {
      auto limit=exact;if(bytes)--limit.bytes;else --limit.work;
      bool denied=false;TreeCheckBudget short_budget(limit);
      try {const SelectionArmCoverage coverage(graph,plan,{},short_budget);}
      catch(TreeStructureError e){denied=e==(bytes?TreeStructureError::kResourceLimit:TreeStructureError::kWorkLimit);}
      test::Check(denied);
    }
    test::Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(graph,{kBudget.bytes,plan.work})));
    test::Check(std::get<EvaluationFailure>(BuildEvaluationPlan(graph,{kBudget.bytes,plan.work-1}))==EvaluationError::kWorkLimit);
    std::cout<<"expression arms "<<count<<" work="<<plan.work<<" coverage="<<measured.Work()<<'\n';
    return std::pair{plan.work,measured.Work()};
  };
  run(1);run(1,true);run(1,true,true,11);run(1,true,true,0,true);
  std::pair<std::uint64_t,std::uint64_t> prior{};
  for(unsigned n:{200,201,400,800}) {
    const auto cost=run(n);
    if(prior.first)test::Check(cost.first<prior.first*3 && cost.second<prior.second*3);
    prior=cost;
  }
}

// One member argument owns several construction groups connected by calls.
// The repeated key is intentional: each own definition still executes in order.
ValueProgram ConstructionForest(unsigned count,bool copies=false,bool split=false,unsigned shift=0,bool foreign=false) {
  std::vector<std::uint8_t> bytes;
  const auto reg=[&](unsigned n){return static_cast<std::uint8_t>(n+shift);};
  const auto emit=[&](abc::Opcode op){const auto n=static_cast<unsigned>(op);bytes.push_back(n);if(n>UINT8_MAX)bytes.push_back(n>>8);};
  const auto load=[&](unsigned n){emit(abc::Opcode::kLDA_V8);bytes.push_back(reg(n));};
  const auto save=[&](unsigned n){emit(abc::Opcode::kSTA_V8);bytes.push_back(reg(n));};
  const auto branch=[&](abc::Opcode op){const auto at=bytes.size();emit(op);bytes.insert(bytes.end(),{0,0});return at;};
  const auto bind=[&](std::size_t at){const auto distance=bytes.size()-at;test::Check(distance<INT16_MAX);bytes[at+1]=distance;bytes[at+2]=distance>>8;};
  const auto corridor=[&]{if(split){emit(abc::Opcode::kJMP_IMM8);bytes.push_back(2);}};
  load(5);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,0,0});save(0);
  emit(abc::Opcode::kCREATEOBJECTWITHBUFFER_IMM8_ID16);bytes.insert(bytes.end(),{0,0,0});save(1);
  for(unsigned i=0;i<count;++i) {
    emit(abc::Opcode::kCREATEOBJECTWITHBUFFER_IMM8_ID16);bytes.insert(bytes.end(),{0,0,0});save(2);
    load(7);emit(abc::Opcode::kISTRUE);const auto no=branch(abc::Opcode::kJEQZ_IMM16);
    emit(abc::Opcode::kLDAI_IMM32);bytes.insert(bytes.end(),{1,0,0,0});const auto end=branch(abc::Opcode::kJMP_IMM16);
    bind(no);emit(abc::Opcode::kLDAI_IMM32);bytes.insert(bytes.end(),{2,0,0,0});bind(end);
    if(copies){save(3);load(3);}corridor();
    emit(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8);bytes.insert(bytes.end(),{0,1,0,reg(2)});
    if(foreign)emit(abc::Opcode::kDEBUGGER);
    load(6);emit(abc::Opcode::kCALLARG1_IMM8_V8);bytes.insert(bytes.end(),{0,reg(2)});
    emit(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8);bytes.insert(bytes.end(),{0,1,0,reg(1)});corridor();
  }
  load(0);emit(abc::Opcode::kCALLTHIS1_IMM8_V8_V8);bytes.insert(bytes.end(),{0,reg(5),reg(1)});emit(abc::Opcode::kRETURN);
  const auto body=test::Body(bytes);
  const auto semantic=std::get<SemanticMethod>(BuildSemanticMethod(body,abc::ProfileId::kDynamic1206,shift+8));
  const auto proof=VerifySemanticSource(body,semantic,shift+8,shift+5,{},CapturedValues::kReject,{},ClosureWrites::kUnknown,{},CallResultValues::kLanguage);
  test::Check(std::holds_alternative<SemanticProof>(proof));
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(shift+5,3,{false,false,false,false}));
  auto imported=ImportNormalValues(body,semantic,std::get<SemanticProof>(proof),frame);
  test::Check(std::holds_alternative<ValueProgram>(imported));auto graph=std::get<ValueProgram>(std::move(imported));
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph,graph.revision)));return graph;
}
void ConstructionForests() {
  const auto run=[](unsigned count,bool copies=false,bool split=false,unsigned shift=0,bool foreign=false) {
    const auto graph=ConstructionForest(count,copies,split,shift,foreign);
    auto built=BuildEvaluationPlan(graph,kBudget);test::Check(std::holds_alternative<EvaluationPlan>(built));
    const auto& plan=std::get<EvaluationPlan>(built);
    test::Check(!std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,plan,kBudget)));
    test::Check(std::holds_alternative<CallPlan>(BuildCallPlan(graph,plan,kBudget))!=foreign);
    if(!foreign) {
      test::Check(plan.logical_reference_routes.size()==1);
      unsigned objects=0;for(const auto owner:plan.logical_objects)if(owner)++objects;
      test::Check(objects==count+1);
      auto missing=plan;missing.logical_objects.clear();
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,missing,kBudget)));
    }
    test::Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(graph,{kBudget.bytes,plan.work})));
    test::Check(std::get<EvaluationFailure>(BuildEvaluationPlan(graph,{kBudget.bytes,plan.work-1}))==EvaluationError::kWorkLimit);
    if(count==1 && !copies && !foreign) {
      std::size_t lo=1,hi=kBudget.bytes;
      while(lo<hi) {const auto mid=lo+(hi-lo)/2;const auto trial=BuildEvaluationPlan(graph,{mid,kBudget.work});
        if(std::holds_alternative<EvaluationPlan>(trial))hi=mid;
        else {test::Check(std::get<EvaluationFailure>(trial)==EvaluationError::kResourceLimit);lo=mid+1;}}
      test::Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(graph,{hi,kBudget.work})));
      test::Check(std::get<EvaluationFailure>(BuildEvaluationPlan(graph,{hi-1,kBudget.work}))==EvaluationError::kResourceLimit);
    }
    std::cout<<"construction forest "<<count<<" work="<<plan.work<<'\n';return plan.work;
  };
  run(1);run(1,true);run(1,true,true,11);run(1,true,true,0,true);
  std::uint64_t prior=0;for(unsigned n:{200,201,400,800}){const auto work=run(n);if(prior)test::Check(work<prior*3);prior=work;}
}

// The ordinary forest must follow execution order even when storage order
// runs backwards. Copies, external entries and cycles bound the domain.
void OrdinarySequences() {
  for (const unsigned count : {1, 200, 201, 400, 800}) {
    ValueProgram graph;
    for (unsigned b = 0; b < count; ++b) {
      const bool successor = count > 1 && b != 1;
      WorkBlock block{{b}, 1, {static_cast<std::uint32_t>(graph.edges.size())}, static_cast<std::uint8_t>(successor)};
      ValueOp op{}; op.block = {b}; op.operation = ValueNop{};
      graph.ops.push_back(op); graph.blocks.push_back(block);
      if (successor) graph.edges.push_back({{b}, {b ? b - 1 : count - 1}, FlowEdgeKind::kTaken, 0});
    }
    EvaluationPlan plan{}; plan.flow = EvaluationFlow::kNormal;
    TreeCheckBudget measured(kBudget); const EvaluationSequence sequence(graph, plan, measured);
    test::Check(sequence.Groups() == 1 && sequence.End(0) == count);
    test::Check(sequence.At(0) == OpId{0});
    for (unsigned i = 1; i < count; ++i) test::Check(sequence.At(i) == OpId{count - i});
    TreeCheckBudget exact({measured.Bytes(), measured.Work()});
    const EvaluationSequence replay(graph, plan, exact);
    test::Check(replay.Groups() == sequence.Groups() && replay.End(0) == sequence.End(0));
    for (unsigned i = 0; i < count; ++i) test::Check(replay.At(i) == sequence.At(i));
    for (const bool bytes : {false, true}) {
      if (bytes && measured.Bytes() == 0) continue;
      TreeCheckBudget short_budget({measured.Bytes() - unsigned(bytes), measured.Work() - unsigned(!bytes)});
      bool refused = false;
      try { (void)EvaluationSequence(graph, plan, short_budget); }
      catch (TreeStructureError error) { refused = error == (bytes ? TreeStructureError::kResourceLimit : TreeStructureError::kWorkLimit); }
      test::Check(refused);
    }
    if (count == 1) continue;
    plan.phis.emplace(); PhiBundle bundle{}; bundle.incoming = EdgeId{0};
    bundle.schedule.steps.push_back({ValueId{0}, ValueOperand{SpecialValue::kUndefined}});
    plan.phis->bundles.push_back(bundle);
    TreeCheckBudget copied(kBudget); const EvaluationSequence split(graph, plan, copied);
    test::Check(split.Groups() == 2 && !split.Before({0}, {count - 1}));
    plan.phis.reset();
    auto entered = graph;
    entered.blocks.back().edge_count = 2;
    entered.edges.push_back({{count - 1}, {1}, FlowEdgeKind::kFallthrough, 1});
    TreeCheckBudget external(kBudget); const EvaluationSequence entry(entered, plan, external);
    test::Check(!entry.Before({2}, {1}));
    // Close the chain through MethodEntry. Every operation can be ordered
    // within one visit, with no ordering proof from the latch to the header.
    graph.blocks[1].first_edge = {static_cast<std::uint32_t>(graph.edges.size())};
    graph.blocks[1].edge_count = 1;
    graph.edges.push_back({{1}, {0}, FlowEdgeKind::kTaken, 0});
    TreeCheckBudget cyclic(kBudget); const EvaluationSequence cycle(graph, plan, cyclic);
    test::Check(cycle.Groups() == 1 && cycle.Before({0}, {1}) && !cycle.Before({1}, {0}));
  }
}

// A selected call owns all initialization events of its literal argument.
ValueProgram CallLiteralArm(unsigned fields, bool copies, bool split, unsigned shift, bool foreign) {
  std::vector<std::uint8_t> bytes;
  const auto reg=[&](unsigned n){return static_cast<std::uint8_t>(n+shift);};
  const auto emit=[&](abc::Opcode op){auto n=static_cast<unsigned>(op);bytes.push_back(n);if(n>UINT8_MAX)bytes.push_back(n>>8);};
  const auto load=[&](unsigned n){emit(abc::Opcode::kLDA_V8);bytes.push_back(reg(n));};
  const auto save=[&](unsigned n){emit(abc::Opcode::kSTA_V8);bytes.push_back(reg(n));};
  const auto jump=[&](abc::Opcode op){auto at=bytes.size();emit(op);bytes.insert(bytes.end(),{0,0});return at;};
  const auto bind=[&](std::size_t at){auto d=bytes.size()-at;test::Check(d<INT16_MAX);bytes[at+1]=d;bytes[at+2]=d>>8;};
  const auto corridor=[&]{if(split){emit(abc::Opcode::kJMP_IMM8);bytes.push_back(2);}};
  load(5);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,0,0});save(0);
  load(7);emit(abc::Opcode::kISTRUE);const auto alternate=jump(abc::Opcode::kJEQZ_IMM16);
  emit(abc::Opcode::kCREATEOBJECTWITHBUFFER_IMM8_ID16);bytes.insert(bytes.end(),{0,0,0});save(1);
  for(unsigned i=0;i<fields;++i){load(8);if(copies){save(2);load(2);}emit(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8);bytes.insert(bytes.end(),{0,1,0,reg(1)});corridor();}
  if(foreign)emit(abc::Opcode::kDEBUGGER);
  load(6);emit(abc::Opcode::kCALLARG1_IMM8_V8);bytes.insert(bytes.end(),{0,reg(1)});save(1);
  const auto joined=jump(abc::Opcode::kJMP_IMM16);bind(alternate);load(8);save(1);bind(joined);
  load(0);emit(abc::Opcode::kCALLTHIS1_IMM8_V8_V8);bytes.insert(bytes.end(),{0,reg(5),reg(1)});emit(abc::Opcode::kRETURN);
  const auto body=test::Body(bytes);const auto semantic=std::get<SemanticMethod>(BuildSemanticMethod(body,abc::ProfileId::kDynamic1206,shift+9));
  const auto proof=VerifySemanticSource(body,semantic,shift+9,shift+5,{},CapturedValues::kReject,{},ClosureWrites::kUnknown,{},CallResultValues::kLanguage);
  test::Check(std::holds_alternative<SemanticProof>(proof));
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(shift+5,4,{}));
  auto graph=std::get<ValueProgram>(ImportNormalValues(body,semantic,std::get<SemanticProof>(proof),frame));
  test::Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph,graph.revision)));return graph;
}
void CallLiteralArms(){
  for(const bool copies:{false,true})for(const bool split:{false,true})for(const bool foreign:{false,true}) {
    std::uint64_t prior=0;
    for(unsigned fields:{1,200,201,400,800}) {
      const auto graph=CallLiteralArm(fields,copies,split,copies?11:0,foreign);
      const auto result=BuildEvaluationPlan(graph,kBudget);
      test::Check(std::holds_alternative<EvaluationPlan>(result));
      const auto& plan=std::get<EvaluationPlan>(result);
      test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph,plan,kBudget)));
      const auto call=BuildCallPlan(graph,plan,kBudget);
      std::cout<<"call literal "<<fields<<" copies"<<copies<<" split"<<split<<" foreign"<<foreign<<" work="<<plan.work<<std::endl;
      test::Check(std::holds_alternative<CallPlan>(call)!=foreign);
      if (fields == 1 && split && !foreign) {
        test::Check(!plan.normal_expressions.empty());
        test::Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(graph, {kBudget.bytes, plan.work})));
        test::Check(std::get<EvaluationFailure>(BuildEvaluationPlan(graph, {kBudget.bytes, plan.work-1})) == EvaluationError::kWorkLimit);
        auto missing = plan; missing.normal_expressions.clear();
        test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, missing, kBudget)));
        auto wrong = plan;
        for (auto& use : wrong.normal_expressions) if (use) { use = UseId{0}; break; }
        test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, wrong, kBudget)));
      }
      if(prior&&fields!=200)test::Check(plan.work<prior*3);prior=plan.work;
    }
  }
}

void Scale() {
  std::uint64_t previous=0,previous_coverage=0,previous_dependencies=0;
  for(unsigned count:{200,201,400,800}) {
    const auto graph=Graph(count);const auto plan=Plan(graph,count);
    std::uint64_t dependencies=0;const auto coverage=Coverage(graph,plan,count,&dependencies);
    std::cout<<"coverage "<<count<<" work="<<coverage<<'\n';
    if(previous_coverage)test::Check(coverage<previous_coverage*3);
    previous_coverage=coverage;
    if(previous_dependencies)test::Check(dependencies<previous_dependencies*3);
    previous_dependencies=dependencies;
    std::cout<<"dependencies "<<count<<" work="<<dependencies<<'\n';
    if(previous)test::Check(plan.work<previous*3);
    previous=plan.work;std::cout<<count<<" work="<<plan.work<<'\n';
  }
}
}
int main(){OrdinarySequences();CallLiteralArms();ConstructionForests();ExpressionArms();PrefixDependencies();JointConstructions();Variations();PureControlBarrier();CoverageBudgets();Scale();}
