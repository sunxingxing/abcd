#include "../../../src/source/evaluation_plan.h"
#include "../../../src/source/call_plan.h"
#include "../../../src/source/selection_arm_coverage.h"
#include "../../../src/source/construction_dependencies.h"
#include "../../../src/source/selection_dependencies.h"
#include "../../../src/source/logical_evaluation.h"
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
  {
    const auto retained=dependency_budget.ActiveBytes();
    ConstructionDependencies dependencies(graph,pending,candidates,dependency_budget);
    for(const auto& region:candidates)for(const auto& arm:region.constructions)test::Check(!dependencies.Ready(arm));
    pending=plan;
    for(std::size_t i=0;i<graph.ops.size();++i)dependencies.Refresh(OpId{static_cast<std::uint32_t>(i)});
    for(std::size_t i=0;i<graph.values.size();++i)dependencies.Refresh(ValueId{static_cast<std::uint32_t>(i)});
    unsigned ready=0;
    for(const auto& region:candidates)for(const auto& arm:region.constructions)ready+=dependencies.Ready(arm);
    if(ready!=expected)std::cerr<<"ready "<<ready<<" expected "<<expected<<'\n';
    test::Check(ready==expected);
    if(expected) {
      const auto field=std::find_if(pending.operations.begin(),pending.operations.end(),[](const auto& op){return op.kind==EvaluationKind::kInitializer;})-pending.operations.begin();
      test::Check(field<pending.operations.size());
      const auto saved=pending.operations[field];pending.operations[field]={EvaluationKind::kRoot,{},{}};
      dependencies.Refresh(OpId{static_cast<std::uint32_t>(field)});
      unsigned after=0;for(const auto& region:candidates)for(const auto& arm:region.constructions)after+=dependencies.Ready(arm);
      test::Check(after+1==ready);
      pending.operations[field]=saved;dependencies.Refresh(OpId{static_cast<std::uint32_t>(field)});
      after=0;for(const auto& region:candidates)for(const auto& arm:region.constructions)after+=dependencies.Ready(arm);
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
void Variations() {
  for(bool copies:{false,true})for(bool split:{false,true})for(unsigned shift:{0,7})for(bool retained:{false,true}) {
    const auto graph=Graph(1,copies,split,shift,Barrier::kNone,retained);const auto plan=Plan(graph,1);
    Coverage(graph,plan,1);
    if(!retained)test::Check(plan.construction_branches.size()==1);
    if(!plan.construction_branches.empty()) {
      auto missing=plan;missing.construction_branches.clear();
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,missing,kBudget)));
      auto duplicate=plan;duplicate.construction_branches.push_back(plan.construction_branches.front());
      const auto duplicate_result=VerifyEvaluationPlan(graph,duplicate,kBudget);
      test::Check(std::holds_alternative<EvaluationFailure>(duplicate_result));
      // A rejected certificate is an ownership failure, not memory exhaustion.
      test::Check(std::get<EvaluationFailure>(duplicate_result).kind==EvaluationError::kOwnership);
      auto invalid=plan;invalid.construction_branches.front()=OpId{static_cast<std::uint32_t>(graph.ops.size())};
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,invalid,kBudget)));
    }
    const auto prefix=Graph(1,copies,split,shift,Barrier::kBeforeAllocation,retained);
    const auto blocked=Plan(prefix,1);Coverage(prefix,blocked,0);
    test::Check(blocked.construction_branches.empty());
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
    test::Check(plan.local_joint_values.size()==1 && plan.construction_branches.size()==1);
    test::Check(std::holds_alternative<CallPlan>(BuildCallPlan(graph,plan,kBudget)));
    auto missing=plan;missing.local_joint_values.clear();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,missing,kBudget)));
    missing=plan;missing.joint_selection_uses.clear();
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,missing,kBudget)));
    const auto value=plan.local_joint_values.front();
    missing=plan;missing.operations[missing.logical_values[value.value]->value]={EvaluationKind::kRoot,{},{}};
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,missing,kBudget)));
  }
  std::uint64_t previous=0;
  for(unsigned count:{200,201,400,800}) {
    const auto graph=Graph(count,false,true,0,Barrier::kNone,false,true,true);
    const auto plan=Plan(graph,count);
    test::Check(plan.local_joint_values.size()==count && plan.construction_branches.size()==count);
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
    test::Check(!dependencies.Ready(route));
    test::Check(dependencies.Ready(all));
    // A successful query is not publication, and must restore every prefix.
    test::Check(!dependencies.Ready(route));
    for(const auto& region:regions)dependencies.Publish(region);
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
  test::Check(plan.construction_branches.empty());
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
  TreeCheckBudget dependency_measured(kBudget);
  {const ConstructionDependencies dependencies(graph,plan,candidates,dependency_measured);}
  test::Check(dependency_measured.ActiveBytes()==0);
  const SemanticBudget dependency_exact{dependency_measured.Bytes(),dependency_measured.Work()};
  TreeCheckBudget dependency_accepted(dependency_exact);
  {const ConstructionDependencies dependencies(graph,plan,candidates,dependency_accepted);}
  test::Check(dependency_accepted.ActiveBytes()==0 && dependency_accepted.Work()==dependency_exact.work);
  for(const bool bytes:{false,true}) {
    auto limit=dependency_exact;if(bytes)--limit.bytes;else --limit.work;
    TreeCheckBudget bounded(limit);bool caught=false;
    try {const ConstructionDependencies dependencies(graph,plan,candidates,bounded);}
    catch(TreeStructureError error) {caught=error==(bytes?TreeStructureError::kResourceLimit:TreeStructureError::kWorkLimit);}
    test::Check(caught);
  }
  for(std::size_t i=0;i<plan.operations.size();++i) {
    if(plan.operations[i].kind!=EvaluationKind::kInitializer &&
        plan.operations[i].kind!=EvaluationKind::kLogicalValue)continue;
    auto missing=plan;missing.operations[i]={EvaluationKind::kRoot,{},{}};
    const bool outer=std::find(plan.construction_branches.begin(),plan.construction_branches.end(),
        OpId{static_cast<std::uint32_t>(i)})!=plan.construction_branches.end();
    Coverage(graph,missing,outer?1:0);
    test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,missing,kBudget)));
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
int main(){PrefixDependencies();JointConstructions();Variations();PureControlBarrier();CoverageBudgets();Scale();}
