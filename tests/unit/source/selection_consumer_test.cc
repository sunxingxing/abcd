// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/selection_consumer.h"
#include "../../../src/source/evaluation_sequence.h"
#include "../../../src/source/tree_checks.h"
#include "../../../src/source/evaluation_failure_json.h"
#include "../../../src/source/logical_evaluation.h"
#include "../../support/analysis/ssa_fixture.h"
#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_simplify.h"
#include <cstdlib>
#include <iostream>
#include <source_location>
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
namespace {
void Check(bool ok, std::source_location at=std::source_location::current()) {
  if (!ok) { std::cerr << "selection_consumer_test:" << at.line() << '\n'; std::abort(); }
}
ValueProgram Graph() {
  ValueProgram graph;
  graph.ops.resize(2); graph.values.resize(2); graph.uses.resize(1);
  graph.ops[0].operation=ValueReturn{}; graph.ops[0].block={1};
  graph.values[0].first_use=UseId{0};
  graph.uses[0]={OpId{0},OperandRole::kReturnValue,ReadPurpose::kOperand,ValueId{0},{},{},{},{}};
  return graph;
}
SelectionRegion Region() { SelectionRegion region{}; region.merged={0};region.join={1};return region; }
SelectionConsumer Find(const ValueProgram& graph, const SelectionRegion* next=nullptr) {
  return FindSelectionConsumer(graph,Region(),next);
}
void CorridorOwnership() {
  ValueProgram graph;
  // 0 -> 3 -> 1, plus a detached 2 <-> 4 cycle.
  graph.blocks.resize(5);
  graph.ops.resize(5);
  for (std::uint32_t i = 0; i < 5; ++i) {
    graph.ops[i].block = {i};
    graph.ops[i].order = 0;
    graph.blocks[i] = {{i}, 1, {static_cast<std::uint32_t>(graph.edges.size())}, 0};
    if (i == 1) continue;
    graph.blocks[i].edge_count = 1;
    graph.edges.push_back({{i}, {i == 0 ? 3U : i == 3 ? 1U : i == 2 ? 4U : 2U},
                           FlowEdgeKind::kFallthrough, 0});
  }
  const SelectionCorridors index(graph);
  Check(index.tails[0] == WorkBlockId{1} && !index.tails[3] && !index.tails[1]);
  Check(index.Follows({0},{1}) && index.position[1] == 2);
  for (auto i : {2U,4U})
    Check(!index.previous[i] && !index.corridor[i] && !index.tails[i] && index.position[i] == 0);
  EvaluationPlan plan;
  plan.flow = EvaluationFlow::kNormal;
  const EvaluationSequence sequence(graph, plan);
  Check(sequence.Groups() == 3 && sequence.End(0) == 3 && sequence.End(2) == 5);
  Check(sequence.At(1) == OpId{3} && sequence.At(2) == OpId{1});
  Check(sequence.At(3) == OpId{2} && sequence.At(4) == OpId{4});
  auto& phis = plan.phis.emplace();
  for (const auto source : {2U, 3U}) {
    auto& bundle = phis.bundles.emplace_back();
    bundle.incoming = graph.blocks[source].first_edge;
    bundle.schedule.steps.push_back({ValueId{0}, ValueOperand{SpecialValue::kUndefined}});
  }
  const EvaluationSequence split(graph, plan);
  // Splitting the rooted chain leaves 0 -> 3. The copy on 2 -> 4 must
  // not turn the other half of the detached cycle into a linear chain.
  Check(split.Groups() == 4 && split.End(0) == 2 && split.End(3) == 5);
  Check(split.At(1) == OpId{3} && split.At(2) == OpId{1});
  Check(split.At(3) == OpId{2} && split.At(4) == OpId{4});
}
void Classification() {
  auto graph=Graph(); auto exit=Find(graph);
  Check(exit.kind==SelectionExitKind::kUnique && exit.InlineUse()==UseId{0});
  graph.uses.push_back(graph.uses[0]);graph.uses[0].next=UseId{1};graph.uses[1].owner=OpId{1};graph.ops[1].block={1};
  exit=Find(graph);Check(!exit.InlineUse() && exit.reason==SelectionExitReason::kMultipleUses && exit.witness==UseId{1});
  graph=Graph();graph.ops[0].block={2};exit=Find(graph);
  Check(exit.reason==SelectionExitReason::kCrossBlock && exit.witness==UseId{0});
  graph=Graph();graph.uses[0].owner=ValueId{1};graph.uses[0].incoming=EdgeId{7};exit=Find(graph);
  Check(exit.reason==SelectionExitReason::kPhiUse && exit.edge==EdgeId{7});
  graph=Graph();graph.uses[0].role=OperandRole::kReceiver;Check(Find(graph).reason==SelectionExitReason::kProtocolRole);
  graph=Graph();graph.values[0].first_use.reset();Check(Find(graph).reason==SelectionExitReason::kNoUse);
  graph=Graph();graph.ops[0].operation=ValueBranch{UnaryOperator::kFalseOrZero};graph.uses[0].role=OperandRole::kCondition;
  Check(Find(graph).kind==SelectionExitKind::kSnapshot);
}
void KeepEdge() {
  auto graph=Graph();graph.ops[0].operation=ValueUnary{UnaryOperator::kToBoolean};graph.uses[0].role=OperandRole::kInput;
  graph.uses[0].next=UseId{1};
  graph.uses.push_back({ValueId{1},OperandRole::kPhiInput,ReadPurpose::kOperand,ValueId{0},EdgeId{4},{},UseId{0},{}});
  SelectionRegion next{};next.boolean={0};next.merged={1};next.keep_input=EdgeId{4};
  auto exit=Find(graph,&next);
  Check(exit.kind==SelectionExitKind::kPredicateKeep && exit.InlineUse()==UseId{0} && exit.keep==UseId{1} && exit.edge==EdgeId{4});
  next.keep_input=EdgeId{5};Check(Find(graph,&next).reason==SelectionExitReason::kKeepEdge);
  next.keep_input=EdgeId{4};graph.uses[1].owner=ValueId{0};Check(Find(graph,&next).reason==SelectionExitReason::kPhiUse);
  graph.uses[1].owner=ValueId{1};graph.uses[1].life=ValueLife::kRemoved;Check(Find(graph,&next).reason==SelectionExitReason::kKeepEdge);
  graph.uses[1].life=ValueLife::kLive;

}
void ProjectedKeep() {
  auto graph=Graph();graph.ops[0].operation=ValueUnary{UnaryOperator::kToBoolean};
  graph.uses[0].role=OperandRole::kInput;graph.uses[0].next=UseId{1};
  graph.uses.push_back({ValueId{1},OperandRole::kPhiInput,ReadPurpose::kOperand,ValueId{0},EdgeId{4},{},UseId{0},{}});
  SelectionRegion next{};next.merged={1};next.evaluate_input=EdgeId{4};
  next.logical=SelectionLogical{TreeLogical::kOr,ValueId{0},UseId{0},false,{OpId{0}}};
  const auto exit=Find(graph,&next);
  Check(exit.kind==SelectionExitKind::kPredicateKeep && exit.keep==UseId{1} && exit.InlineUse()==UseId{0});
  (void)FindSelectionConsumer(graph,Region(),&next);
  Check(FindSelectionConsumer(graph,Region(),&next).InlineUse()==UseId{0});
  next.logical->keep_consequent=true;Check(Find(graph,&next).reason==SelectionExitReason::kKeepEdge);
  next.logical->keep_consequent=false;next.logical->truths.clear();
  Check(Find(graph,&next).reason==SelectionExitReason::kProtocolRole);
  next.logical->truths={OpId{0}};graph.uses[1].next=UseId{2};
  graph.uses.push_back({OpId{1},OperandRole::kReturnValue,ReadPurpose::kOperand,ValueId{0},{},{},UseId{1},{}});
  Check(!Find(graph,&next).InlineUse());
}
void Scale() {
  for (const std::uint32_t count : {200,201,400,800}) {
    auto graph=Graph();graph.uses.resize(count);
    for(std::uint32_t i=0;i<count;++i) {graph.uses[i].life=i==count-1?ValueLife::kLive:ValueLife::kRemoved;graph.uses[i].next=i+1<count?std::optional{UseId{i+1}}:std::nullopt;}
    graph.uses.back().owner=OpId{0};graph.uses.back().role=OperandRole::kReturnValue;
    auto result=FindSelectionConsumer(graph,Region());
  }
}
// A selection chain whose final value has two real observations. Transparent
// copies and split jump corridors change neither the observation set nor the
// requirement to keep the final phi. Opcode bytes are fixture inputs only.
ValueProgram Boundary(unsigned count, bool copies, bool split) {
  std::vector<std::uint8_t> bytes;
  for (unsigned i=0;i<count;++i) {
    bytes.insert(bytes.end(), {0x60, 2}); // parameter
    if(copies) bytes.insert(bytes.end(),{0x61,1,0x60,1});
    bytes.insert(bytes.end(), {0xfb,0x13,0,0x51,5,0x02,0x4d,3,0x03,0x61,0});
    if(split) bytes.insert(bytes.end(),{0x4d,2});
    bytes.insert(bytes.end(), {0xfb,0x14,0,0x51,6,0x60,2,0x4d,4,0x60,0,0x61,0});
    // Observable rereads of the result; no duplicated producer is admissible.
    bytes.insert(bytes.end(), {0x60,0,0x42,0,0,0});
  }
  bytes.insert(bytes.end(),{0x60,0,0x64});
  const auto body=test::Body(bytes);
  auto semantic=BuildSemanticMethod(body,abc::ProfileId::kDynamic1206,3);
  Check(std::holds_alternative<SemanticMethod>(semantic));
  auto proof=VerifySemanticSource(body,std::get<SemanticMethod>(semantic),2,1);
  Check(std::holds_alternative<SemanticProof>(proof));
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(2,1,{false,false,false,false}));
  auto imported=ImportNormalValues(body,std::get<SemanticMethod>(semantic),std::get<SemanticProof>(proof),frame);
  Check(std::holds_alternative<ValueProgram>(imported));auto graph=std::get<ValueProgram>(std::move(imported));
  Check(!std::holds_alternative<ValueSimplifyError>(SimplifyValues(graph,graph.revision)));
  return graph;
}
void Routes() {
  for(const bool copies:{false,true}) for(const bool split:{false,true}) {
    auto graph=Boundary(1,copies,split);auto built=BuildEvaluationPlan(graph);
    Check(std::holds_alternative<EvaluationPlan>(built));const auto& plan=std::get<EvaluationPlan>(built);
    Check(!std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,plan)));
    const auto control=std::get<ControlPlan>(BuildControlPlan(graph));
    const auto regions=FindSelectionExpressions(graph,control,plan);
    bool tested=false;
    for(const auto& region:regions) {
      if(region.parent||!region.complete_phi)continue;
      const SelectionRegion* next=nullptr;
      for(const auto& candidate:regions)
        if(candidate.header==region.join && candidate.logical && candidate.logical->value==region.merged)
          next=&candidate;
      const auto exit=FindSelectionConsumer(graph,region,next);
      if(exit.InlineUse())continue;
      auto forged=plan;
      forged.logical_values.resize(graph.values.size());forged.logical_values[region.merged.value]=region.branch;
      forged.operations[region.branch.value]={EvaluationKind::kLogicalValue,graph.ops[region.boolean.value].first_use,{}};
      Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,forged)));
      bool located=false;
      try {VerifyLogicalValues(graph,forged);}
      catch(const EvaluationFailure& failure) {
        located=failure.kind==EvaluationError::kOwnership && failure.evaluation.selection_exit==exit.reason &&
            failure.evaluation.use==exit.witness && failure.evaluation.location.operation==region.branch;
      }
      Check(located);tested=true;
    }
    Check(tested);
  }
  std::uint64_t previous=0;
  for(unsigned count:{200,201,400,800}) {
    auto graph=Boundary(count,true,true);auto built=BuildEvaluationPlan(graph);
    Check(std::holds_alternative<EvaluationPlan>(built));const auto& plan=std::get<EvaluationPlan>(built);

    Check(!std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph,plan)));

    Check(std::holds_alternative<EvaluationPlan>(BuildEvaluationPlan(graph)));

  }
}
void Json() {
  for(unsigned i=0;i<=static_cast<unsigned>(SelectionExitReason::kKeepEdge);++i) {
    EvaluationEvidence evidence; evidence.selection_exit=static_cast<SelectionExitReason>(i);
    evidence.selection_edge=EdgeId{0};evidence.use=UseId{0};evidence.actual_owner=TreeLocation{};evidence.actual_owner->operation=OpId{0};
    Check(ParseEvaluationFailure(EvaluationFailureJson(evidence))==evidence);
  }
}
}
int main() {CorridorOwnership();Classification();KeepEdge();ProjectedKeep();Scale();Routes();Json();}
