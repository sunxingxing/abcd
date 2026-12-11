// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/selection_arm_coverage.h"
#include "../../../src/source/function_values.h"
#include "../../../src/source/module_evaluation.h"
#include "../../../src/source/tree_checks.h"
#include "../../support/analysis/ssa_fixture.h"
#include <algorithm>
#include <string_view>
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
namespace {
ValueProgram Graph(unsigned count, unsigned copies, bool split, bool backwards, bool final_write,
                   bool return_value = true) {
  const auto op=[](abc::Opcode value){return static_cast<std::uint8_t>(value);};
  std::vector<std::uint8_t> bytes;
  const auto emit=[&](std::initializer_list<std::uint8_t> b){bytes.insert(bytes.end(),b);};
  const auto jump=[&](abc::Opcode kind){auto at=bytes.size();emit({op(kind),0,0,0,0});return at;};
  const auto patch=[&](std::size_t at,std::size_t target){
    const auto delta=static_cast<std::uint32_t>(static_cast<std::int64_t>(target)-static_cast<std::int64_t>(at));
    for(unsigned i=0;i<4;++i)bytes[at+1+i]=static_cast<std::uint8_t>(delta>>(8*i));
  };
  emit({op(abc::Opcode::kLDA_V8),3,op(abc::Opcode::kCALLARG0_IMM8),0,
        op(abc::Opcode::kLDUNDEFINED),op(abc::Opcode::kSTA_V8),0,
        op(abc::Opcode::kLDA_V8),4});
  const auto branch=jump(abc::Opcode::kJEQZ_IMM32);
  std::optional<std::size_t> enter;
  std::size_t join=0;
  const auto complete = [&] {
    join = bytes.size();
    if (return_value) emit({op(abc::Opcode::kLDA_V8), 0, op(abc::Opcode::kRETURN)});
    else emit({op(abc::Opcode::kRETURNUNDEFINED)});
  };
  if(backwards){enter=jump(abc::Opcode::kJMP_IMM32);complete();}
  const auto arm=bytes.size();
  for(unsigned i=0;i<count;++i){
    emit({op(abc::Opcode::kLDA_V8),2,op(abc::Opcode::kCALLARG0_IMM8),0,op(abc::Opcode::kSTA_V8),0});
    for(unsigned c=0;c<copies;++c)emit({op(abc::Opcode::kMOV_V8_V8),1,0,op(abc::Opcode::kMOV_V8_V8),0,1});
    if(split){const auto at=jump(abc::Opcode::kJMP_IMM32);patch(at,bytes.size());}
    if(final_write||i+1<count)emit({op(abc::Opcode::kLDA_V8),0,op(abc::Opcode::kSTOBJBYNAME_IMM8_ID16_V8),0,0,0,3});
    if(split){const auto at=jump(abc::Opcode::kJMP_IMM32);patch(at,bytes.size());}
  }
  if(backwards){const auto leave=jump(abc::Opcode::kJMP_IMM32);patch(leave,join);patch(*enter,arm);}
  else complete();
  patch(branch,join);
  const auto body=test::Body(bytes);
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(2,3,{}));
  RouteInputIdentity identity;identity.profile=abc::ProfileId::kDynamic1206;
  const auto input=std::get<FunctionInput>(FunctionInput::Build(identity,{200},{100},body,frame,InputCaptureMode::kConditional));
  return std::get<FunctionValues>(BuildFunctionValues(input,body,frame)).graph;
}
void CheckDiscardedArm(bool split, bool backwards) {
  const auto graph = Graph(2, 0, split, backwards, true, false);
  const auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
  test::Check(!std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, plan)));
  std::vector<std::optional<ValueId>> phis(graph.blocks.size());
  for (const auto& value : graph.values)
    test::Check(value.life != ValueLife::kLive || !std::holds_alternative<PhiDefinition>(value.origin));
  std::vector<OpId> roots;
  std::optional<EdgeId> entry, bare;
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (std::holds_alternative<ValueBranch>(op.operation)) {
      bare = graph.blocks[op.block.value].first_edge;
      entry = EdgeId{bare->value + 1};
    }
    if (op.life == ValueLife::kLive &&
        (std::holds_alternative<ValueNamedWrite>(op.operation) ||
         (entry && std::holds_alternative<ValueInvoke>(op.operation) &&
          plan.operations[i].kind == EvaluationKind::kRoot))) roots.push_back({i});
  }
  test::Check(entry && bare && roots.size() >= 2);
  const auto join = graph.edges[bare->value].target;
  std::optional<EdgeId> exit;
  auto block = graph.edges[entry->value].target;
  for (std::size_t step = 0; step < graph.blocks.size(); ++step) {
    const auto& range = graph.blocks[block.value];
    test::Check(range.edge_count == 1);
    const auto target = graph.edges[range.first_edge.value].target;
    if (target == join) { exit = range.first_edge; break; }
    block = target;
  }
  test::Check(exit.has_value());
  TreeCheckBudget budget({});
  SelectionArmCoverage coverage(graph, plan, {}, budget);
  test::Check(coverage.CoversLinearSequence(*entry, *exit, phis, {}, roots));
  test::Check(coverage.CoversLinearSequence(*bare, *bare, phis, {}, {}));
  test::Check(!coverage.CoversLinearSequence(*entry, *bare, phis, {}, roots));
  test::Check(!coverage.CoversLinearSequence(*bare, *bare, phis, {}, roots));
  std::reverse(roots.begin(), roots.end());
  test::Check(coverage.CoversSequence(*entry, roots));
  test::Check(!coverage.CoversLinearSequence(*entry, *exit, phis, {}, roots));
}
void Check(unsigned count,unsigned copies,bool split,bool backwards,bool final_write=true){
  const auto graph=Graph(count,copies,split,backwards,final_write);
  const auto plan=std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
  test::Check(!std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,plan)));
  std::vector<OpId> roots,children;std::optional<OpId> outside,child,returned;std::optional<EdgeId> entry;
  for(std::size_t i=0;i<graph.ops.size();++i){
    const auto& operation=graph.ops[i];if(operation.life!=ValueLife::kLive)continue;
    const OpId id{static_cast<std::uint32_t>(i)};
    if(std::holds_alternative<ValueReturn>(operation.operation))returned=id;
    if(std::holds_alternative<ValueNamedWrite>(operation.operation))roots.push_back(id);
    if(std::holds_alternative<ValueInvoke>(operation.operation)){
      if(!outside)outside=id;else {
        child=id;children.push_back(id);
        const auto kind=plan.operations[i].kind;
        if(kind==EvaluationKind::kRoot||kind==EvaluationKind::kPhiInput)roots.push_back(id);
      }
    }
  }
  // The branch's fallthrough enters the selected arm, including a jump-only
  // entry in reverse-layout variants. Neither block/operation ID orders it.
  for(std::size_t i=0;i<graph.ops.size();++i)if(std::holds_alternative<ValueBranch>(graph.ops[i].operation)){
    const auto& block=graph.blocks[graph.ops[i].block.value];entry=EdgeId{block.first_edge.value+1};break;
  }
  test::Check(roots.size()>=count&&roots.size()<=2*count&&entry&&outside&&child);
  TreeCheckBudget budget({});SelectionArmCoverage coverage(graph,plan,{},budget);
  test::Check(coverage.CoversSequence(*entry,roots));
  const auto first_work=budget.Work();const auto first_bytes=budget.Bytes();const auto first_roots=roots;
  // Coverage is a set fact even at a join with competing entries. It cannot
  // be used as a single-entry or expression-representability certificate.
  // Edge copies can split the branch-to-join edge. Use an actual incoming
  // edge of the return block to test the join itself.
  test::Check(returned.has_value());
  const auto join = graph.ops[returned->value].block;
  std::optional<EdgeId> join_entry;
  std::uint32_t normal_incoming = 0;
  for (std::uint32_t i = 0; i < graph.edges.size(); ++i) {
    const auto& edge = graph.edges[i];
    if (edge.target == join && edge.kind != FlowEdgeKind::kException) {
      join_entry = EdgeId{i};
      ++normal_incoming;
    }
  }
  test::Check(join_entry && normal_incoming > 1);
  const OpId join_roots[]{*returned};
  test::Check(coverage.CoversSequence(*join_entry, join_roots));
  test::Check(!OwnsSelectionArmEntries(graph, *join_entry, normal_incoming, {}, budget));
  std::reverse(roots.begin(),roots.end());
  test::Check(coverage.CoversSequence(*entry,roots)); // coverage never claims order
  auto bad=roots;bad.pop_back();test::Check(!coverage.CoversSequence(*entry,bad));
  bad=roots;bad.push_back(roots.front());test::Check(!coverage.CoversSequence(*entry,bad));
  bad=roots;bad.push_back(*child);test::Check(!coverage.CoversSequence(*entry,bad));
  if(count>1&&final_write&&!split){
    // Equal counts are insufficient: one missing write balanced by an
    // overlapping descendant must still be rejected.
    bad=roots;bad.pop_back();bad.push_back(children.front());bad.push_back(children.back());
    test::Check(!coverage.CoversSequence(*entry,bad));
  }
  bad=roots;bad.back()=*outside;test::Check(!coverage.CoversSequence(*entry,bad));
  bad=roots;bad.back()=OpId{static_cast<std::uint32_t>(graph.ops.size())};test::Check(!coverage.CoversSequence(*entry,bad));
  test::Check(coverage.CoversSequence(*entry,roots)); // rejection retains no candidate state
  const auto before=budget.Work();test::Check(coverage.CoversSequence(*entry,roots));
  test::Check(budget.Work()-before<=1+40*roots.size());
  // Exact construction/query budgets remain observable typed failures.
  TreeCheckBudget exact({first_bytes,first_work});
  SelectionArmCoverage exact_coverage(graph,plan,{},exact);
  test::Check(exact_coverage.CoversSequence(*entry,first_roots));
  TreeCheckBudget limited({first_bytes,first_work-1});
  bool rejected=false;
  try{SelectionArmCoverage bounded(graph,plan,{},limited);(void)bounded.CoversSequence(*entry,first_roots);}
  catch(TreeStructureError error){test::Check(error==TreeStructureError::kWorkLimit);rejected=true;}
  test::Check(rejected);
  TreeCheckBudget memory({first_bytes-1,first_work});rejected=false;
  try{SelectionArmCoverage bounded(graph,plan,{},memory);(void)bounded.CoversSequence(*entry,first_roots);}
  catch(TreeStructureError error){test::Check(error==TreeStructureError::kResourceLimit);rejected=true;}
  test::Check(rejected);
  if (count == 1 && !split && !backwards) {
    auto cyclic = plan;
    const auto id = roots.front();
    test::Check(graph.ops[id.value].use_count != 0);
    cyclic.operations[id.value] = {EvaluationKind::kInline, graph.ops[id.value].first_use, {}};
    TreeCheckBudget cycle_budget({});
    rejected = false;
    try { SelectionArmCoverage rejects_cycle(graph, cyclic, {}, cycle_budget); }
    catch (TreeStructureError error) { rejected = error == TreeStructureError::kOwnership; }
    test::Check(rejected);

    const auto modules = std::get<ModuleEvaluationIndex>(IndexModuleEvaluations(graph, plan.modules));
    TreeCheckBudget shared_budget({});
    shared_budget.Admit(modules.allocated_bytes, 1);
    shared_budget.Step(modules.work);
    const auto module_work = shared_budget.Work();
    std::optional<ValueFlowProof> availability;
    {
      SelectionArmCoverage shared(graph, plan, {}, shared_budget, modules, availability);
      test::Check(shared.CoversSequence(*entry, first_roots));
    }
    const auto first = shared_budget.Work() - module_work;
    const auto* original_tree = availability->dominators.nodes.data();
    shared_budget.Release(shared_budget.ActiveBytes() - availability->RetainedBytes() - modules.allocated_bytes);
    const auto replay = shared_budget.Work();
    SelectionArmCoverage reused(graph, plan, {}, shared_budget, modules, availability);
    test::Check(reused.CoversSequence(*entry, first_roots));
    test::Check(availability->dominators.nodes.data() == original_tree &&
        first == shared_budget.Work() - replay + availability->work);
  }
  std::cout<<"roots="<<count<<" copies="<<copies<<" split="<<split<<" reverse="<<backwards<<" final_write="<<final_write<<" work="<<budget.Work()<<" bytes="<<budget.Bytes()<<'\n';
}
void CheckLinearSuffix(bool backwards) {
  const auto graph = Graph(2, 1, true, backwards, true, false);
  auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
  test::Check(!std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, plan)));
  std::optional<WorkBlockId> arm, suffix, join;
  std::optional<EdgeId> bare;
  std::optional<OpId> input;
  std::vector<OpId> roots;
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (op.life != ValueLife::kLive) continue;
    if (std::holds_alternative<ValueBranch>(op.operation)) {
      bare = graph.blocks[op.block.value].first_edge;
      join = graph.edges[bare->value].target;
      arm = graph.edges[bare->value + 1].target;
    }
    if (arm && std::holds_alternative<ValueInvoke>(op.operation)) {
      if (!suffix) input = OpId{i};
      else if (plan.operations[i].kind == EvaluationKind::kRoot) roots.push_back({i});
    }
    if (std::holds_alternative<ValueNamedWrite>(op.operation)) {
      if (!suffix) suffix = op.block;
      roots.push_back({i});
    }
  }
  test::Check(arm && suffix && join && bare && input && roots.size() >= 2);
  const auto& producer = graph.ops[input->value];
  const auto& output = graph.values[producer.result->value];
  test::Check(producer.block != *suffix && output.first_use.has_value());
  const auto& read = graph.uses[output.first_use->value];
  test::Check(!read.next && std::get<OpId>(read.owner) == roots.front());
  // Model the ownership after a nested operand has been published. The
  // suffix's first expression then owns an operation in the arm prefix.
  plan.operations[input->value] = {EvaluationKind::kInline, output.first_use, {}};
  std::optional<EdgeId> exit;
  for (auto block = *suffix; block != *join;) {
    const auto& row = graph.blocks[block.value];
    test::Check(row.edge_count == 1);
    exit = row.first_edge;
    block = graph.edges[exit->value].target;
  }
  test::Check(exit.has_value());
  const std::vector<std::optional<ValueId>> phis(graph.blocks.size());
  TreeCheckBudget budget({});
  SelectionArmCoverage coverage(graph, plan, {}, budget);
  const auto bytes = budget.ActiveBytes();
  test::Check(!coverage.CoversLinearSequenceFrom(*suffix, *exit, phis, roots));
  test::Check(coverage.CoversLinearSequenceFrom(*suffix, *exit, phis, roots, arm));
  test::Check(!coverage.CoversLinearSequenceFrom(*suffix, *exit, phis, roots, suffix));
  test::Check(!coverage.CoversLinearSequenceFrom(*suffix, *bare, phis, roots, arm));
  test::Check(!coverage.CoversLinearSequenceFrom(*suffix, *exit, phis, std::span{roots}.first(1), arm));
  std::reverse(roots.begin(), roots.end());
  test::Check(!coverage.CoversLinearSequenceFrom(*suffix, *exit, phis, roots, arm));
  roots.push_back(roots.front());
  test::Check(!coverage.CoversLinearSequenceFrom(*suffix, *exit, phis, roots, arm));
  test::Check(budget.ActiveBytes() == bytes);
}
std::uint64_t CheckSuffix(unsigned count, bool reverse) {
  const auto graph = Graph(count, 0, false, reverse, false);
  const auto plan = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
  std::optional<EdgeId> entry;
  std::optional<OpId> root;
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (std::holds_alternative<ValueBranch>(op.operation))
      entry = EdgeId{graph.blocks[op.block.value].first_edge.value + 1};
    if (std::holds_alternative<ValueInvoke>(op.operation) && plan.operations[i].kind == EvaluationKind::kPhiInput)
      root = OpId{i};
  }
  test::Check(entry && root);
  const auto tail = graph.ops[root->value].block;
  TreeCheckBudget budget({});
  SelectionArmCoverage coverage(graph, plan, {}, budget);
  // The final call yields the phi input. Earlier writes in the same arm
  // are sibling effects, so one call cannot own all continuation events.
  const auto unindexed = budget.ActiveBytes();
  test::Check(!coverage.CoversSuffix(*entry, tail, *root, {}));
  test::Check(budget.ActiveBytes() > unindexed);
  const auto indexed_work = budget.Work();
  const auto indexed_bytes = budget.Bytes();
  test::Check(!coverage.CoversSuffix(*entry, tail, *root, {}));
  test::Check(budget.Bytes() == indexed_bytes);
  std::cout << "suffix_roots=" << count << " reverse=" << reverse
            << " index_work=" << indexed_work << " index_bytes=" << indexed_bytes
            << " repeat_work=" << budget.Work() - indexed_work << '\n';
  return budget.Work() - indexed_work;
}
}
int main(int argc, char** argv){
  if (argc == 2 && std::string_view(argv[1]) == "--discarded-arm") {
    for (const bool split : {false, true}) for (const bool backwards : {false, true})
      CheckDiscardedArm(split, backwards);
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--suffix") {
    for (const bool backwards : {false, true}) CheckLinearSuffix(backwards);
    const auto query_work = CheckSuffix(2, false);
    for (const unsigned count : {200u, 201u, 400u, 800u})
      for (const bool reverse : {false, true}) test::Check(CheckSuffix(count, reverse) == query_work);
    return 0;
  }
  for(bool split:{false,true})for(bool reverse:{false,true})Check(2,1,split,reverse,false);
  for(unsigned count:{1u,200u,201u,400u,800u})for(bool split:{false,true})for(bool reverse:{false,true})Check(count,0,split,reverse);
  for(unsigned copies:{1u,200u,201u})for(bool split:{false,true})for(bool reverse:{false,true})Check(2,copies,split,reverse);
}
