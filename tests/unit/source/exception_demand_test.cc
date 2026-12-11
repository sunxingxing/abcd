// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/flow_liveness.h"
#include "../../../src/source/flow_statements.h"
#include "../../../src/source/definition_elision.h"
#include "../../../src/source/tree_checks.h"
#include <cstdlib>
#include <iostream>
#include <source_location>
using namespace abcd;
using namespace abcd::source;
void Check(bool ok,std::source_location at=std::source_location::current()) {
  if(!ok){std::cerr<<"exception demand "<<at.line()<<'\n';std::abort();}
}
void Link(RecoveryFlow& f,FlowPoint from,FlowPoint to) {
  const auto id=f.edges.size();f.edges.push_back({from,to,FlowCompletion::kNormal,f.events[to.value].incoming,f.events[from.value].outgoing});
  f.events[from.value].outgoing=id;f.events[to.value].incoming=id;
}
void IterationReadDemand(unsigned count) {
  enum class Read { kOrdinary, kForIn, kForOf };
  for (const auto protocol : {Read::kOrdinary, Read::kForIn, Read::kForOf}) {
    TreeCheckBudget indexing({});
    OriginalFlow original;
    if (protocol == Read::kForOf) original.iterations.Emplace(indexing);
    RecoveryFlow flow{};
    flow.original = &original;
    flow.terminal = {count};
    flow.events.resize(count + 1);
    flow.bindings.resize(1);
    flow.expressions.resize(count);
    flow.statements.resize(count + 1);
    flow.statement_semantics.resize(count + 1);
    flow.statement_semantics[0].emplace();
    flow.statement_order.push_back({0});
    for (unsigned i = 0; i < count; ++i) {
      const ExprId expression{i};
      const StmtId statement{i + 1};
      flow.statements[statement.value] = {i};
      flow.expressions[i] = {i};
      auto& event = flow.events[i];
      event.kind = FlowEventKind::kRead;
      event.read = SymbolId{0};
      event.expression = expression;
      event.owner = statement;
      event.entry_evaluation = true;
      flow.statement_order.push_back(statement);
      auto& syntax = flow.statement_semantics[statement.value].emplace();
      syntax.parent = StmtId{0};
      syntax.entry_value = expression;
      Link(flow, {i}, {i + 1});
      // Leave some conditions ordinary. Neither kind has a discarded region.
      if (i % 2 == 0 && protocol == Read::kForIn)
        original.enumeration_inputs.push_back({0, {i}, expression});
      if (i % 2 == 0 && protocol == Read::kForOf)
        original.iterations->inputs.push_back({{}, {i}, expression});
    }
    IndexOriginalEvaluationDemand(flow, indexing);
    const auto statements = std::get<FlowStatements>(AnalyzeFlowStatements(flow));
    Check(statements.observations[0].Inert() == (protocol == Read::kOrdinary));
    for (unsigned i = 0; i < count; ++i) {
      const bool required = protocol != Read::kOrdinary && i % 2 == 0;
      Check(statements.observations[i + 1].demanded == required);
      Check(statements.residuals[i + 1].Inert());
    }
  }
}
int main() {
  std::uint64_t previous=0;
  for(unsigned count:{1u,200u,201u,400u,800u}) {
    IterationReadDemand(count);
    RecoveryFlow f{};f.events.resize(3*count+1);f.bindings.resize(count);f.entry={0};f.terminal={3*count};
    f.statements.resize(count+1);f.statement_semantics.resize(count+1);
    f.statement_order.push_back({0});f.statement_semantics[0]=FlowStatement{};
    for(unsigned i=0;i<count;++i) {
      const FlowPoint definition{3*i},before{3*i+1},read{3*i+2};
      f.events[definition.value].definition=FlowDefinitionId{i};
      f.definitions.push_back({definition,{i},FlowDefinitionKind::kAssignment,{},{},{},ExprId{i},FlowWriteEffect::kInert});
      f.events[read.value].expression=ExprId{i};f.events[read.value].read=SymbolId{i};f.events[read.value].discarded=DiscardedId{i};
      f.events[read.value].owner=StmtId{i+1};f.events[read.value].entry_evaluation=(i%2==0);
      f.statement_order.push_back({i+1});f.statement_semantics[i+1]=FlowStatement{};
      f.statement_semantics[i+1]->parent=StmtId{0};f.statement_semantics[i+1]->entry_value=ExprId{i};
      f.discarded.push_back({{i+1},ExpressionEvaluation::kInert});f.expressions.push_back(before);f.actions.push_back(FlowAction{before,read,{}});
      Link(f,definition,before);Link(f,before,read);Link(f,read,FlowPoint{3*i+3});
    }
    const auto empty=std::get<FlowDemand>(AnalyzeFlowDemand(f));
    for(auto value:empty.retained)Check(!value);
    for(unsigned kind=0;kind<6;++kind) {
      f.original_exceptions.clear();
      f.original_exception_evaluations.assign(count,std::nullopt);
      for(unsigned i=0;i<count;++i) {
        const FlowPoint input{3*i+1};const ExprId value{i};
        if(kind!=5)f.original_exception_evaluations[i]=kind==1?FlowPoint{3*i+2}:input;
        switch(kind) {
          case 0:f.original_exceptions.push_back(FlowOriginalException{input,f.terminal});break;
          case 1:f.original_exceptions.push_back(FlowExcludedGuardFailure{value,input,f.terminal});break;
          case 2:f.original_exceptions.push_back(FlowExcludedNumberFailure{value,{},f.terminal});break;
          case 3:f.original_exceptions.push_back(FlowIterationException{{0},i,input,f.terminal});break;
          case 4:f.original_exceptions.push_back(FlowForwardedException{input,f.terminal,{i},{0},{0}});break;
          case 5:f.original_exceptions.push_back(FlowExcludedResourceFailure{});break;
        }
      }
      TreeCheckBudget index({});
      IndexOriginalEvaluationDemand(f,index);
      Check(f.original_evaluation_demand.empty()==(kind==5));
      for(auto value:f.original_evaluation_demand)Check(value);
      const auto demand=std::get<FlowDemand>(AnalyzeFlowDemand(f));
      for(auto value:demand.retained)Check(bool(value)==(kind!=5));
      for(auto value:demand.definitions)Check(bool(value)==(kind!=5));
      const auto statements=std::get<FlowStatements>(AnalyzeFlowStatements(f));
      Check(statements.observations[0].Inert()==(kind==5));
      Check(statements.residuals[0].Inert()==(kind==5));
      for(unsigned i=0;i<count;++i) {
        Check(statements.observations[i+1].Inert()==(kind==5));
        Check(statements.residuals[i+1].Inert()==(kind==5||i%2==0));
      }
      const auto elisions=std::get<DefinitionElisions>(PlanDefinitionElisions(f,demand));
      Check(elisions.statements.size()==(kind==5?count:0));
      Check(std::holds_alternative<FlowDemand>(AnalyzeFlowDemand(f,{demand.allocated_bytes,demand.work})));
      Check(std::get<TreeStructureError>(AnalyzeFlowDemand(f,{demand.allocated_bytes,demand.work-1}))==TreeStructureError::kWorkLimit);
      Check(std::get<TreeStructureError>(AnalyzeFlowDemand(f,{demand.allocated_bytes-1,demand.work}))==TreeStructureError::kResourceLimit);
      if(kind==0){if(count==400||count==800)Check(demand.work<3*previous);previous=demand.work;}
      f.original_exception_evaluations.clear();
      TreeCheckBudget cleared({});IndexOriginalEvaluationDemand(f,cleared);
      const auto without_occurrences=std::get<FlowDemand>(AnalyzeFlowDemand(f));
      for(auto value:without_occurrences.retained)Check(!value);
    }
  }
}
