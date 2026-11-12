#include "../../../src/source/evaluation_plan.h"
#include "../../../src/source/call_plan.h"
#include "../../../src/source/selection_arm_coverage.h"
#include "../../../src/source/tree_checks.h"
#include "analysis/ssa_fixture.h"
#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_simplify.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
constexpr SemanticBudget kBudget{256ULL*1024*1024,100'000'000};
enum class Barrier { kNone, kBeforeAllocation, kBeforeField, kBeforeExit, kObserveAfterField };
ValueProgram Graph(unsigned count=1,bool copies=false,bool split=false,unsigned shift=0,
    Barrier barrier=Barrier::kNone) {
  std::vector<std::uint8_t> bytes;
  const auto reg=[&](unsigned n){return static_cast<std::uint8_t>(n+shift);};
  const auto emit=[&](abc::Opcode op){const auto n=static_cast<unsigned>(op);bytes.push_back(n);if(n>UINT8_MAX)bytes.push_back(n>>8);};
  const auto load=[&](unsigned n){emit(abc::Opcode::kLDA_V8);bytes.push_back(reg(n));};
  const auto save=[&](unsigned n){emit(abc::Opcode::kSTA_V8);bytes.push_back(reg(n));};
  const auto branch=[&](abc::Opcode op){const auto at=bytes.size();emit(op);bytes.insert(bytes.end(),{0,0});return at;};
  const auto bind=[&](std::size_t at){const auto distance=bytes.size()-at;test::Check(distance<INT16_MAX);bytes[at+1]=distance;bytes[at+2]=distance>>8;};
  const auto corridor=[&]{if(split){emit(abc::Opcode::kJMP_IMM8);bytes.push_back(2);}};
  for(unsigned i=0;i<count;++i) {
    load(4);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,0,0});save(0);
    load(6);emit(abc::Opcode::kISTRUE);const auto skip=branch(abc::Opcode::kJEQZ_IMM16);
    corridor();if(barrier==Barrier::kBeforeAllocation)emit(abc::Opcode::kDEBUGGER);
    emit(abc::Opcode::kCREATEOBJECTWITHBUFFER_IMM8_ID16);bytes.insert(bytes.end(),{0,0,0});save(1);
    load(5);emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,1,0});save(2);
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
std::uint64_t Coverage(const ValueProgram& graph,const EvaluationPlan& plan,unsigned expected) {
  const auto control=std::get<ControlPlan>(BuildControlPlan(graph,kBudget));
  TreeCheckBudget regions_budget(kBudget);
  const auto regions=FindSelectionExpressions(graph,control,plan,regions_budget);
  TreeCheckBudget budget(kBudget);
  const SelectionArmCoverage coverage(graph,plan,regions,budget);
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
  for(bool copies:{false,true})for(bool split:{false,true})for(unsigned shift:{0,7}) {
    const auto graph=Graph(1,copies,split,shift);const auto plan=Plan(graph,1);
    Coverage(graph,plan,1);
    const auto prefix=Graph(1,copies,split,shift,Barrier::kBeforeAllocation);
    Coverage(prefix,Plan(prefix,1),0);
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
  for(std::size_t i=0;i<plan.operations.size();++i) {
    if(plan.operations[i].kind!=EvaluationKind::kInitializer &&
        plan.operations[i].kind!=EvaluationKind::kLogicalValue)continue;
    auto missing=plan;missing.operations[i]={EvaluationKind::kRoot,{},{}};
    Coverage(graph,missing,0);
  }
}
void Scale() {
  std::uint64_t previous=0,previous_coverage=0;
  for(unsigned count:{200,201,400,800}) {
    const auto graph=Graph(count);const auto plan=Plan(graph,count);
    const auto coverage=Coverage(graph,plan,count);
    std::cout<<"coverage "<<count<<" work="<<coverage<<'\n';
    if(previous_coverage)test::Check(coverage<previous_coverage*3);
    previous_coverage=coverage;
    if(previous)test::Check(plan.work<previous*3);
    previous=plan.work;std::cout<<count<<" work="<<plan.work<<'\n';
  }
}
}
int main(){Variations();CoverageBudgets();Scale();}
