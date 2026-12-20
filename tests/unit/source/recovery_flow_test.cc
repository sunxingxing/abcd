// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/binding_normalization.h"
#include "../../../src/source/recovery_changes.h"
#include "../../../src/source/recovery_flow.h"
#include "../../../src/source/binding_interference.h"
#include "../../../src/source/storage_coalescing.h"
#include "../../../src/source/flow_definitions.h"
#include "../../../src/source/flow_definition_index.h"
#include "../../../src/source/flow_constants.h"
#include "../../../src/source/flow_copies.h"
#include "../../../src/source/flow_statements.h"
#include "../../../src/source/flow_cycles.h"
#include "../../../src/source/recovery_schedule.h"
#include "../../../src/source/recovery_worklist.h"
#include "../../../src/source/recovery_progress.h"
#include "../../../src/source/recovery_scratch.h"
#include "../../../src/source/live_bindings.h"
#include "../../../src/source/source_names.h"
#include "../../../src/source/source_name_retirement.h"
#include <bit>
#include <limits>
#include <memory>
#include "../../../src/source/definition_elision.h"
#include "../../../src/source/flow_dominance.h"
#include "../../../src/source/flow_initialization_cuts.h"
#include "../../../src/source/flow_motion.h"
#include "../../../src/source/flow_next_anchors.h"
#include <functional>
#include "../../../src/source/binding_initializer.h"
#include <array>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <tuple>
using namespace abcd;
using namespace abcd::source;
namespace {
void Check(bool condition,std::source_location at=std::source_location::current()) {
  if(!condition){std::cerr<<"recovery flow check "<<at.line()<<'\n';std::abort();}
}
void Link(RecoveryFlow& flow,unsigned from,unsigned to) {
  flow.edges.push_back({{from},{to},FlowCompletion::kNormal,flow.events[to].incoming,flow.events[from].outgoing});
  flow.events[to].incoming=flow.events[from].outgoing=flow.edges.size()-1;
}
void CapturedValues() {
  // Independent scalar execution: read old x, reset its unit, initialize x
  // from the retained value. A dead destination must not demand the old x.
  for(bool live_read:{false,true})for(bool old_value:{false,true})for(bool reverse:{false,true}) {
    RecoveryFlow flow{};flow.events.resize(6);flow.bindings.resize(1);
    flow.bindings[0].kind=BindingKind::kLocal;flow.bindings[0].exposure=FlowBindingExposure::kPrivate;
    const auto point=[&](unsigned i){return FlowPoint{reverse?5-i:i};};flow.entry=point(0);
    flow.bindings[0].allocation=point(2);
    flow.events[point(1).value].kind=FlowEventKind::kCopyInput;flow.events[point(1).value].read=SymbolId{0};
    std::vector<FlowDefinitionValue> values;
    if(old_value) {
      flow.events[point(0).value].definition=FlowDefinitionId{0};
      flow.definitions.push_back({point(0),{0},FlowDefinitionKind::kAssignment});
      values.push_back(FlowPrimitiveValue{IntegerLiteral{42},PrimitiveId{0}});
    }
    flow.events[point(3).value].definition=FlowDefinitionId{static_cast<std::uint32_t>(flow.definitions.size())};
    const auto copied=flow.definitions.size();
    flow.definitions.push_back({point(3),{0},FlowDefinitionKind::kIterationCopy});
    flow.definitions.back().input=FlowCapturedValue{point(1),{0}};values.push_back(*flow.definitions.back().input);
    if(live_read){flow.events[point(4).value].read=SymbolId{0};flow.references.push_back({point(4),{0},FlowReferenceKind::kRead,ExprId{0}});}
    // A later, otherwise dead store prevents an all-definition invariant;
    // the read must receive the earlier captured value contextually.
    flow.events[point(5).value].definition=FlowDefinitionId{static_cast<std::uint32_t>(flow.definitions.size())};
    flow.definitions.push_back({point(5),{0},FlowDefinitionKind::kAssignment});
    values.push_back(FlowPrimitiveValue{IntegerLiteral{43},PrimitiveId{1}});
    for(unsigned i=0;i<5;++i)Link(flow,point(i).value,point(i+1).value);
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    const auto demand=std::get<FlowDemand>(AnalyzeFlowDemand(flow));
    Check(bool(live.live_definitions[copied])==live_read);Check(bool(demand.definitions[copied])==live_read);
    if(old_value){Check(bool(live.live_definitions.front())==live_read);Check(bool(demand.definitions.front())==live_read);}
    const std::array<FlowValueEquation,1> equations{FlowBindingValue{{0}}};
    const std::array<std::uint8_t,1> completed{1};const std::array<TreeLiteral,2> primitives{IntegerLiteral{42},IntegerLiteral{43}};
    const auto constants=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,values,FlowValueEquations{equations,{},{},completed,{}},primitives,{}));
    Check(constants.reads.size()==std::size_t(live_read&&old_value));
    if(!constants.reads.empty())Check(constants.reads[0].primitive==PrimitiveId{0});
    const auto definitions=std::get<FlowDefinitions>(AnalyzeFlowDefinitions(flow,live));
    const auto seen=std::count_if(definitions.reads.begin(),definitions.reads.end(),[&](const auto& read){return read.point==point(1);});
    Check(seen==unsigned(live_read&&old_value));
    // Moving the input to the post-allocation commit must lose the old value.
    flow.definitions[copied].input=FlowCapturedValue{point(3),{0}};values[copied]=*flow.definitions[copied].input;
    const auto changed=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    Check(std::get<FlowConstants>(AnalyzeFlowConstants(flow,changed,values,FlowValueEquations{equations,{},{},completed,{}},primitives,{})).reads.empty());
  }
  // The captured value survives a write to its former parameter root, but
  // replacing it by a CURRENT read of that parameter would change behavior.
  RecoveryFlow flow{};flow.events.resize(6);flow.bindings.resize(3);
  flow.bindings[0].kind=BindingKind::kParameter;flow.bindings[0].stable_entry=true;
  for(unsigned i:{1U,2U}){flow.bindings[i].kind=BindingKind::kLocal;flow.bindings[i].exposure=FlowBindingExposure::kPrivate;}
  flow.definitions={{{0},{0},FlowDefinitionKind::kParameter},{{1},{1},FlowDefinitionKind::kAssignment,SymbolId{0}},
      {{3},{0},FlowDefinitionKind::kAssignment},{{4},{2},FlowDefinitionKind::kIterationCopy}};
  for(unsigned i=0;i<flow.definitions.size();++i)flow.events[flow.definitions[i].point.value].definition=FlowDefinitionId{i};
  flow.events[2].kind=FlowEventKind::kCopyInput;flow.events[2].read=SymbolId{1};
  flow.definitions[3].input=FlowCapturedValue{{2},{1}};
  flow.events[5].read=SymbolId{2};flow.references={{{5},{2},FlowReferenceKind::kRead,ExprId{0}},{{2},{1},FlowReferenceKind::kRead,ExprId{1}}};
  for(unsigned i=0;i<5;++i)Link(flow,i,i+1);
  const std::array<FlowValueEquation,2> equations{FlowBindingValue{{2}},FlowBindingValue{{1}}};const std::array<std::uint8_t,2> completed{1,1};
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
  const auto copies=std::get<FlowCopies>(AnalyzeFlowCopies(flow,live,FlowValueEquations{equations,{},{},completed,{}}));
  Check(copies.reads.size()==1&&copies.reads[0].expression==ExprId{1}&&copies.reads[0].source==SymbolId{0});
}
class TestRecoverySchedule : public RecoverySchedule {
 public:
  using RecoverySchedule::Commit;
  void Start(RecoveryPass pass){RecoverySchedule::Start(pass);outputs_=WritableDomains(pass);}
  bool Commit(){return RecoverySchedule::Commit(outputs_);}
 private:
  RecoveryDomains outputs_;
};
void ActualRecoveryChanges() {
  for(unsigned count:{1U,200U,201U,400U,800U})for(bool reverse:{false,true}) {
    BindingInitializers plan;plan.read_literals.resize(count);
    RecoveryChanges changes;TestRecoverySchedule schedule;
    schedule.Start(RecoveryPass::kConstants);unsigned commits=0;
    const auto commit=[&]{commits+=schedule.Commit(changes.Domains());};
    for(unsigned at=0;at<count;++at) {
      const ExprId expression{reverse?count-at-1:at};
      Check(changes.Write<RecoveryField::kReadLiterals>(plan,expression,PrimitiveId{0},commit));
    }
    Check(commits==1&&schedule.Revision().value==1&&schedule.Finish());
    Check(changes.Entries().size()==count);
    Check(changes.Domains().Intersects({RecoveryDomain::kValues}));
    Check(!changes.Domains().Intersects({RecoveryDomain::kStorage,RecoveryDomain::kGrammar}));
    for(const auto& change:changes.Entries()) {
      Check(change.field==RecoveryField::kReadLiterals);
      Check(std::holds_alternative<std::monostate>(change.before));
      Check(std::get<PrimitiveId>(change.after)==PrimitiveId{0});
      Check(plan.read_literals[std::get<ExprId>(change.site).value]==PrimitiveId{0});
    }
    changes.Clear();schedule.Start(RecoveryPass::kConstants);
    for(unsigned i=0;i<count;++i)
      Check(!changes.Write<RecoveryField::kReadLiterals>(plan,ExprId{i},PrimitiveId{0},commit));
    Check(changes.Empty()&&changes.Domains().Empty()&&commits==1&&!schedule.Finish());
    schedule.Start(RecoveryPass::kConstants);Check(schedule.AlreadyStable());Check(!schedule.Finish());
    // The publisher owns invalidation timing: the callback still sees the old
    // plan and the complete typed old/new edit before the successful write.
    changes.Clear();schedule.Start(RecoveryPass::kConstants);
    bool observed=false;
    changes.Write<RecoveryField::kReadLiterals>(plan,ExprId{0},PrimitiveId{1},[&]{
      observed=true;Check(plan.read_literals[0]==PrimitiveId{0});
      Check(std::get<PrimitiveId>(changes.Entries()[0].before)==PrimitiveId{0});
      Check(std::get<PrimitiveId>(changes.Entries()[0].after)==PrimitiveId{1});
      Check(schedule.Commit(changes.Domains()));
    });
    Check(observed&&schedule.Finish()&&plan.read_literals[0]==PrimitiveId{1});
  }
}
void ProgressWitnesses() {
  using Field=RecoveryField;
  const auto rejects=[](auto action) {
    try{action();Check(false);}catch(TreeStructureError error){Check(error==TreeStructureError::kOwnership);}
  };
  for(unsigned count:{1U,200U,201U,400U,800U})for(bool reverse:{false,true}) {
    RecoveryProgress progress(count,count,count+1);
    const auto expression=[&](unsigned i){return ExprId{reverse?count-1-i:i};};
    const auto statement=[&](unsigned i){return StmtId{reverse?count-1-i:i};};
    for(unsigned i=0;i<count;++i) {
      const std::array edits{
          RecoveryChange{Field::kReplacements,expression(i),std::monostate{},ExprId{0}},
          RecoveryChange{Field::kOmissions,statement(i),std::uint8_t{0},std::uint8_t{1}},
          RecoveryChange{Field::kStorage,SymbolId{i+1},std::monostate{},SymbolId{i}}};
      progress.Accept(edits,false);
    }
    // Representative rewriting within an existing class is not fresh progress.
    const std::array canonical{RecoveryChange{Field::kStorage,SymbolId{count},SymbolId{count-1},SymbolId{0}}};
    rejects([&]{progress.Accept(canonical,false);});
    const std::array reused{RecoveryChange{Field::kReplacements,expression(0),std::monostate{},ExprId{0}}};
    rejects([&]{progress.Accept(reused,false);});
    const std::array resurrected{RecoveryChange{Field::kOmissions,statement(0),std::uint8_t{1},std::uint8_t{0}}};
    rejects([&]{progress.Accept(resurrected,false);});
  }
  // No accepted edit needs a column yet. Invalid IDs must still fail as
  // ownership errors before attempting to allocate, including self joins.
  RecoveryProgress idle(2, 2, 2, std::pmr::null_memory_resource());
  idle.Accept({}, false);
  const std::array invalid{RecoveryChange{Field::kStorage,SymbolId{2},std::monostate{},SymbolId{2}}};
  rejects([&]{idle.Accept(invalid, false);});
  const std::array missing{RecoveryChange{Field::kReadSources,ExprId{2},std::monostate{},SymbolId{1}}};
  rejects([&]{idle.Accept(missing, false);});
  Check(idle.Witnesses() == 0);
  RecoveryProgress progress(2,2,2);
  const std::array value{RecoveryChange{Field::kReadSources,ExprId{0},std::monostate{},SymbolId{1}}};
  progress.Accept(value,false);
  const std::array oscillation{RecoveryChange{Field::kReadSources,ExprId{0},SymbolId{1},SymbolId{0}}};
  rejects([&]{progress.Accept(oscillation,false);});
  const std::array metadata{RecoveryChange{Field::kDeclarationSites,SymbolId{0},std::monostate{},RecoveryDeclarationSite{{0},{1}}}};
  rejects([&]{progress.Accept(metadata,false);});
  progress.Accept({},false);
  const std::array grammar{RecoveryChange{Field::kLoopDeclarations,StmtId{0},std::monostate{},std::uint32_t{0}}};
  rejects([&]{progress.Accept(grammar,false);});
  progress.Accept(grammar,true);
}
void DependencyWorklist() {
  using Pass=RecoveryPass;using D=RecoveryDomain;
  for(const auto stage:{RecoveryStage::kValues,RecoveryStage::kStorage,RecoveryStage::kReadValues}) {
    RecoveryWorklist queue(stage);std::vector<Pass> initial;
    while(const auto next=queue.Next())initial.push_back(*next);
    for(const auto pass:initial)Check(RecoveryPassAllowed(pass,stage));
    Check(std::ranges::find(initial,Pass::kBindings)==initial.end());
    queue.Changed({});Check(!queue.Next());
    for(const auto domain:{D::kValues,D::kExecution,D::kDefinitions,D::kStorage,D::kNames,D::kGrammar}) {
      for(unsigned repeat=0;repeat<201;++repeat)queue.Changed({domain});
      std::vector<Pass> actual,expected;
      while(const auto next=queue.Next())actual.push_back(*next);
      for(const auto pass:initial)if(ReadDomains(pass).Intersects({domain}))expected.push_back(pass);
      Check(actual==expected); // Exact domains, bounded deduplication, priority.
    }
  }
  // A tiny independent chaotic scheduler reaches a finite fact closure in
  // either scan order. The production queue must revisit A after B enables it;
  // omitting change notification is an executable negative, not an assertion
  // about the implementation's own pending bits.
  const auto transfer=[](Pass pass,unsigned state) {
    switch(pass) {
      case Pass::kConstants:return state|1U;
      case Pass::kAliases:return state|((state&1U)?2U:0U)|((state&4U)?8U:0U);
      case Pass::kStoredResults:return state|((state&2U)?4U:0U);
      default:return state;
    }
  };
  for(unsigned seed=0;seed<16;++seed) {
    unsigned oracle=seed;
    for(bool reverse:{false,true}) {
      unsigned state=seed;
      std::array order{Pass::kStoredResults,Pass::kConstants,Pass::kAliases};
      if(reverse)std::ranges::reverse(order);
      for(;;) {const auto before=state;for(const auto pass:order)state=transfer(pass,state);if(state==before)break;}
      if(!reverse)oracle=state;else Check(state==oracle);
    }
    for(bool notify:{false,true}) {
      RecoveryWorklist queue(RecoveryStage::kValues);unsigned state=seed;
      while(const auto pass=queue.Next()) {
        const auto next=transfer(*pass,state);
        if(next!=state&&notify)queue.Changed(*pass==Pass::kConstants?RecoveryDomains{D::kValues}:RecoveryDomains{D::kExecution});
        state=next;
      }
      if(notify)Check(state==oracle);
      else if(seed==0)Check(state!=oracle);
    }
  }
  {
    RecoveryWorklist queue(RecoveryStage::kValues);unsigned derived=0;
    while(const auto pass=queue.Next())if(*pass==Pass::kConstants&&derived<201) {
      ++derived;queue.Changed({D::kValues});
    }
    Check(derived==201); // A producer is also a consumer of its changed input.
  }
  {
    RecoveryWorklist queue(RecoveryStage::kValues);std::vector<Pass> visited;
    const std::array consumers{Pass::kDeadDefinitions,Pass::kInertOperands,Pass::kInertStatements,
        Pass::kStoredResults,Pass::kConstants,Pass::kDeclarations,Pass::kAliases};
    // All earlier consumers keep receiving new work. A circular queue must
    // still reach every initially pending consumer once before repeating one.
    for(unsigned i=0;i<consumers.size();++i) {
      const auto pass=queue.Next();Check(pass.has_value());
      Check(std::ranges::find(consumers,*pass)!=consumers.end());
      Check(std::ranges::find(visited,*pass)==visited.end());visited.push_back(*pass);
      queue.Changed({D::kValues});
    }
  }
}
void SemanticBackEdges() {
  using Pass=RecoveryPass;using Barrier=RecoveryBarrier;using D=RecoveryDomain;
  const auto transfer=[](Pass pass,unsigned state) {
    switch(pass) {
      case Pass::kStorage:return state|1U;
      case Pass::kBindingValues:return state|((state&1U)?2U:0U);
      case Pass::kStatementValues:return state|((state&2U)?16U:0U);
      case Pass::kConstants:return state|((state&16U)?32U:0U);
      case Pass::kAliases:return state|((state&32U)?64U:0U);
      default:return state;
    }
  };
  unsigned oracle=0;
  for(;;){const auto before=oracle;for(const auto pass:{Pass::kAliases,Pass::kConstants,Pass::kStatementValues,Pass::kBindingValues,Pass::kStorage})oracle=transfer(pass,oracle);if(before==oracle)break;}
  for(bool backedge:{false,true}) {
    RecoverySchedule schedule;std::optional<RecoveryWorklist> queue;unsigned state=0,reopened=0;
    const auto run=[&](Pass pass) {
      schedule.Start(pass);
      if(schedule.AlreadyStable()){Check(!schedule.Finish());return;}
      const auto next=transfer(pass,state);const RecoveryDomains domains{D::kValues};
      if(next!=state){Check(schedule.Commit(domains));state=next;}
      const bool changed=schedule.Finish();if(changed&&queue)queue->Changed(domains);
    };
    const auto stage=[&] {
      queue.emplace(schedule.CurrentStage());
      for(;;) {
        if(const auto pass=queue->Next()) {
          while(const auto dependency=schedule.Prerequisite(*pass))run(*dependency);
          run(*pass);
        } else if(const auto dependency=schedule.Prerequisite(Barrier::kDemand))run(*dependency);
        else break;
      }
      queue.reset();
    };
    const auto reach=[&](Barrier barrier){while(const auto dependency=schedule.Prerequisite(barrier))run(*dependency);schedule.Arrive(barrier);};
    for(;;) {
      stage();reach(Barrier::kStorage);stage();reach(Barrier::kReadValues);stage();
      if(!backedge||!schedule.ReopenSemanticInputs())break;
      ++reopened;
    }
    if(backedge){Check(state==oracle&&reopened==1);Check(!schedule.ReopenSemanticInputs());}
    else Check(state!=oracle);
    reach(Barrier::kGrammar);
    Check(!RecoveryPassAllowed(Pass::kDeclarations,schedule.CurrentStage()));
    schedule.Start(Pass::kDeclarationKinds);schedule.RequireFact(RecoveryFact::kFlow);Check(!schedule.Finish());
  }
  Check(RecoveryPassAllowed(Pass::kDeclarations,RecoveryStage::kValues));
  for(const auto stage:{RecoveryStage::kStorage,RecoveryStage::kReadValues})
    Check(!RecoveryPassAllowed(Pass::kDeclarations,stage));
}
void DomainStableAttempts() {
  TestRecoverySchedule schedule;
  for(const auto pass:{RecoveryPass::kDeadDefinitions,RecoveryPass::kBindings}) {
    schedule.Start(pass);Check(!schedule.Finish());
  }
  schedule.EnterStorage();
  schedule.Start(RecoveryPass::kStoredResults);Check(!schedule.Finish());
  schedule.Start(RecoveryPass::kStorage);
  const auto old=schedule.Revision();
  Check(schedule.Commit({RecoveryDomain::kGrammar}));Check(schedule.Finish());
  schedule.Start(RecoveryPass::kStoredResults);Check(schedule.AlreadyStable());Check(!schedule.Finish());
  bool stale=false;try{schedule.RequireCurrent(old);}catch(TreeStructureError){stale=true;}Check(stale);
  schedule.Start(RecoveryPass::kStorage);
  Check(schedule.Commit({RecoveryDomain::kDefinitions}));Check(schedule.Finish());
  schedule.Start(RecoveryPass::kStoredResults);Check(!schedule.AlreadyStable());Check(!schedule.Finish());
  schedule.Start(RecoveryPass::kStorage);
  Check(schedule.Commit({RecoveryDomain::kGrammar}));
  Check(!schedule.Commit({RecoveryDomain::kGrammar,RecoveryDomain::kNames}));Check(schedule.Finish());
  schedule.Start(RecoveryPass::kStoredResults);Check(!schedule.AlreadyStable());Check(!schedule.Finish());
  bool empty=false;schedule.Start(RecoveryPass::kStorage);
  try{(void)schedule.Commit({});}catch(TreeStructureError){empty=true;}
  Check(empty&&!schedule.Finish());
}
void BindingMapNormalization() {
  constexpr unsigned size=3,choices=size+1;
  unsigned cases=1;for(unsigned i=0;i<size*2;++i)cases*=choices;
  for(unsigned encoded=0;encoded<cases;++encoded) {
    std::vector<std::optional<SymbolId>> aliases(size),storage(size);auto code=encoded;
    for(auto* values:{&aliases,&storage})for(auto& value:*values) {
      const auto option=code%choices;code/=choices;if(option)value=SymbolId{option-1};
    }
    std::array<SymbolId,size> expected{};bool valid=true;
    // Small independent oracle walks each binding separately. Production
    // must share traversal; this deliberately slow reference need not do so.
    for(unsigned i=0;i<size;++i) {
      SymbolId at{i};std::array<bool,size> seen{};
      for(;;) {
        if(seen[at.value]){valid=false;break;}seen[at.value]=true;
        auto target=aliases[at.value];if(!target||*target==at)target=storage[at.value];
        if(!target||*target==at){expected[i]=at;break;}at=*target;
      }
    }
    try {
      const auto normalized=NormalizeBindingProjection(size,aliases,storage);Check(valid);
      const auto& a=normalized?normalized->aliases:aliases;const auto& b=normalized?normalized->storage:storage;
      const BindingProjection projected{a,b,{}};
      for(unsigned i=0;i<size;++i)Check(projected.Storage({i})==expected[i]);
      Check(!NormalizeBindingProjection(size,a,b));
    }catch(TreeStructureError error){Check(!valid&&error==TreeStructureError::kOwnership);}
  }
  for(unsigned count:{1U,200U,201U,400U,800U})for(bool reverse:{false,true}) {
    std::vector<std::optional<SymbolId>> aliases(count),storage(count);
    const auto id=[&](unsigned i){return SymbolId{reverse?count-i-1:i};};
    for(unsigned i=0;i+1<count;++i)(i%2?aliases:storage)[id(i).value]=id(i+1);
    const auto normalized=NormalizeBindingProjection(count,aliases,storage);
    const BindingProjection projected{normalized?normalized->aliases:aliases,normalized?normalized->storage:storage,{}};
    for(unsigned i=0;i<count;++i)Check(projected.Storage(id(i))==id(count-1));
  }
  std::cout<<"independent binding map forests "<<cases<<'\n';
}
void AllocationOrdering() {
  using L=analysis::LanguageEffect;using X=analysis::ExceptionalCompletion;
  for(auto extra:{L::kNone,L::kHeapRead,L::kHeapWrite,L::kLexicalWrite,L::kUserCode})
    for(bool throws:{false,true})for(bool read:{false,true})for(bool definition:{false,true}) {
      RecoveryFlow flow{};flow.events.resize(4);flow.entry={0};flow.terminal={3};
      flow.events[0].read=SymbolId{0};flow.events[2].read=SymbolId{0};
      auto& event=flow.events[1];event.kind=FlowEventKind::kEvaluation;
      event.effects=SourceEffects{L::kAllocation|extra,L::kNone,throws?X::kMayThrow:X::kImpossible};
      event.effect=event.effects->Evaluation();
      if(read)event.read=SymbolId{0};
      if(definition)event.definition=FlowDefinitionId{0};
      for(unsigned i=0;i<3;++i)Link(flow,i,i+1);
      const auto ordered=extra!=L::kNone||throws||read||definition;
      const auto motion=std::get<FlowMotion>(AnalyzeFlowMotion(flow));
      Check(event.effect==ExpressionEvaluation::kRequired); // Identity is retained.
      Check(motion.next[0]==FlowPoint{ordered?1U:2U});
      Check(motion.previous[2]==FlowPoint{ordered?1U:0U});
      event.effects.reset(); // Missing intrinsic proof cannot erase an opaque event.
      Check(std::get<FlowMotion>(AnalyzeFlowMotion(flow)).next[0]==FlowPoint{1});
    }
}
void UniversalObservations() {
  for(unsigned edges=0;edges<512;++edges)for(unsigned observed=0;observed<8;++observed) {
    RecoveryFlow flow{};flow.events.resize(3);
    for(unsigned i=0;i<3;++i)if(observed&(1U<<i)) {
      if(i==0)flow.events[i].read=SymbolId{0};
      else if(i==1)flow.events[i].definition=FlowDefinitionId{0};
      else flow.events[i].effect=ExpressionEvaluation::kRequired;
    }
    for(unsigned i=0;i<9;++i)if(edges&(1U<<i)) {
      Link(flow,i/3,i%3);flow.edges.back().completion=i%2?FlowCompletion::kThrow:FlowCompletion::kResumeNext;
    }
    const auto result=std::get<FlowMotion>(AnalyzeFlowMotion(flow));
    std::array<bool,3> reachable{};reachable[0]=true;
    for(unsigned round=0;round<3;++round)for(const auto& edge:flow.edges)
      if(reachable[edge.from.value])reachable[edge.to.value]=true;
    // Independent path enumeration stops at the first observation/sink.
    // Repeating an unobserved node is an infinite-path counterexample.
    std::function<std::optional<unsigned>(unsigned,unsigned)> walk;
    const auto successors=[&](unsigned node,unsigned path)->std::optional<unsigned> {
      std::optional<unsigned> answer;bool seen=false;
      for(const auto& edge:flow.edges)if(edge.from.value==node) {
        const auto next=walk(edge.to.value,path);if(!next)return {};
        if(seen&&answer!=next)return {};answer=next;seen=true;
      }
      return answer;
    };
    walk=[&](unsigned node,unsigned path)->std::optional<unsigned> {
      if((observed&(1U<<node)) || !flow.events[node].outgoing)return node;
      if(path&(1U<<node))return {};
      return successors(node,path|(1U<<node));
    };
    for(unsigned i=0;i<3;++i) {
      const auto expected=successors(i,0);
      Check(result.next[i]==(expected?std::optional{FlowPoint{*expected}}:std::nullopt));
    }
    const auto predecessors=[&](unsigned node,unsigned path)->std::optional<unsigned> {
      std::optional<unsigned> answer;bool seen=false;
      for(const auto& edge:flow.edges)if(edge.to.value==node && reachable[edge.from.value]) {
        const auto next=walk(edge.from.value,path);if(!next)return {};
        if(seen&&answer!=next)return {};answer=next;seen=true;
      }
      return answer;
    };
    walk=[&](unsigned node,unsigned path)->std::optional<unsigned> {
      if(node==0 || (observed&(1U<<node)))return node;
      if(path&(1U<<node))return {};
      return predecessors(node,path|(1U<<node));
    };
    for(unsigned i=0;i<3;++i) {
      const auto expected=reachable[i]?predecessors(i,0):std::nullopt;
      Check(result.previous[i]==(expected?std::optional{FlowPoint{*expected}}:std::nullopt));
    }
  }
  for(unsigned size:{200U,201U,400U,800U,1600U}) {
    RecoveryFlow flow{};flow.events.resize(size);
    for(unsigned i=1;i<size;++i)Link(flow,i-1,i);
    flow.events.back().effect=ExpressionEvaluation::kRequired;
    const auto result=std::get<FlowMotion>(AnalyzeFlowMotion(flow));
    for(unsigned i=0;i+1<size;++i)Check(result.next[i]==FlowPoint{size-1});
    for(unsigned i=1;i<size;++i)Check(result.previous[i]==FlowPoint{0});
    Check(!result.previous[0]);
    Check(!result.next.back());
    Link(flow,size/2,0);
    Check(!std::get<FlowMotion>(AnalyzeFlowMotion(flow)).next[0]);
  }
}
void OrderedSnapshotOperands() {
  for (unsigned count : {2U, 3U, 200U, 201U, 400U}) {
    for (bool reversed_ids : {false, true}) {
      const auto size = 5 * count + 2;
      const auto point = [&](unsigned index) { return FlowPoint{reversed_ids ? size - 1 - index : index}; };
      RecoveryFlow flow{};
      flow.events.resize(size);
      std::vector<FlowSnapshotOperand> operands;
      const auto thrown = point(size - 1);
      for (unsigned i = 0; i < count; ++i) {
        const auto entry = point(i * 4);
        const auto value = point(i * 4 + 1);
        const auto commit = point(i * 4 + 2);
        const auto read = point(4 * count + i);
        flow.statements.push_back(entry);
        flow.expressions.push_back(value);
        flow.normal_exits.push_back(commit);
        flow.events[value.value].owner = StmtId{i};
        flow.events[value.value].effect = ExpressionEvaluation::kRequired;
        flow.events[commit.value].definition = FlowDefinitionId{i};
        flow.definitions.push_back({commit, SymbolId{i}, FlowDefinitionKind::kInitializer});
        flow.events[read.value].read = SymbolId{i};
        flow.events[read.value].read_completion = FlowReadCompletion::kInitialized;
        operands.push_back({StmtId{i}, ExprId{i}, commit, read, {thrown, {}}});
        Link(flow, value.value, thrown.value);
        flow.edges.back().completion = FlowCompletion::kThrow;
      }
      for (unsigned i = 0; i + 2 < size; ++i)
        Link(flow, point(i).value, point(i + 1).value);
      flow.bindings.resize(count + 1);
      auto& receiver = flow.bindings.back();
      receiver.kind = BindingKind::kParameter;
      receiver.stable_entry = true;
      const auto proves = [&] {
        std::vector<std::uint8_t> visits(size);
        std::vector<std::optional<FlowPoint>> writes(flow.bindings.size());
        return ProveSnapshotOperandOrder(flow, operands, visits, writes);
      };
      Check(proves());
      // A receiver read before the first key can commute with snapshots only
      // while it is initialized, immutable and free of observable effects.
      auto& base = flow.events[point(4 * count - 1).value];
      base.read = SymbolId{count};
      base.read_completion = FlowReadCompletion::kInitialized;
      Check(proves());
      receiver.stable_entry = false;
      Check(!proves());
      receiver.kind = BindingKind::kCompilerTemporary;
      receiver.exposure = FlowBindingExposure::kPrivate;
      Check(proves());
      flow.definitions.push_back({point(1), SymbolId{count}, FlowDefinitionKind::kAssignment});
      flow.events[point(1).value].definition = FlowDefinitionId{count};
      Check(!proves());
      flow.events[point(1).value].definition = {};
      base.read_completion = FlowReadCompletion::kUnproved;
      Check(!proves());
      base.read_completion = FlowReadCompletion::kInitialized;
      base.effect = ExpressionEvaluation::kRequired;
      Check(!proves());
      base.effect = ExpressionEvaluation::kInert;
      Check(proves());
      std::swap(operands[0].read, operands[1].read);
      Check(!proves());
      std::swap(operands[0].read, operands[1].read);
      flow.events[point(3).value].effect = ExpressionEvaluation::kRequired;
      Check(!proves());
      flow.events[point(3).value].effect = ExpressionEvaluation::kInert;
      flow.events[operands[0].read.value].read_completion = FlowReadCompletion::kUnproved;
      Check(!proves());
      flow.events[operands[0].read.value].read_completion = FlowReadCompletion::kInitialized;
      operands[0].exceptions.thrown = point(size - 2);
      Check(!proves());
      operands[0].exceptions.thrown = thrown;
      Link(flow, point(0).value, operands.back().read.value);
      Check(!proves());
    }
  }
}
void InitializationBlockReuse() {
  for (bool reverse : {false, true}) for (bool split_base : {false, true}) {
    RecoveryFlow flow{};
    flow.events.resize(7);
    const auto point = [&](unsigned i) { return FlowPoint{reverse ? 6 - i : i}; };
    flow.entry = point(0);
    flow.terminal = point(5);
    const auto link = [&](unsigned from, unsigned to) { Link(flow, point(from).value, point(to).value); };
    link(0, 1);
    link(0, 2);
    link(1, 3);
    link(2, 3);
    link(3, 4);
    link(4, 5);
    flow.bindings = {{BindingKind::kCompilerTemporary, FlowBindingExposure::kPrivate, StmtId{0}}};
    flow.definitions.push_back({point(1), {0}, FlowDefinitionKind::kUndefined, {}, {}, StmtId{0}});
    flow.events[point(1).value].definition = FlowDefinitionId{0};
    flow.references.push_back({point(1), {0}, FlowReferenceKind::kRead, ExprId{0}});
    auto& scopes = flow.scopes.emplace();
    scopes.events.resize(flow.events.size());
    scopes.loop_events.resize(flow.events.size());
    RecoveryTopology topology;
    const auto compare = [&] {
      const auto cold = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(flow));
      const auto warm = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(flow, nullptr, &topology));
      Check(warm.states == cold.states && warm.observations == cold.observations);
      Check(warm.clauses.size() == cold.clauses.size());
      for (std::size_t i = 0; i < cold.clauses.size(); ++i) {
        const auto& a = cold.clauses[i];
        const auto& b = warm.clauses[i];
        Check(a.input == b.input && a.target == b.target && a.completion == b.completion);
      }
      return warm.states;
    };
    // A cut at the definition needs no block map. The same topology
    // acquires one lazily when a read moves beyond a bypass.
    Check(compare() == 0 && topology.Index() && topology.Blocks().empty());
    flow.references.front().point = point(5);
    auto& lexical = scopes.events[point(4).value];
    auto& loop = scopes.loop_events[point(4).value];
    if (split_base) lexical.after = IncomingScope{};
    const auto base = compare();
    Check(base > 0 && topology.Blocks().size() == flow.events.size());
    const auto* rows = topology.Blocks().data();
    Check(!rows[point(6).value].block);
    Check(rows[point(5).value].offset == (split_base ? 0U : 2U));
    Check(compare() == base);
    lexical.after = CompletionOnlyScope{};
    const auto joined = compare();
    loop.after = IncomingScope{};
    const auto split = compare();
    Check(split > joined && base == (split_base ? split : joined));
    loop.after = UnmodeledScope{};
    if (split_base) lexical.after = IncomingScope{};
    Check(compare() == base && topology.Blocks().data() == rows);
    if (!split_base) {
      // Changing the reset payload alone leaves every block boundary
      // intact. A cached reset list would miss the new local kill.
      FunctionTree tree{};
      tree.scopes = {{ScopeKind::kBlock, {}}};
      auto& current = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
      current.events.resize(flow.events.size(), {ScopeId{0}, ScopeId{0}});
      flow.bindings[0].lifetime = ScopeBindingLifetime{{0}, point(0), point(5)};
      Check(compare() > 0);
      auto& reset = flow.events[point(4).value];
      const auto prior = reset.kind;
      reset.kind = FlowEventKind::kEnterScope;
      reset.scope = ScopeId{0};
      Check(compare() == 0);
      reset.kind = prior;
      reset.scope.reset();
      Check(compare() > 0 && topology.Blocks().data() == rows);
    }
  }
}
void InitializationOracle() {
  InitializationBlockReuse();
  // A loop and a self edge cannot supply a missing external initializer.
  // Standalone proofs intersect both parallel inputs, whereas the joint
  // program must retain each independently guarded completion.
  for (bool both : {false, true}) for (bool reverse : {false, true}) {
    RecoveryFlow flow{};
    flow.events.resize(6);
    flow.terminal = {5};
    Link(flow, 0, 1);
    Link(flow, 0, 2);
    Link(flow, 1, 3);
    Link(flow, 2, 3);
    Link(flow, 3, 4);
    const auto normal = flow.edges.size() - 1;
    Link(flow, 4, 4);
    Link(flow, 3, 4);
    const auto exceptional = flow.edges.size() - 1;
    flow.edges.back().completion = FlowCompletion::kThrow;
    Link(flow, 4, 3);
    Link(flow, 4, 5);
    flow.bindings = {{BindingKind::kCompilerTemporary, FlowBindingExposure::kPrivate, StmtId{0}}};
    for (unsigned i = 1; i <= (both ? 2U : 1U); ++i) {
      flow.events[i].definition = FlowDefinitionId{i - 1};
      flow.definitions.push_back({{i}, {0}, FlowDefinitionKind::kUndefined, {}, {}, StmtId{0}});
    }
    for (unsigned i : {3U, 4U, 5U})
      flow.references.push_back({{i}, {0}, FlowReferenceKind::kRead, ExprId{i}});
    if (reverse) std::reverse(flow.references.begin(), flow.references.end());
    const auto program = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(flow));
    for (auto id : {normal, exceptional})
      Check(std::count_if(program.clauses.begin(), program.clauses.end(), [&](const auto& clause) {
        return clause.completion && *clause.completion == id;
      }) == 1);
    const auto solved = std::get<FlowInitializations>(AnalyzeFlowInitializations(flow));
    const std::array<LiveBinding, 1> query{{{{5}, {0}}}};
    auto order = std::get<FlowInitializationOrder>(AnalyzeFlowInitializationOrder(flow));
    const auto requested = std::get<FlowInitializations>(
        AnalyzeFlowInitializationQueries(flow, query, std::move(order)));
    for (unsigned i : {3U, 4U, 5U}) Check(solved.Completed({0}, {i}) == both);
    Check(requested.Completed({0}, {5}) == both);
  }
  // The direct generator can precede a reset or follow the query. Another
  // generator in the same block still establishes the current unit.
  for (bool reverse : {false, true}) for (bool late_first : {false, true}) {
    RecoveryFlow flow{};
    flow.events.resize(8);
    const auto point = [&](unsigned i) { return FlowPoint{reverse ? 7 - i : i}; };
    flow.entry = point(0);
    flow.terminal = point(6);
    flow.bindings = {{BindingKind::kLocal, FlowBindingExposure::kPrivate, StmtId{0}}};
    flow.bindings[0].lifetime = ScopeBindingLifetime{{0}, point(0), point(6)};
    FunctionTree tree{};
    tree.scopes = {{ScopeKind::kBlock, {}}};
    auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
    scopes.events.resize(8, {ScopeId{0}, ScopeId{0}});
    for (unsigned i = 0; i < 6; ++i) Link(flow, point(i).value, point(i + 1).value);
    auto& reset = flow.events[point(3).value];
    reset.kind = FlowEventKind::kEnterScope;
    reset.scope = ScopeId{0};
    // The first physical definition is unreachable in both numberings.
    for (unsigned i : {7U, late_first ? 5U : 1U, late_first ? 1U : 5U}) {
      flow.events[point(i).value].definition = FlowDefinitionId{static_cast<unsigned>(flow.definitions.size())};
      flow.definitions.push_back({point(i), {0}, FlowDefinitionKind::kUndefined, {}, {}, StmtId{0}});
    }
    std::vector<LiveBinding> queries;
    for (unsigned i = 0; i < 7; ++i) queries.push_back({point(i), {0}});
    const auto solved = std::get<FlowInitializations>(AnalyzeFlowInitializations(flow, queries));
    for (unsigned i = 0; i < 7; ++i)
      Check(solved.Completed({0}, point(i)) == (i == 1 || i == 2 || i >= 5));
  }
  // Many bindings meet at one block entry. Duplicate references must
  // resolve to the same state even across several index expansions.
  {
    constexpr unsigned count = 257;
    RecoveryFlow flow{};
    flow.events.resize(4);
    flow.terminal = {3};
    Link(flow, 0, 1);
    Link(flow, 0, 2);
    Link(flow, 1, 3);
    Link(flow, 2, 3);
    for (unsigned i = 0; i < count; ++i) {
      flow.bindings.push_back({BindingKind::kCompilerTemporary, FlowBindingExposure::kPrivate, StmtId{i}});
      flow.definitions.push_back({{1}, {i}, FlowDefinitionKind::kInitializer, {}, {}, StmtId{i}});
      flow.references.push_back({{3}, {i}, FlowReferenceKind::kRead, ExprId{i}});
    }
    for (unsigned i = count; i != 0; --i) flow.references.push_back(flow.references[i-1]);
    const auto program = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(flow));
    Check(program.observations.size() == 2 * count && program.states >= count);
    std::vector<bool> seen(program.states);
    for (unsigned i = 0; i < count; ++i) {
      const auto id = std::get<FlowInitializationId>(program.observations[i]);
      Check(id.value < seen.size() && !seen[id.value]);
      seen[id.value] = true;
      Check(program.observations[i] == program.observations[2 * count - 1 - i]);
    }
    const auto solved = std::get<FlowInitializations>(AnalyzeFlowInitializations(flow));
    for (unsigned i = 0; i < count; ++i) Check(!solved.Completed({i}, {3}));

    // An unreachable read has a constant initialization certificate.
    // Keep a second such read after the dynamic roots in the explicit tail.
    flow.events.resize(5);
    const FlowReference fixed{{4}, {0}, FlowReferenceKind::kRead, ExprId{count}};
    flow.references.insert(flow.references.begin(), fixed);
    flow.references.push_back(fixed);
    const auto compact = [&] {
      return std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(
          flow, nullptr, nullptr, nullptr, nullptr, FlowObservationLayout::kInitializedPrefix));
    };
    const auto mixed = compact();
    Check(mixed.initialized_prefix == 1 && mixed.Covers(flow.references.size()));
    Check(mixed.states == program.states);
    for (std::size_t i = 0; i < program.observations.size(); ++i)
      Check(mixed.observations[i] == program.observations[i]);
    Check(std::get<FlowInitializationValue>(mixed.observations.back()) == FlowInitializationValue::kInitialized);
    flow.references.assign(count, fixed);
    const auto uniform = compact();
    Check(uniform.initialized_prefix == count && uniform.Covers(count));
    Check(uniform.observations.empty() && uniform.observations.capacity() == 0);
    Check(!uniform.Covers(count - 1) && !uniform.Covers(count + 1));
    const auto dense = std::get<FlowInitializationProgram>(BuildFlowInitializationProgram(flow));
    Check(dense.initialized_prefix == 0 && dense.observations.size() == count);
  }
  std::size_t cases=0;
  for(unsigned actions=0;actions<64;++actions)for(unsigned mask=0;mask<512;++mask) {
    RecoveryFlow flow{};flow.events.resize(3);flow.bindings={{BindingKind::kLocal,FlowBindingExposure::kPrivate,StmtId{0}}};
    flow.bindings[0].lifetime=ScopeBindingLifetime{{0},{0},{2}};
    // This oracle assumes a known active unit; supply its actual common
    // index. Missing forest metadata has no preservation certificate.
    FunctionTree tree{};tree.scopes={{ScopeKind::kBlock,{}}};
    auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
    scopes.events.resize(3,{ScopeId{0},ScopeId{0}});
    std::array<unsigned,3> action{};auto encoded=actions;
    for(unsigned i=0;i<3;++i) {
      action[i]=encoded%4;encoded/=4;
      if(action[i]==1||action[i]==3) {
        flow.events[i].definition=FlowDefinitionId{static_cast<unsigned>(flow.definitions.size())};
        flow.definitions.push_back({{i},{0},action[i]==1?FlowDefinitionKind::kUndefined:FlowDefinitionKind::kAssignment,{},{},StmtId{0}});
      }
      if(action[i]==2){flow.events[i].kind=FlowEventKind::kEnterScope;flow.events[i].scope=ScopeId{0};}
    }
    for(unsigned i=0;i<9;++i)if(mask&(1U<<i)){Link(flow,i/3,i%3);flow.edges.back().completion=i%2?FlowCompletion::kThrow:FlowCompletion::kResumeNext;}
    std::array<bool,3> reached{true,false,false};bool changed=true;
    while(changed){changed=false;for(const auto& edge:flow.edges)if(reached[edge.from.value]&&!reached[edge.to.value]){reached[edge.to.value]=true;changed=true;}}
    std::array<bool,3> uninitialized{};changed=true;
    while(changed) {
      changed=false;
      for(unsigned i=0;i<3;++i)if(reached[i]) {
        bool incoming=i==0;
        for(const auto& edge:flow.edges)if(edge.to.value==i&&reached[edge.from.value])incoming|=uninitialized[edge.from.value];
        const bool value=action[i]==1?false:action[i]==2?true:incoming;
        if(value!=uninitialized[i]){uninitialized[i]=value;changed=true;}
      }
    }
    const std::array<LiveBinding,3> queries{LiveBinding{{0},{0}},LiveBinding{{1},{0}},LiveBinding{{2},{0}}};
    const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow,queries));
    for(unsigned i=0;i<3;++i)Check(initialized.Completed({0},{i})==(!reached[i]||!uninitialized[i]));
    ++cases;
  }
  std::cout<<"independent reset-aware initialization graphs "<<cases<<'\n';
}
void ScopedInitializationOracle() {
  std::size_t cases=0;
  for(bool native:{false,true})for(unsigned contexts=0;contexts<27;++contexts)
    for(unsigned actions=0;actions<64;++actions)for(unsigned mask=0;mask<8;++mask) {
    FunctionTree tree{};tree.scopes={{ScopeKind::kBlock,{}}};
    RecoveryFlow flow{};
    auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
    scopes.events.resize(3);scopes.loop_events.resize(3);
    const std::array<FlowLoopMember, 1> units{{{StmtId{0}, {}}}};
    scopes.loops = BuildLoopFlowIndex(units);
    flow.events.resize(3);
    flow.bindings={{BindingKind::kLocal,FlowBindingExposure::kPrivate,StmtId{0}}};
    flow.bindings[0].lifetime=native?FlowBindingLifetime{LoopBindingLifetime{{0}}}:FlowBindingLifetime{ScopeBindingLifetime{{0},{0},{2}}};
    std::array<unsigned,3> context{},action{};auto cs=contexts,as=actions;
    for(unsigned i=0;i<3;++i) {
      context[i]=cs%3;cs/=3;action[i]=as%4;as/=4;
      const FlowScopeContext physical=context[i]==0?FlowScopeContext{ScopeId{0}}:context[i]==1?FlowScopeContext{IncomingScope{}}:FlowScopeContext{UnmodeledScope{}};
      const FlowLoopContext iteration=context[i]==0?FlowLoopContext{StmtId{0}}:context[i]==1?FlowLoopContext{IncomingScope{}}:FlowLoopContext{UnmodeledScope{}};
      scopes.events[i]={physical,physical};scopes.loop_events[i]={iteration,iteration};
      if(action[i]==1||action[i]==3) {
        flow.events[i].definition=FlowDefinitionId{static_cast<unsigned>(flow.definitions.size())};
        flow.definitions.push_back({{i},{0},action[i]==1?FlowDefinitionKind::kUndefined:FlowDefinitionKind::kAssignment,{},{},StmtId{0}});
      }
      if(action[i]==2) {
        flow.events[i].kind=native?FlowEventKind::kEnterIterationEnvironment:FlowEventKind::kEnterScope;
        if(native)flow.events[i].loop_environment=StmtId{0};else flow.events[i].scope=ScopeId{0};
      }
    }
    Link(flow,0,1);Link(flow,1,2);
    if(mask&1)Link(flow,0,2);if(mask&2)Link(flow,2,1);if(mask&4)Link(flow,2,0);
    // Tiny independent dense may-uninitialized solver. Unit transitions are
    // derived directly from the test states, not the production forest/cache.
    std::array<bool,3> uninitialized{};bool changed=true;
    while(changed) {
      changed=false;
      for(unsigned i=0;i<3;++i) {
        bool incoming=i==0;
        for(const auto& edge:flow.edges)if(edge.to.value==i) {
          const auto from=edge.from.value;
          incoming|=context[from]!=0||context[i]!=0||action[from]==2||uninitialized[from];
        }
        const bool value=context[i]!=0||action[i]==2||(action[i]!=1&&incoming);
        if(value!=uninitialized[i]){uninitialized[i]=value;changed=true;}
      }
    }
    const std::array<LiveBinding,3> queries{LiveBinding{{0},{0}},LiveBinding{{1},{0}},LiveBinding{{2},{0}}};
    const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow,queries));
    for(unsigned i=0;i<3;++i)Check(initialized.Completed({0},{i})==!uninitialized[i]);++cases;
  }
  std::cout<<"independent scoped initialization graphs "<<cases<<'\n';
}
void CheckScopeTransfers() {
  FunctionTree tree{};
  tree.scopes = {{ScopeKind::kFunctionBody, {}}, {ScopeKind::kCatch, ScopeId{0}},
                 {ScopeKind::kBlock, ScopeId{0}}};
  FlowScopes scopes(BuildLexicalFlowIndex(tree));
  const std::array<FlowScopeContext, 9> contexts{CompletionOnlyScope{}, IncomingScope{},
      UnmodeledScope{}, ScopeId{0}, ScopeId{1}, ScopeId{2}, ScopeId{3},
      EnclosingScope{{0}}, EnclosingScope{{1}}};
  for (const auto& context : contexts)
    scopes.events.push_back({context, contexts[contexts.size() - scopes.events.size() - 1]});
  // Include the first out-of-range point and scope as well as sibling
  // scopes and cleanup. Derive the reference from both endpoint queries.
  using P = FlowUnitPresence;
  using T = FlowUnitTransfer;
  for (unsigned unit = 0; unit <= tree.scopes.size(); ++unit)
    for (unsigned from = 0; from <= contexts.size(); ++from)
      for (unsigned to = 0; to <= contexts.size(); ++to) {
        const auto prior = scopes.Presence({unit}, {from}, FlowScopePhase::kAfter);
        const auto next = scopes.Presence({unit}, {to}, FlowScopePhase::kBefore);
        auto expected = T::kUnmodeled;
        if (prior == P::kInactive || next == P::kInactive) expected = T::kEnded;
        else if (prior == next && (prior == P::kActive || prior == P::kCompletionOnly))
          expected = T::kPreserved;
        Check(scopes.Transfer({unit}, {from}, {to}) == expected);
      }
}
void EnclosingCleanup() {
  CheckScopeTransfers();
  for(bool reentered:{false,true}) {
    FunctionTree tree{};tree.scopes={{ScopeKind::kFunctionBody,{}},{ScopeKind::kCatch,ScopeId{0}}};
    RecoveryFlow flow{};
    auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
    scopes.events={
        {ScopeId{0},ScopeId{0}},{ScopeId{1},ScopeId{1}},
        {EnclosingScope{{0}},EnclosingScope{{0}}},{ScopeId{1},ScopeId{1}}};
    flow.events.resize(4);flow.bindings.resize(2);
    for(unsigned i=0;i<2;++i){flow.bindings[i]={BindingKind::kLocal,FlowBindingExposure::kPrivate,StmtId{i}};flow.bindings[i].lifetime=ScopeBindingLifetime{{i},{0},{3}};flow.events[i].definition=FlowDefinitionId{i};flow.definitions.push_back({{i},{i},FlowDefinitionKind::kUndefined,{},{},StmtId{i}});}
    if(reentered){flow.events[2].kind=FlowEventKind::kEnterScope;flow.events[2].scope=ScopeId{0};}
    Link(flow,0,1);Link(flow,1,2);Link(flow,2,3);
    Check(scopes.Presence({0},{2},FlowScopePhase::kAfter)==FlowUnitPresence::kActive);
    Check(scopes.Presence({1},{2},FlowScopePhase::kAfter)==FlowUnitPresence::kUnmodeled);
    const std::array<LiveBinding,2> queries{{{{3},{0}},{{3},{1}}}};
    const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow,queries));
    Check(initialized.Completed({0},{3})==!reentered);Check(!initialized.Completed({1},{3}));
  }
  // Leaving an indexed unit cannot be hidden by the dominance certificate,
  // even if a graph reconnects to an active context without a new init.
  RecoveryFlow flow{};
  FunctionTree tree{};tree.scopes={{ScopeKind::kBlock,{}}};
  auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
  scopes.events={{ScopeId{0},ScopeId{0}},{ScopeId{0},IncomingScope{}},{ScopeId{0},ScopeId{0}}};
  flow.events.resize(3);flow.bindings={{BindingKind::kLocal,FlowBindingExposure::kPrivate,StmtId{0}}};
  flow.bindings[0].lifetime=ScopeBindingLifetime{{0},{0},{1}};flow.events[0].definition=FlowDefinitionId{0};
  flow.definitions={{{0},{0},FlowDefinitionKind::kUndefined,{},{},StmtId{0}}};flow.events[1].kind=FlowEventKind::kLeaveScope;flow.events[1].scope=ScopeId{0};
  Link(flow,0,1);Link(flow,1,2);const std::array<LiveBinding,1> query{{{{2},{0}}}};
  Check(!std::get<FlowInitializations>(AnalyzeFlowInitializations(flow,query)).Completed({0},{2}));
}
void CompletionDominance() {
  {
    RecoveryFlow flow{};
    flow.events.resize(4);
    Link(flow, 0, 1);
    flow.edges.emplace_back(FlowPoint{0}, FlowPoint{2});
    flow.edges.back().active = false;
    ++flow.retired_edges;
    Link(flow, 0, 1);
    Link(flow, 2, 2);
    const auto order = std::get<FlowDominance>(AnalyzeFlowDominance(flow));
    Check(order.Dominates({0}, {1}) && !order.Tree().entry_reaches_cycle);
    Check(order.verified_links && order.Matches(flow));
    Check(!order.Tree().nodes[2].begin && !order.Tree().nodes[2].end);
    auto placement = std::get<FlowInitializationOrder>(AnalyzeFlowInitializationOrder(flow));
    flow.entry = {1};
    Check(!order.Matches(flow));
    Check(std::get<TreeStructureError>(AnalyzeFlowInitializations(flow, {}, std::move(placement))) ==
          TreeStructureError::kOwnership);
    flow.entry = {0};
    // A cycle in the link chain of a disconnected component is invalid
    // even though DFS from the entry cannot encounter it.
    flow.edges.back().outgoing = flow.edges.size() - 1;
    Check(std::get<TreeStructureError>(AnalyzeFlowDominance(flow)) == TreeStructureError::kTarget);
  }
  for(unsigned mask=0;mask<512;++mask) {
    RecoveryFlow flow{};flow.events.resize(3);flow.entry={0};
    for(unsigned i=0;i<9;++i)if(mask&(1U<<i)) {
      Link(flow,i/3,i%3);flow.edges.back().completion=i%2?FlowCompletion::kThrow:FlowCompletion::kResumeNext;
    }
    const auto reachable=[&](std::optional<unsigned> removed) {
      std::array<bool,3> seen{};std::vector<unsigned> pending;
      if(removed!=0){seen[0]=true;pending.push_back(0);}
      while(!pending.empty()) {
        const auto from=pending.back();pending.pop_back();
        for(const auto& edge:flow.edges)if(edge.from.value==from&&edge.to.value!=removed&&!seen[edge.to.value]) {
          seen[edge.to.value]=true;pending.push_back(edge.to.value);
        }
      }
      return seen;
    };
    const auto all=reachable({});const auto result=std::get<FlowDominance>(AnalyzeFlowDominance(flow));
    Check(result.Tree().nodes.size()==flow.events.size());
    if (mask != 0) {
      // Legacy consumers may supply outgoing adjacency only. Compare every
      // immediate parent and interval with the same graph using both links.
      auto outgoing = flow;
      for (auto& event : outgoing.events) event.incoming.reset();
      const auto standalone = std::get<FlowDominance>(AnalyzeFlowDominance(outgoing));
      Check(result.verified_links && !standalone.verified_links);
      for (std::size_t i = 0; i < result.Tree().nodes.size(); ++i) {
        const auto& linked = result.Tree().nodes[i];
        const auto& indexed = standalone.Tree().nodes[i];
        Check(linked.parent == indexed.parent && linked.begin == indexed.begin && linked.end == indexed.end);
      }
    }
    flow.statements.resize(3);
    for(unsigned a=0;a<3;++a) {
      flow.bindings.push_back({BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate,StmtId{a}});
      flow.definitions.push_back({{a},{a},FlowDefinitionKind::kInitializer,{},{},StmtId{a}});
    }
    std::vector<LiveBinding> queries;for(unsigned a=0;a<3;++a)for(unsigned b=0;b<3;++b)queries.push_back({{b},{a}});
    const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow,queries));
    // Force the independent physical edge census on the very same graph,
    // including incoming edges whose predecessors are unreachable.
    auto fallback = std::get<FlowInitializationOrder>(AnalyzeFlowInitializationOrder(flow));
    fallback.order.verified_links = false;
    const auto indexed = std::get<FlowInitializations>(
        AnalyzeFlowInitializations(flow, queries, std::move(fallback)));
    Check(initialized.completed == indexed.completed);
    for(unsigned a=0;a<3;++a) {
      const auto without=reachable(a);
      for(unsigned b=0;b<3;++b) {
        Check(result.Dominates({a},{b})==(all[b]&&!without[b]));
        Check(initialized.Completed({a},{b})==(!all[b]||!without[b]));
        flow.references.push_back({{b},{a},FlowReferenceKind::kRead,ExprId{0}});
        Check(HasReferenceBypassing(flow, {a}, {a})==without[b]);
        flow.references.pop_back();
      }
    }
  }
  std::cout<<"independent completion dominance graphs 512\n";
}
void RefinedInitializations() {
  // A conservative throw can bypass initialization. Proving the evaluation
  // inert removes that path; retaining bootstrap dominance loses the new fact.
  for(bool inert:{false,true})for(unsigned count:{0U,1U,200U,201U,400U,800U}) {
    FunctionTree tree{};
    tree.expressions.push_back({inert?TreeExpression{SymbolExpr{{1}}}:TreeExpression{UnaryExpr{TreeUnary::kPlus,{1}}},{0}});
    tree.expressions.push_back({SymbolExpr{{1}},{0}});
    RecoveryFlow flow{};flow.entry={0};flow.events.resize(count+4);
    flow.bindings={{BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate,StmtId{0}},
        {BindingKind::kParameter}};
    const unsigned initialized=count+2,read=count+3;
    flow.definitions={{{initialized},{0},FlowDefinitionKind::kUndefined,{},{},StmtId{0}},
        {{0},{1},FlowDefinitionKind::kParameter}};
    flow.events[0].definition=FlowDefinitionId{1};
    flow.events[initialized].definition=FlowDefinitionId{0};
    flow.events[read].read=SymbolId{0};flow.events[1].expression=ExprId{0};
    // Consecutive parallel removals precede the retained normal edges in the
    // arena. Another removed edge is the newest head in both directions.
    const unsigned bypasses=count+2;
    for(unsigned i=0;i<bypasses;++i) {
      Link(flow,1,read);flow.edges.back().completion=FlowCompletion::kThrow;
    }
    for(unsigned i=0;i<read;++i)Link(flow,i,i+1);
    Link(flow,1,read);flow.edges.back().completion=FlowCompletion::kThrow;
    const auto bootstrap=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow));
    auto old_order=std::get<FlowInitializationOrder>(AnalyzeFlowInitializationOrder(flow));
    FlowDominanceCache topology(flow);
    Check(!topology.For(flow).Dominates({initialized}, {read}));
    Check(!topology.For(flow).Dominates({initialized}, {read}));
    const auto entry = flow.entry;
    flow.entry = {read};
    Check(!topology.Take(flow));
    flow.entry = entry;
    const auto* nodes = topology.For(flow).Tree().nodes.data();
    auto transferred = topology.Take(flow);
    Check(transferred && transferred->Tree().nodes.data() == nodes && !topology.Take(flow));
    Check(!topology.For(flow).Dominates({initialized}, {read}));
    Check(!bootstrap.Completed({0},{read}));
    const std::array evaluations{inert?ExpressionEvaluation::kInert:ExpressionEvaluation::kRequired,ExpressionEvaluation::kInert};
    const std::array<std::uint8_t,2> normal{0,0};
    std::vector<std::uint8_t> executable(flow.edges.size(),1);
    if(!inert)executable[0]=0; // Retire one of several equivalent throwing routes.
    Check(std::holds_alternative<FlowRefinement>(RefineRecoveryFlowEffects(flow,tree,evaluations,normal,executable)));
    Check(!topology.Take(flow));
    Check(topology.For(flow).Dominates({initialized}, {read}) == inert);
    Check(flow.edges.size()==read+bypasses+1 && flow.ActiveEdgeCount()==read+(inert?0:bypasses));
    Check(!flow.edges[0].active && flow.edges[1].active==!inert && flow.edges.back().active==!inert);
    Check(flow.edges[0].present && flow.edges[1].present && flow.edges.back().present);
    for(unsigned i=0;i<read;++i) {
      const auto& retained=flow.edges[i+bypasses];
      Check(retained.active && retained.from==FlowPoint{i} && retained.to==FlowPoint{i+1});
    }
    Check(std::get<TreeStructureError>(AnalyzeFlowInitializationQueries(flow,{},
        std::move(old_order)))==TreeStructureError::kOwnership);
    const auto current=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow));
    Check(current.Completed({0},{read})==inert);
    Check(!bootstrap.Completed({0},{read}));
    auto compact=flow;
    compact.edges.clear();compact.retired_edges=0;
    for(auto& event:compact.events) {event.incoming.reset();event.outgoing.reset();}
    for(const auto& edge:flow.edges) if(edge.active) {
      Link(compact,edge.from.value,edge.to.value);compact.edges.back().completion=edge.completion;
    }
    const auto reference=std::get<FlowInitializations>(AnalyzeFlowInitializations(compact));
    Check(current.completed==reference.completed);
    const auto stable_cycles=std::get<FlowCycles>(AnalyzeFlowCycles(flow));
    const auto compact_cycles=std::get<FlowCycles>(AnalyzeFlowCycles(compact));
    Check(stable_cycles.components==compact_cycles.components&&stable_cycles.cyclic==compact_cycles.cyclic);
    std::vector<ExecutionAnchor> anchors(flow.events.size(),ExecutionAnchor::kNone);
    anchors[initialized]=ExecutionAnchor::kRequired;
    Check(std::get<FlowNextAnchors>(AnalyzeFlowNextAnchors(flow,anchors)).first==
          std::get<FlowNextAnchors>(AnalyzeFlowNextAnchors(compact,anchors)).first);
    if(inert) {
      auto before_insert=std::get<FlowInitializationOrder>(AnalyzeFlowInitializationOrder(flow));
      const auto proved = flow.TopologyStamp();
      const std::array remove{FlowEdgeActivity{0,false}};
      ApplyFlowEdgeActivity(flow,remove);
      Check(flow.ActiveEdgeCount()==read && flow.TopologyStamp()!=proved && !flow.edges[0].present);
      const std::array widened{ExpressionEvaluation::kRequired,ExpressionEvaluation::kInert};
      Check(std::holds_alternative<FlowRefinement>(RefineRecoveryFlowEffects(flow,tree,widened,normal,executable)));
      Check(flow.ActiveEdgeCount()==read+bypasses && flow.edges.size()==read+bypasses+1);
      Check(!flow.edges.front().active && flow.edges.back().active);
      Check(std::get<TreeStructureError>(AnalyzeFlowInitializationQueries(flow,{},
          std::move(before_insert)))==TreeStructureError::kOwnership);
      Check(!std::get<FlowInitializations>(AnalyzeFlowInitializations(flow)).Completed({0},{read}));
    } else {
      const std::array replace{FlowEdgeActivity{0,true},FlowEdgeActivity{read+bypasses,false}};
      const auto prior=flow.TopologyStamp();
      const auto from=flow.events[1].outgoing,to=flow.events[read].incoming;
      auto before_replace=std::get<FlowInitializationOrder>(AnalyzeFlowInitializationOrder(flow));
      ApplyFlowEdgeActivity(flow,replace);
      Check(flow.edges.front().active && !flow.edges.back().active &&
          flow.TopologyStamp().retired==prior.retired && flow.TopologyStamp()!=prior);
      Check(std::get<TreeStructureError>(AnalyzeFlowInitializationQueries(flow,{},
          std::move(before_replace)))==TreeStructureError::kOwnership);
      Check(!std::get<FlowInitializations>(AnalyzeFlowInitializations(flow)).Completed({0},{read}));
    }
  }
}
void RefinedPlacementOrder() {
  const FunctionTree tree{};
  const auto refine = [&](RecoveryFlow& flow, FlowDominance& order,
                          std::span<const std::uint8_t> selected) {
    Check(std::holds_alternative<FlowRefinement>(RefineRecoveryFlowEffects(
        flow, tree, {}, {}, selected, nullptr, {}, nullptr, &order)));
    if (!order.Matches(flow)) return false;
    const auto cold = std::get<FlowDominance>(AnalyzeFlowDominance(flow));
    Check(order.verified_links && cold.verified_links &&
          order.Tree().entry_reaches_cycle == cold.Tree().entry_reaches_cycle);
    for (std::size_t i = 0; i < flow.events.size(); ++i) {
      const auto& a = order.Tree().nodes[i];
      const auto& b = cold.Tree().nodes[i];
      Check(a.parent == b.parent && a.begin == b.begin && a.end == b.end);
    }
    return true;
  };
  // Every directed edge on three nodes is absent, retained or withdrawn.
  // Include sink self-loops, unreachable sources and lost loop inputs.
  for (unsigned code = 0; code < 19683; ++code) {
    RecoveryFlow flow{};
    flow.events.resize(3);
    flow.terminal = {2};
    std::vector<std::uint8_t> selected;
    for (unsigned i = 0, digits = code; digits; ++i, digits /= 3) {
      if (!(digits % 3)) continue;
      Link(flow, i / 3, i % 3);
      selected.push_back(digits % 3 == 1);
    }
    auto order = std::get<FlowDominance>(AnalyzeFlowDominance(flow));
    refine(flow, order, selected);
  }
  for (const bool first : {false, true}) {
    RecoveryFlow flow{};
    flow.events.resize(5);
    flow.terminal = {3};
    if (!first) Link(flow, 0, 3);
    Link(flow, 0, 2);
    Link(flow, 0, 1);
    if (first) Link(flow, 0, 3);
    Link(flow, 1, 3);
    flow.edges.back().completion = FlowCompletion::kThrow;
    Link(flow, 4, 1);
    std::array<std::uint8_t, 5> selected{1, 1, 1, 1, 0};
    auto dead = flow;
    auto order = std::get<FlowDominance>(AnalyzeFlowDominance(dead));
    Check(refine(dead, order, selected));  // unreachable removal only
    // The terminal keeps the same parent in both cases. When first reached
    // through node 1 it must move past node 2 after removing the throw.
    selected[3] = 0;
    order = std::get<FlowDominance>(AnalyzeFlowDominance(flow));
    Check(refine(flow, order, selected) == first);
    order = std::get<FlowDominance>(AnalyzeFlowDominance(flow));
    selected[3] = 1;
    Check(!refine(flow, order, selected));  // reactivation
  }
}
void CompletionActivityOracle() {
  const FunctionTree tree{};
  for(const unsigned size:{1U,2U,200U,201U,400U,800U}) {
    RecoveryFlow flow;
    flow.events.resize(size);
    for(unsigned from=0;from<size;++from) {
      for(const auto to:{from,(from+1)%size,(from*3)%size}) Link(flow,from,to);
    }
    std::vector<std::uint8_t> active(flow.edges.size(),1);
    Check(std::holds_alternative<FlowRefinement>(RefineRecoveryFlowEffects(flow,tree,{},{},active)));
    for(unsigned round=0;round<4;++round) {
      std::vector<FlowEdgeActivity> edits;
      for(std::uint32_t i=0;i<flow.edges.size();++i) if((i+round)%3!=0) {
        active[i]=!active[i];edits.push_back({i,active[i]!=0});
      }
      const auto before_edits=flow.edges;
    ApplyFlowEdgeActivity(flow,edits);
      std::vector<FlowLink> incoming(size),outgoing(size);
      for(std::uint32_t i=0;i<flow.edges.size();++i) {
        const auto& edge=flow.edges[i];
        const auto& saved=before_edits[i];
        Check(saved.active!=edge.active||((i+round)%3==0));
        Check(edge.active==(active[i]!=0));
        if(!edge.active)continue;
        Check(edge.incoming==incoming[edge.to.value]&&edge.outgoing==outgoing[edge.from.value]);
        incoming[edge.to.value]=outgoing[edge.from.value]=FlowLink(i);
      }
      for(unsigned point=0;point<size;++point) {
        Check(flow.events[point].incoming==incoming[point]&&flow.events[point].outgoing==outgoing[point]);
      }
    }
    const auto before = flow;
    constexpr std::array completions{FlowCompletion::kNormal, FlowCompletion::kTaken,
        FlowCompletion::kThrow, FlowCompletion::kResumeThrow, FlowCompletion::kResumeReturn};
    for (std::size_t i = 0; i < flow.edges.size(); ++i)
      flow.edges[i].completion = completions[i % completions.size()];
    for (unsigned round = 0; round < 3; ++round) {
      std::vector<std::uint8_t> selected(flow.edges.size());
      for (std::size_t i = 0; i < selected.size(); ++i) selected[i] = (i + round) % 3 != 0;
      const auto previous = flow;
      const auto refined = std::get<FlowRefinement>(RefineRecoveryFlowEffects(flow,tree,{},{},selected));
      auto rejected = previous;
      Check(rejected.TopologyStamp() == previous.TopologyStamp());
      std::vector<FlowLink> incoming(size), outgoing(size);
      for (std::size_t i = 0; i < flow.edges.size(); ++i) {
        const auto& edge = flow.edges[i];
        Check(edge.present == before.edges[i].present && edge.active == (edge.present && selected[i]));
        if (!edge.active) continue;
        Check(edge.incoming == incoming[edge.to.value] && edge.outgoing == outgoing[edge.from.value]);
        incoming[edge.to.value] = outgoing[edge.from.value] = FlowLink(i);
      }
      for (unsigned point = 0; point < size; ++point)
        Check(flow.events[point].incoming == incoming[point] && flow.events[point].outgoing == outgoing[point]);
    }
  }
}
void PreservedInitializations() {
  // A fresh census can share declaration sites. An imported placement
  // order must reconstruct generators, even on an identical graph.
  enum class Sites { kSingle, kDisconnected, kCopy, kRepeated, kLateAllocation, kDisconnectedLast };
  for (auto form : {Sites::kSingle, Sites::kDisconnected, Sites::kCopy, Sites::kRepeated,
                    Sites::kLateAllocation, Sites::kDisconnectedLast}) {
    RecoveryFlow flow{};
    flow.events.resize(5);
    flow.terminal = {3};
    flow.bindings = {{BindingKind::kCompilerTemporary, FlowBindingExposure::kPrivate, StmtId{0}}};
    Link(flow, 0, 1);
    Link(flow, 1, 2);
    Link(flow, 2, 3);
    const auto define = [&](unsigned point, FlowDefinitionKind kind) {
      flow.events[point].definition = FlowDefinitionId{static_cast<unsigned>(flow.definitions.size())};
      flow.definitions.push_back({{point}, {0}, kind, {}, {}, StmtId{0}});
    };
    define(form == Sites::kDisconnected ? 4U : 1U,
           form == Sites::kCopy ? FlowDefinitionKind::kIterationCopy : FlowDefinitionKind::kUndefined);
    if (form == Sites::kRepeated) define(2, FlowDefinitionKind::kUndefined);
    if (form == Sites::kLateAllocation) flow.bindings[0].allocation = FlowPoint{2};
    if (form == Sites::kDisconnectedLast) define(4, FlowDefinitionKind::kUndefined);
    const std::array<LiveBinding, 4> queries{{{{0}, {0}}, {{1}, {0}}, {{2}, {0}}, {{3}, {0}}}};
    const auto fresh = std::get<FlowInitializations>(AnalyzeFlowInitializations(flow, queries));
    auto order = std::get<FlowInitializationOrder>(AnalyzeFlowInitializationOrder(flow));
    const auto independent = std::get<FlowInitializations>(
        AnalyzeFlowInitializations(flow, queries, std::move(order)));
    Check(fresh.completed == independent.completed && fresh.declarations == independent.declarations);
    if (form != Sites::kLateAllocation)
      Check(fresh.Completed({0}, {3}) == (form != Sites::kDisconnected));
  }
  for(bool bypass:{false,true}) {
    RecoveryFlow flow{};flow.entry={0};flow.events.resize(4);flow.statements.resize(2);
    flow.bindings={{BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate,StmtId{0}},
      {BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate,StmtId{1}}};
    flow.definitions={{{1},{0},FlowDefinitionKind::kUndefined,{},{},StmtId{0}},
      {{2},{1},FlowDefinitionKind::kUndefined,{},{},StmtId{1}}};
    flow.events[1].definition=FlowDefinitionId{0};flow.events[2].definition=FlowDefinitionId{1};flow.events[3].read=SymbolId{1};
    Link(flow,0,1);Link(flow,1,2);Link(flow,2,3);if(bypass){Link(flow,0,2);flow.edges.back().completion=FlowCompletion::kThrow;}
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    const auto coverage=std::get<FlowReadCoverage>(AnalyzeFlowReadCoverage(flow,live));
    Check(coverage.definitions[1]);
    const std::array<LiveBinding,1> queries{{{{2},{0}}}};
    const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow,queries));
    auto order = std::get<FlowInitializationOrder>(AnalyzeFlowInitializationOrder(flow));
    Check(order.declarations == initialized.declarations);
    auto other = flow;
    Check(std::get<TreeStructureError>(AnalyzeFlowInitializations(other, queries, std::move(order))) ==
          TreeStructureError::kOwnership);
    const auto reused = std::get<FlowInitializations>(AnalyzeFlowInitializations(flow, queries, std::move(order)));
    Check(reused.completed == initialized.completed);
    const std::array<LiveBinding,3> requested{{queries.front(), {{3},{1}}, queries.front()}};
    auto request_order = std::get<FlowInitializationOrder>(AnalyzeFlowInitializationOrder(flow));
    Check(std::get<TreeStructureError>(
        AnalyzeFlowInitializationQueries(other, requested, std::move(request_order))) ==
        TreeStructureError::kOwnership);
    const auto queried = std::get<FlowInitializations>(
        AnalyzeFlowInitializationQueries(flow, requested, std::move(request_order)));
    for (const auto [point, binding] : requested)
      Check(queried.Completed(binding, point) == initialized.Completed(binding, point));
    Check(queried.completed.size() == (bypass ? 1 : 2));
    const std::array<std::optional<SymbolId>,2> storage={std::nullopt,SymbolId{0}};
    const auto result=std::get<StorageInitializations>(PlanStorageInitializations(flow,live,initialized,storage));
    Check(bool(result.blocked[1])==bypass);Check(result.stores[1].has_value()==!bypass);
  }
}
// Independent small fixed-point oracle. Deliberately scans all edges and uses
// a tiny dense set; production uses sparse backward propagation and pair lookup.
struct OracleFacts {bool interference=false;std::array<std::array<bool,2>,3> live{};};
OracleFacts Oracle(const RecoveryFlow& graph) {
  std::array<std::array<bool,2>,3> in{},out{};bool changed=true;
  while(changed){changed=false;
    for(unsigned point=0;point<3;++point) {
      std::array<bool,2> next{};
      for(const auto& edge:graph.edges)if(edge.from.value==point)
        for(unsigned binding=0;binding<2;++binding)next[binding]|=in[edge.to.value][binding];
      out[point]=next;
      const auto& event=graph.events[point];
      if(event.definition)next[graph.definitions[event.definition->value].binding.value]=false;
      if(event.read)next[event.read->value]=true;
      if(next!=in[point]){in[point]=next;changed=true;}
    }
  }
  for(const auto& definition:graph.definitions)for(unsigned binding=0;binding<2;++binding)
    if(binding!=definition.binding.value&&definition.copy!=SymbolId{binding}&&out[definition.point.value][binding])return {true,in};
  return {false,in};
}
void BindingPreferenceInputs() {
  for(unsigned count:{1U,200U,201U,400U,800U})for(bool reverse:{false,true}) {
    RecoveryFlow flow{};flow.bindings.assign(count+1,FlowBinding{BindingKind::kCompilerTemporary});
    const auto binding=[&](unsigned id){return SymbolId{reverse?count-id:id};};
    for(unsigned i=1;i<=count;++i)flow.definitions.push_back({{},binding(i),FlowDefinitionKind::kAssignment,binding(i-1)});
    const auto preferences=std::get<BindingPreferences>(FindBindingPreferences(flow));
    Check(preferences.pairs.size()==count);
    for(unsigned i=0;i<count;++i)Check(preferences.pairs[i].first==binding(i)&&preferences.pairs[i].second==binding(i+1));

    // Removing an actual copy removes it from the current preference analysis;
    // retaining its old pair does not preserve any claim about interference.
    for(auto& definition:flow.definitions)definition.copy.reset();
    Check(std::get<BindingPreferences>(FindBindingPreferences(flow)).pairs.empty());
  }
}
void SmallGraphs() {
  constexpr unsigned actions=7,vertices=3,edge_bits=vertices*vertices;
  std::size_t cases=0;
  for(unsigned action_mask=0;action_mask<actions*actions*actions;++action_mask) {
    RecoveryFlow base{};base.events.resize(vertices);base.bindings.assign(2,FlowBinding{BindingKind::kCompilerTemporary});
    unsigned encoded=action_mask;bool affinity=false;
    for(unsigned point=0;point<vertices;++point){const auto action=encoded%actions;encoded/=actions;
      if(action==1||action==2)base.events[point].read=SymbolId{action-1};
      if(action>=3){const unsigned target=(action-3)%2;std::optional<SymbolId> copy;
        if(action>=5){copy=SymbolId{1-target};base.events[point].read=copy;affinity=true;}
        base.events[point].definition=FlowDefinitionId{static_cast<std::uint32_t>(base.definitions.size())};
        base.definitions.push_back({{point},{target},FlowDefinitionKind::kAssignment,copy,{},{},ExprId{point},FlowWriteEffect::kInert});}
    }
    for(unsigned mask=0;mask<(1U<<edge_bits);++mask){auto graph=base;
      for(unsigned bit=0;bit<edge_bits;++bit)if(mask&(1U<<bit))Link(graph,bit/vertices,bit%vertices);
      const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(graph));
      const auto result=FindBindingInterference(graph,live);Check(std::holds_alternative<BindingInterference>(result));
      const auto& facts=std::get<BindingInterference>(result);const auto& pairs=facts.affinities;
      Check(pairs.size()==std::size_t(affinity));const auto expected=Oracle(graph);if(affinity)Check(pairs[0].interference==expected.interference);
      Check(facts.conflicts.size()==std::size_t(expected.interference));
      const std::array preference{BindingPreference{{0},{1}}};
      const auto hinted=std::get<BindingInterference>(FindBindingInterference(graph,live,preference));
      Check(hinted.affinities.size()==1&&hinted.affinities[0].interference==expected.interference);
      Check(hinted.conflicts==facts.conflicts);
      for(unsigned point=0;point<vertices;++point)for(unsigned binding=0;binding<2;++binding)
        Check(live.live_in.Contains({{point},{binding}})==expected.live[point][binding]);
      // Independent forward fixed point without production liveness pruning.
      std::array<std::array<bool,3>,3> reaching{};bool changed=true;
      while(changed){changed=false;for(const auto& edge:graph.edges){
        auto outgoing=reaching[edge.from.value];const auto own=graph.events[edge.from.value].definition;
        if(own){for(unsigned d=0;d<graph.definitions.size();++d)
          if(graph.definitions[d].binding==graph.definitions[own->value].binding)outgoing[d]=false;outgoing[own->value]=true;}
        for(unsigned d=0;d<graph.definitions.size();++d)if(outgoing[d]&&!reaching[edge.to.value][d]){reaching[edge.to.value][d]=true;changed=true;}}}
      std::vector<ReachingDefinition> expected_reads;
      std::vector<std::uint8_t> expected_live(graph.definitions.size());
      for(unsigned point=0;point<vertices;++point)for(unsigned d=0;d<graph.definitions.size();++d)
        if(reaching[point][d]&&graph.events[point].read==graph.definitions[d].binding){expected_reads.push_back({{point},{d}});expected_live[d]=1;}
      const auto definitions=std::get<FlowDefinitions>(AnalyzeFlowDefinitions(graph,live));
      Check(definitions.reads==expected_reads);Check(live.live_definitions==expected_live);
      const auto coverage=std::get<FlowReadCoverage>(AnalyzeFlowReadCoverage(graph,live));
      for(unsigned d=0;d<graph.definitions.size();++d) {
        const auto binding=graph.definitions[d].binding;bool covered=!expected.live[graph.entry.value][binding.value];
        for(unsigned other=0;other<graph.definitions.size();++other)
          if(other!=d && graph.definitions[other].binding==binding && expected_live[other])covered=false;
        Check(bool(coverage.definitions[d])==covered);
      }
      const auto demand=std::get<FlowDemand>(AnalyzeFlowDemand(graph));
      const auto elisions=std::get<DefinitionElisions>(PlanDefinitionElisions(graph,demand));
      std::vector<DefinitionWrite> expected_elisions;
      for(unsigned d=0;d<graph.definitions.size();++d)if(!expected_live[d])expected_elisions.push_back({FlowReferenceSite{*graph.definitions[d].write},{}});
      Check(elisions.writes==expected_elisions);++cases;
    }
  }
  std::cout<<"independent small graphs "<<cases<<'\n';
}
void DemandGraphs() {
  std::size_t cases=0;
  for(unsigned layout=0;layout<3;++layout)for(unsigned edges=0;edges<512;++edges)
    for(unsigned effects=0;effects<8;++effects)for(unsigned external=0;external<8;++external) {
      RecoveryFlow graph{};graph.events.resize(15);
      std::array<unsigned,3> owner{};std::array<bool,3> needed{},retained{};
      for(unsigned i=0;i<3;++i) {
        owner[i]=layout==0?i:layout==1?0:i%2;
        graph.events[i].discarded=DiscardedId{owner[i]};graph.events[i].definition=FlowDefinitionId{i};

        graph.definitions.push_back({{i},{i},FlowDefinitionKind::kAssignment,{},{},{},ExprId{i},FlowWriteEffect::kInert});
        retained[i]=effects&(1U<<i);needed[i]=external&(1U<<i);
        graph.discarded.push_back({{i},retained[i]?ExpressionEvaluation::kRequired:ExpressionEvaluation::kInert});
        if(needed[i]){graph.events[i+12].read=SymbolId{i};Link(graph,i,i+12);}
        for(unsigned j=0;j<3;++j) {
          const auto point=3+i*3+j;graph.events[point].discarded=DiscardedId{i};
          if(edges&(1U<<(i*3+j))){graph.events[point].read=SymbolId{j};Link(graph,j,point);}
        }
      }
      // Independent dense fixed point, intentionally unlike the production
      // adjacency/work queue. Includes cycles and many definitions per region.
      bool changed=true;
      while(changed) {
        const auto old_needed=needed,old_retained=retained;
        for(unsigned i=0;i<3;++i)if(needed[i])retained[owner[i]]=true;
        for(unsigned i=0;i<3;++i)if(retained[i])for(unsigned j=0;j<3;++j)
          if(edges&(1U<<(i*3+j)))needed[j]=true;
        changed=old_needed!=needed||old_retained!=retained;
      }
      const auto demand=std::get<FlowDemand>(AnalyzeFlowDemand(graph));
      for(unsigned i=0;i<3;++i)Check(bool(demand.definitions[i])==needed[i]&&bool(demand.retained[i])==retained[i]);
      const auto plan=std::get<DefinitionElisions>(PlanDefinitionElisions(graph,demand));
      std::vector<DefinitionWrite> writes;std::vector<StmtId> statements;
      for(unsigned i=0;i<3;++i){if(!needed[i])writes.push_back({FlowReferenceSite{ExprId{i}},{}});if(!retained[i])statements.push_back({i});}
      Check(plan.writes==writes&&plan.statements==statements);
      if(edges==511&&effects==7&&external==7) {
      }
      ++cases;
    }
  std::cout<<"independent demand graphs "<<cases<<'\n';
}
void SourceScopeOracle() {
  // Independent lexical ancestry is the oracle; production only queries the
  // published interval index. Renumbering regions/statements changes no fact.
  const auto run=[](unsigned count,unsigned encoded,bool reverse) {
    std::vector<std::optional<unsigned>> parents(count);
    for(unsigned i=1;i<count;++i){parents[i]=encoded%i;encoded/=i;}
    const auto index=[&](unsigned i){return reverse?count-1-i:i;};
    RecoveryFlow flow{};flow.bindings.resize(count);flow.source_regions.resize(count);
    flow.source_occurrences.resize(count+1);std::size_t next=0;
    const auto visit=[&](auto&& self,unsigned node)->void {
      const auto first=SourcePosition{next++};flow.source_occurrences[index(node)]=first;
      for(unsigned child=node+1;child<count;++child)if(parents[child]==node)self(self,child);
      flow.source_regions[index(node)]={first,SourcePosition{next}};
    };
    visit(visit,0);
    for(unsigned binding=0;binding<count;++binding) {
      for(bool projected:{false,true}) {
        const SourceRegionId region{index(binding)};
        flow.bindings[index(binding)].scope=projected?SourceBindingScope{ProjectedBindingScope{region}}:
            SourceBindingScope{OriginalBindingScope{region}};
        Check(flow.BindingRegion({index(binding)})==region);
        for(unsigned owner=0;owner<count;++owner) {
          bool expected=false;auto node=std::optional{owner};
          while(node){if(*node==binding){expected=true;break;}node=parents[*node];}
          Check(flow.BindingInScope({index(binding)},StmtId{index(owner)})==expected);
        }
        Check(!flow.BindingInScope({index(binding)},{}));
        Check(!flow.BindingInScope({index(binding)},StmtId{count}));
      }
      flow.bindings[index(binding)].scope=UnmodeledBindingScope{};
      Check(!flow.BindingInScope({index(binding)},StmtId{index(binding)}));
      flow.bindings[index(binding)].scope=OriginalBindingScope{};
      Check(flow.BindingInScope({index(binding)},{}));
    }
  };
  for(unsigned encoded=0;encoded<24;++encoded)for(bool reverse:{false,true})run(5,encoded,reverse);
  // Large query sets keep production's constant-time index and exercise the
  // 200/201 boundary. The deliberately slow ancestry oracle remains test-only.
  for(unsigned count:{200U,201U,400U,800U})for(bool reverse:{false,true})run(count,1,reverse);
}
void BindingNameOracle() {
  std::uint64_t cases=0;
  const auto run=[&](unsigned count,unsigned encoded,unsigned mask,unsigned reason,bool reverse,bool star) {
    const auto id=[&](unsigned i){return SymbolId{reverse?count-1-i:i};};
    RecoveryFlow flow{};flow.bindings.resize(count);flow.source_regions={{{0},{1}}};flow.source_occurrences={SourcePosition{0}};
    std::vector<std::optional<unsigned>> parents(count);
    std::vector<SourceBindingShadow> canonical;
    std::vector<bool> retained(count);
    for(unsigned i=0;i<count;++i) {
      auto& binding=flow.bindings[id(i).value];binding.kind=BindingKind::kCompilerTemporary;binding.exposure=FlowBindingExposure::kPrivate;
      retained[i]=count<=5?bool(mask&(1U<<i)):i%3==0;
      if(retained[i])switch(reason) {
        case 0:flow.references.push_back({{},id(i),FlowReferenceKind::kRead,ExprId{i}});break;
        case 1:flow.definitions.push_back({{},id(i),FlowDefinitionKind::kUndefined});break;
        case 2:binding.exposure=FlowBindingExposure::kObservable;break;
        case 3:binding.kind=BindingKind::kLocal;break;
        case 4:binding.kind=BindingKind::kCapture;break;
      }
      if(i){parents[i]=count<=5?encoded%i:star?0:i-1;encoded/=i;canonical.push_back({id(*parents[i]),SourceRegionId{0},id(i)});}
    }
    if(reverse)std::reverse(canonical.begin(),canonical.end());
    const auto names=std::get<FlowBindingNames>(AnalyzeFlowBindingNames(flow,canonical));
    for(unsigned i=0;i<count;++i)Check((names.presence[id(i).value]==SourceBindingPresence::kRetained)==retained[i]);
    std::vector<std::pair<SymbolId,SymbolId>> expected,actual;
    // Deliberately slow independent ancestor walk is confined to the oracle.
    for(unsigned i=1;i<count;++i)if(retained[i]) {
      auto parent=parents[i];while(parent&&!retained[*parent])parent=parents[*parent];
      if(parent)expected.emplace_back(id(*parent),id(i));
    }
    for(const auto& shadow:names.shadows){Check(shadow.region==SourceRegionId{0});Check(shadow.shadowing.has_value());actual.emplace_back(shadow.binding,*shadow.shadowing);}
    std::sort(expected.begin(),expected.end());std::sort(actual.begin(),actual.end());Check(actual==expected);
    if(count>=200||(!encoded&&!mask&&!reverse)) {
    }
    ++cases;return names.shadows.size()+expected.size()+count;
  };
  for(unsigned encoded=0;encoded<24;++encoded)for(unsigned mask=0;mask<32;++mask)
    for(unsigned reason=0;reason<5;++reason)for(bool reverse:{false,true})run(5,encoded,mask,reason,reverse,false);
  for(bool star:{false,true})for(bool reverse:{false,true}) {
    std::uint64_t previous=0;
    for(unsigned count:{200U,201U,400U,800U}){const auto work=run(count,0,0,0,reverse,star);if(count==800)Check(work<previous*3);previous=work;}
  }
  RecoveryFlow flow{};flow.bindings.resize(3);for(auto& binding:flow.bindings){binding.kind=BindingKind::kCompilerTemporary;binding.exposure=FlowBindingExposure::kPrivate;}
  flow.source_regions={{{0},{1}}};flow.source_occurrences={SourcePosition{0}};
  const auto rejected=[&](std::vector<SourceBindingShadow> shadows){Check(std::get<TreeStructureError>(AnalyzeFlowBindingNames(flow,shadows))==TreeStructureError::kOwnership);};
  rejected({{{0},{},SymbolId{1}},{{2},{},SymbolId{1}}}); // Two claimed nearest parents.
  rejected({{{0},{},SymbolId{1}},{{1},{},SymbolId{0}}}); // Cyclic provenance.
  rejected({{{0},{},SymbolId{3}}});rejected({{{0},{},SymbolId{0}}});rejected({{{0},SourceRegionId{1},SymbolId{1}}});
  const std::vector<SourceBindingShadow> legacy{{{0},SourceRegionId{0},{}}};
  Check(std::get<FlowBindingNames>(AnalyzeFlowBindingNames(flow,legacy)).shadows.size()==1);
  for(const auto kind:{BindingKind::kParameter,BindingKind::kLocal,BindingKind::kCatchParameter,
      BindingKind::kFunctionSelf,BindingKind::kCapture,BindingKind::kModule}) {
    flow.bindings[0].kind=kind;Check(std::get<FlowBindingNames>(AnalyzeFlowBindingNames(flow,{})).presence[0]==SourceBindingPresence::kRetained);
  }
  flow.bindings[0].kind=BindingKind::kCompilerTemporary;
  flow.references.push_back({{},{3},FlowReferenceKind::kRead,ExprId{0}});
  Check(std::get<TreeStructureError>(AnalyzeFlowBindingNames(flow,{}))==TreeStructureError::kOwnership);
  std::cout<<"independent binding name cases "<<cases<<'\n';
}
void SourceNameOracle() {
  std::uint64_t cases=0;
  const auto run=[&](unsigned count,unsigned encoded,unsigned projected,unsigned mask,bool reverse,bool star) {
    const auto id=[&](unsigned i){return SymbolId{reverse?count-1-i:i};};
    std::vector<std::optional<unsigned>> parents(count);std::vector<unsigned> scope(count);
    for(unsigned i=1;i<count;++i){parents[i]=count<=5?encoded%i:star?0:i-1;encoded/=i;}
    const auto contains=[&](unsigned parent,unsigned child){auto node=std::optional{child};while(node){if(*node==parent)return true;node=parents[*node];}return false;};
    RecoveryFlow flow{};flow.bindings.resize(count);flow.source_regions.resize(count);flow.source_occurrences.resize(count);
    flow.source_spellings.resize(count,SourceSpellingId{0});flow.source_name_spellings={SourceSpellingId{0},std::nullopt};
    std::vector<SourceBindingPresence> presence(count);std::vector<SourceBindingShadow> canonical;std::size_t position=0;
    const auto visit=[&](auto&& self,unsigned node)->void {
      const SourcePosition first{position++};flow.source_occurrences[id(node).value]=first;
      for(unsigned child=node+1;child<count;++child)if(parents[child]==node)self(self,child);
      flow.source_regions[id(node).value]={first,SourcePosition{position}};
    };visit(visit,0);
    bool ambiguous=false;
    for(unsigned i=0;i<count;++i) {
      scope[i]=i;
      if(count<=5&&(projected&(1U<<i))&&i+1<count&&contains(i,i+1))scope[i]=i+1;
      flow.bindings[id(i).value].scope=scope[i]==i?SourceBindingScope{OriginalBindingScope{SourceRegionId{id(scope[i]).value}}}:
          SourceBindingScope{ProjectedBindingScope{SourceRegionId{id(scope[i]).value}}};
      presence[id(i).value]=count>5||mask&(1U<<i)?SourceBindingPresence::kRetained:SourceBindingPresence::kElided;
      if(i)canonical.push_back({id(*parents[i]),SourceRegionId{id(i).value},id(i)});
      if(presence[id(i).value]==SourceBindingPresence::kRetained)
        for(unsigned j=0;j<i;++j)if(presence[id(j).value]==SourceBindingPresence::kRetained&&scope[i]==scope[j])ambiguous=true;
    }
    if(reverse)std::reverse(canonical.begin(),canonical.end());
    auto facts=std::get<SourceNameFacts>(AnalyzeSourceNames(flow,presence,canonical));
    const auto bytes=facts.allocated_bytes;const auto work=facts.shadows.size()+canonical.size()+presence.size();flow.source_names=std::move(facts.index);
    std::vector<SourceNameQuery> queries;std::vector<SourceNameResolution> expected;
    for(unsigned owner=0;owner<count;++owner) {
      std::optional<unsigned> nearest;
      for(unsigned binding=0;binding<count;++binding)if(presence[id(binding).value]==SourceBindingPresence::kRetained&&contains(scope[binding],owner))
        if(!nearest||contains(scope[*nearest],scope[binding]))nearest=binding;
      for(unsigned binding=0;binding<(count<=5?count:2);++binding) {
        const unsigned target=count<=5?binding:binding?owner:0;
        queries.push_back({id(target),StmtId{id(owner).value}});
        expected.push_back(ambiguous?SourceNameResolution::kAmbiguous:nearest?*nearest==target?SourceNameResolution::kResolved:SourceNameResolution::kShadowed:SourceNameResolution::kUnavailable);
      }
      queries.push_back({NameId{0},StmtId{id(owner).value}});expected.push_back(ambiguous?SourceNameResolution::kAmbiguous:nearest?SourceNameResolution::kShadowed:SourceNameResolution::kResolved);
      queries.push_back({NameId{1},StmtId{id(owner).value}});expected.push_back(SourceNameResolution::kResolved);
    }
    const auto resolved=std::get<SourceNameResults>(ResolveSourceNames(flow,queries));Check(resolved.resolutions==expected);
    if(count>=200||(!mask&&!projected&&!reverse)) {
      Check(std::holds_alternative<SourceNameFacts>(AnalyzeSourceNames(flow,presence,canonical)));
    }
    ++cases;return work;
  };
  for(unsigned encoded=0;encoded<24;++encoded)for(unsigned projected=0;projected<8;++projected)
    for(unsigned mask=0;mask<32;++mask)for(bool reverse:{false,true})run(5,encoded,projected,mask,reverse,false);
  for(bool star:{false,true})for(bool reverse:{false,true}) {
    std::uint64_t previous=0;for(unsigned count:{200U,201U,400U,800U}) {
      const auto work=run(count,0,0,0,reverse,star);if(count==800)Check(work<previous*3);previous=work;
    }
  }
  // Enclosing original environments share the whole body envelope, but retain
  // their canonical self/parameter/capture precedence; unrelated layers do not.
  RecoveryFlow flow{};flow.bindings.resize(3);flow.source_spellings.resize(3,SourceSpellingId{0});
  for(auto& binding:flow.bindings)binding.scope=EnclosingBindingScope{};
  flow.source_name_spellings={SourceSpellingId{0},std::nullopt};flow.source_occurrences={SourcePosition{0}};
  std::vector<SourceBindingPresence> presence(3,SourceBindingPresence::kRetained);
  std::vector<SourceBindingShadow> canonical{{{0},{},SymbolId{1}},{{1},{},SymbolId{2}}};
  auto publish=[&](){auto facts=std::get<SourceNameFacts>(AnalyzeSourceNames(flow,presence,canonical));flow.source_names=std::move(facts.index);};
  const std::vector<SourceNameQuery> queries{{SymbolId{0},StmtId{0}},{SymbolId{1},StmtId{0}},{SymbolId{2},StmtId{0}},{NameId{0},StmtId{0}},{NameId{1},{}}};
  publish();auto results=std::get<SourceNameResults>(ResolveSourceNames(flow,queries)).resolutions;
  Check(results==std::vector<SourceNameResolution>{SourceNameResolution::kShadowed,SourceNameResolution::kShadowed,SourceNameResolution::kResolved,SourceNameResolution::kShadowed,SourceNameResolution::kResolved});
  presence[1]=SourceBindingPresence::kElided;publish();Check(std::get<SourceNameResults>(ResolveSourceNames(flow,queries)).resolutions[2]==SourceNameResolution::kResolved);
  canonical.clear();publish();Check(std::get<SourceNameResults>(ResolveSourceNames(flow,queries)).resolutions[2]==SourceNameResolution::kAmbiguous);
  flow.bindings[2].scope=UnmodeledBindingScope{};publish();Check(std::get<SourceNameResults>(ResolveSourceNames(flow,queries)).resolutions[2]==SourceNameResolution::kUnmodeled);
  flow.source_names.reset();Check(std::get<SourceNameResults>(ResolveSourceNames(flow,queries)).resolutions[2]==SourceNameResolution::kUnmodeled);
  flow.bindings[2].scope=OriginalBindingScope{};publish();Check(std::get<SourceNameResults>(ResolveSourceNames(flow,queries)).resolutions[2]==SourceNameResolution::kUnmodeled);
  RecoveryFlow boundary{};boundary.bindings.resize(1);boundary.bindings[0].scope=OriginalBindingScope{SourceRegionId{0}};
  boundary.source_regions={{{0},{1}}};boundary.source_occurrences={SourcePosition{0},SourcePosition{1}};
  boundary.source_spellings={SourceSpellingId{0}};boundary.source_name_spellings={SourceSpellingId{0}};
  const std::vector<SourceBindingPresence> retained{SourceBindingPresence::kRetained};
  auto index=std::get<SourceNameFacts>(AnalyzeSourceNames(boundary,retained,{}));boundary.source_names=std::move(index.index);
  const std::vector<SourceNameQuery> endpoints{{SymbolId{0},StmtId{0}},{SymbolId{0},StmtId{1}},{NameId{0},StmtId{0}},{NameId{0},StmtId{1}},{SymbolId{0},{}}};
  Check(std::get<SourceNameResults>(ResolveSourceNames(boundary,endpoints)).resolutions==std::vector<SourceNameResolution>{
      SourceNameResolution::kResolved,SourceNameResolution::kUnavailable,SourceNameResolution::kShadowed,SourceNameResolution::kResolved,SourceNameResolution::kUnmodeled});
  for(const auto query:{SourceNameQuery{SymbolId{1},StmtId{0}},SourceNameQuery{NameId{1},StmtId{0}},SourceNameQuery{SymbolId{0},StmtId{2}}}) {
    const std::array queries{query};Check(std::get<TreeStructureError>(ResolveSourceNames(boundary,queries))==TreeStructureError::kOwnership);
  }
  boundary.source_spellings[0]={1};Check(std::get<TreeStructureError>(AnalyzeSourceNames(boundary,retained,{}))==TreeStructureError::kOwnership);
  boundary.source_spellings[0]={0};boundary.bindings[0].scope=ProjectedBindingScope{{1}};
  Check(std::get<TreeStructureError>(AnalyzeSourceNames(boundary,retained,{}))==TreeStructureError::kOwnership);
  boundary.bindings.resize(2);boundary.source_spellings.resize(2,SourceSpellingId{0});boundary.source_regions={{{0},{2}},{{1},{3}}};
  boundary.bindings[0].scope=OriginalBindingScope{SourceRegionId{0}};boundary.bindings[1].scope=ProjectedBindingScope{{1}};
  const std::vector<SourceBindingPresence> crossing(2,SourceBindingPresence::kRetained);
  Check(std::get<TreeStructureError>(AnalyzeSourceNames(boundary,crossing,{}))==TreeStructureError::kOwnership);
  RecoveryFlow empty{};empty.source_name_spellings={std::nullopt};auto empty_names=std::get<FlowBindingNames>(AnalyzeFlowBindingNames(empty,{}));empty.source_names=std::move(empty_names.index);
  const std::array free{SourceNameQuery{NameId{0},{}}};Check(std::get<SourceNameResults>(ResolveSourceNames(empty,free)).resolutions[0]==SourceNameResolution::kResolved);
  std::cout<<"independent current source name cases "<<cases<<'\n';
}
void RetirementOracle() {
  std::uint64_t cases=0;
  // Slow independent lexical-ancestry fixed point, test-only. Each source name
  // is resolved from retained bindings rather than production range indexes.
  for(unsigned count=2;count<=6;++count)for(unsigned layout=0;layout<4;++layout)
  for(unsigned mask=0;mask<(1U<<(count-1));++mask)for(unsigned pattern=0;pattern<8;++pattern)for(bool reverse:{false,true}) {
    const auto id=[&](unsigned i){return SymbolId{reverse?count-1-i:i};};
    RecoveryFlow flow{};flow.bindings.resize(count);flow.source_regions.resize(count);flow.source_occurrences.resize(count);
    flow.source_spellings.resize(count);flow.source_name_spellings={SourceSpellingId{0},SourceSpellingId{1}};
    flow.binding_presence.assign(count,SourceBindingPresence::kRetained);
    std::vector<std::optional<unsigned>> parents(count);std::vector<unsigned> spelling(count),scope(count);
    for(unsigned i=1;i<count;++i)parents[i]=layout==0?0:layout==1?i-1:layout==2?(i-1)/2:(i+pattern)%i;
    const auto contains=[&](unsigned outer,unsigned inner){auto at=std::optional{inner};while(at){if(*at==outer)return true;at=parents[*at];}return false;};
    std::size_t cursor=0;
    const auto visit=[&](auto&& self,unsigned node)->void {
      const SourcePosition first{cursor++};flow.source_occurrences[node]=first;
      for(unsigned child=node+1;child<count;++child)if(parents[child]==node)self(self,child);
      flow.source_regions[node]={first,SourcePosition{cursor}};
    };visit(visit,0);
    std::vector<SourceRetirement> candidates(count,SourceRetirement::kFixed);
    std::vector<bool> retained(count,true);
    for(unsigned i=0;i<count;++i){spelling[i]=(pattern>> (i%3))&1;scope[i]=(pattern&4)&&i+1<count&&contains(i,i+1)?i+1:i;flow.source_spellings[id(i).value]={spelling[i]};flow.bindings[id(i).value].scope=scope[i]==i?SourceBindingScope{OriginalBindingScope{SourceRegionId{i}}}:SourceBindingScope{ProjectedBindingScope{SourceRegionId{scope[i]}}};
      if(i&&(mask&(1U<<(i-1)))){candidates[id(i).value]=SourceRetirement::kProposed;retained[i]=false;}}
    for(unsigned i=1;i<count;++i){auto outer=parents[i];while(outer&&spelling[*outer]!=spelling[i])outer=parents[*outer];if(outer)flow.source_shadows.push_back({id(*outer),SourceRegionId{i},id(i)});}
    auto original=std::get<SourceNameFacts>(AnalyzeSourceNames(flow,flow.binding_presence,flow.source_shadows));flow.source_names=std::move(original.index);
    std::vector<SourceRetirementQuery> queries;std::vector<SourceRetentionDemand> demands;
    for(unsigned i=1;i<count;++i)if(candidates[id(i).value]==SourceRetirement::kProposed) {
      const auto condition=pattern&1?std::optional{id(i==count-1?1:i+1)}:std::nullopt;
      for(unsigned owner=0;owner<count;++owner)for(unsigned root=0;root<count;++root)if(candidates[id(root).value]==SourceRetirement::kFixed)queries.push_back({{pattern&2?std::variant<SymbolId,NameId>{NameId{spelling[root]}}:std::variant<SymbolId,NameId>{id(root)},StmtId{owner}},id(i),condition});
      if(pattern&4)demands.push_back({id(i),i==1?std::nullopt:std::optional{id(i-1)}});
    }
    const auto active=[&](std::optional<SymbolId> condition){return !condition||retained[reverse?count-1-condition->value:condition->value];};
    bool changed=true;
    while(changed){changed=false;
      const auto keep=[&](SymbolId binding){const auto i=reverse?count-1-binding.value:binding.value;if(!retained[i]){retained[i]=true;changed=true;}};
      for(const auto& demand:demands)if(active(demand.retained_by))keep(demand.binding);
      for(const auto& query:queries)if(active(query.retained_by)) {
        const unsigned owner=query.lookup.owner->value;
        const auto* symbol=std::get_if<SymbolId>(&query.lookup.name);const auto root=symbol?std::optional<unsigned>{reverse?count-1-symbol->value:symbol->value}:std::nullopt;
        const auto name=root?spelling[*root]:std::get<NameId>(query.lookup.name).value;
        std::optional<unsigned> selected;bool ambiguous=false;
        for(unsigned binding=0;binding<count;++binding)if(retained[binding]&&spelling[binding]==name) {
          for(unsigned other=0;other<binding;++other)if(retained[other]&&spelling[other]==name&&scope[other]==scope[binding])ambiguous=true;
          if(contains(scope[binding],owner)&&(!selected||contains(scope[*selected],scope[binding])))selected=binding;
        }
        const bool valid=!ambiguous&&(root?selected==root:!selected);
        if(!valid)keep(query.binding);
      }
    }
    auto analyzed=AnalyzeSourceNameRetirement(flow,candidates,queries,demands);Check(std::holds_alternative<SourceNameRetirement>(analyzed));const auto result=std::get<SourceNameRetirement>(std::move(analyzed));
    for(unsigned i=0;i<count;++i)Check((result.presence[id(i).value]==SourceBindingPresence::kRetained)==retained[i]);++cases;
    if(count==4&&layout==1&&mask==7&&pattern==4&&!reverse) {
      Check(std::holds_alternative<SourceNameRetirement>(AnalyzeSourceNameRetirement(flow,candidates,queries,demands)));
      auto invalid=candidates;invalid[0]=SourceRetirement::kProposed;Check(std::get<TreeStructureError>(AnalyzeSourceNameRetirement(flow,invalid,queries,demands))==TreeStructureError::kOwnership);
      auto bad=queries;bad[0].retained_by=SymbolId{count};Check(std::get<TreeStructureError>(AnalyzeSourceNameRetirement(flow,candidates,bad,demands))==TreeStructureError::kOwnership);
    }
  }
  // A name-activation chain and conditional-copy chain share one bounded queue.
  // Each query is invalidated once even with nested overlap; fixed descendants
  // partition unaffected queries away from ancestor activations.
  std::uint64_t previous=0;
  for(unsigned count:{200U,201U,400U,800U,1600U}) {
    RecoveryFlow flow{};flow.bindings.resize(count+1);flow.source_spellings.resize(count+1,SourceSpellingId{0});
    flow.binding_presence.resize(count+1,SourceBindingPresence::kRetained);flow.source_regions.resize(count+1);flow.source_occurrences.resize(count);
    std::vector<SourceRetirement> candidates(count+1,SourceRetirement::kProposed);candidates[0]=SourceRetirement::kFixed;
    for(unsigned i=0;i<=count;++i){flow.bindings[i].scope=OriginalBindingScope{SourceRegionId{i}};flow.source_regions[i]={{i},{2*count+1-i}};if(i)flow.source_shadows.push_back({{i-1},SourceRegionId{i},SymbolId{i}});}
    std::vector<SourceRetirementQuery> queries;
    for(unsigned i=1;i<=count;++i){flow.source_occurrences[i-1]=SourcePosition{i};queries.push_back({{SymbolId{0},StmtId{i-1}},SymbolId{i==count?count:i+1},{}});}
    auto original=std::get<SourceNameFacts>(AnalyzeSourceNames(flow,flow.binding_presence,flow.source_shadows));flow.source_names=std::move(original.index);
    const std::array demands{SourceRetentionDemand{SymbolId{1},{}}};
    auto result=std::get<SourceNameRetirement>(AnalyzeSourceNameRetirement(flow,candidates,queries,demands));
    for(const auto presence:result.presence)Check(presence==SourceBindingPresence::kRetained);

    std::cout<<"name retirement size "<<count<<" work "<<result.work<<'\n';
  }
  for(unsigned variant=0;variant<3;++variant) {
    RecoveryFlow flow{};flow.bindings.resize(4);flow.binding_presence.assign(4,SourceBindingPresence::kRetained);
    flow.source_spellings={{0},{0},{1},{1}};flow.source_name_spellings={SourceSpellingId{0},std::nullopt};
    flow.source_regions={{{0},{10}},{{1},{9}},{{2},{8}},{{3},{7}}};flow.source_occurrences={SourcePosition{5}};
    for(unsigned i=0;i<4;++i)flow.bindings[i].scope=OriginalBindingScope{SourceRegionId{i}};
    if(variant==1)flow.bindings[1].scope=UnmodeledBindingScope{};
    if(variant==2)flow.bindings[1].scope=ProjectedBindingScope{{0}};
    flow.source_shadows={{{0},SourceRegionId{1},SymbolId{1}},{{2},SourceRegionId{3},SymbolId{3}}};
    auto original=std::get<SourceNameFacts>(AnalyzeSourceNames(flow,flow.binding_presence,flow.source_shadows));flow.source_names=std::move(original.index);
    const std::array candidates{SourceRetirement::kFixed,SourceRetirement::kProposed,SourceRetirement::kProposed,SourceRetirement::kProposed};
    // Query 3 fails while its owner 2 is absent, installing a latent demand.
    const std::array queries{SourceRetirementQuery{{SymbolId{0},StmtId{0}},SymbolId{3},SymbolId{2}},SourceRetirementQuery{{SymbolId{0},StmtId{0}},SymbolId{2},{}}};
    const std::array seeds{SourceRetentionDemand{SymbolId{1},{}}};
    auto result=std::get<SourceNameRetirement>(AnalyzeSourceNameRetirement(flow,candidates,queries,seeds));
    for(const auto presence:result.presence)Check(presence==SourceBindingPresence::kRetained);
    auto inert=std::get<SourceNameRetirement>(AnalyzeSourceNameRetirement(flow,candidates,queries,{}));
    Check(inert.presence[1]==SourceBindingPresence::kElided&&inert.presence[2]==SourceBindingPresence::kElided&&inert.presence[3]==SourceBindingPresence::kElided);
    flow.source_names.reset();auto gap=std::get<SourceNameRetirement>(AnalyzeSourceNameRetirement(flow,candidates,queries,{}));for(const auto presence:gap.presence)Check(presence==SourceBindingPresence::kRetained);
  }
  std::cout<<"independent name retirement cases "<<cases<<'\n';
}
void SpellingOracle() {
  const auto run=[](unsigned count,unsigned encoded,unsigned pattern,bool reverse) {
    const auto index=[&](unsigned i){return reverse?count-1-i:i;};
    FunctionTree tree{};tree.parameter_scope={count};tree.body_scope={index(0)};
    tree.scopes.resize(count+1);tree.scopes[count]={ScopeKind::kParameters,{}};
    tree.names={u"left",u"right",u"left"};tree.symbols.resize(count);
    std::vector<std::optional<unsigned>> parents(count);
    for(unsigned i=0;i<count;++i) {
      if(i){parents[i]=encoded%i;encoded/=i;}
      tree.scopes[index(i)]={i?ScopeKind::kBlock:ScopeKind::kFunctionBody,ScopeId{i?index(*parents[i]):count}};
      tree.symbols[index(i)]={{index(i)},{pattern%3},BindingKind::kCompilerTemporary,DeclarationKind::kLet,
          NameEvidence::kSynthesized,TemporaryReason::kMultipleUses};pattern/=3;
    }
    const auto facts=AnalyzeTreeSpellings(tree);
    Check(facts.names[0] == facts.names[2]);
    const auto bad_presence=[&](std::vector<SourceBindingPresence> presence) {
      bool rejected=false;try{TreeScopeCheck checker(tree,presence);}
      catch(TreeStructureError error){rejected=error==TreeStructureError::kOwnership;}Check(rejected);
    };
    bad_presence(std::vector<SourceBindingPresence>(count+1,SourceBindingPresence::kRetained));
    bad_presence(std::vector<SourceBindingPresence>(count,static_cast<SourceBindingPresence>(255)));
    for(unsigned i=0;i<count;++i) {
      const auto& name=tree.names[tree.symbols[index(i)].name.value];
      std::optional<SymbolId> expected;auto parent=parents[i];
      while(parent){if(tree.names[tree.symbols[index(*parent)].name.value]==name){expected=SymbolId{index(*parent)};break;}parent=parents[*parent];}
      unsigned matches=0;for(const auto& symbol:tree.symbols)matches+=tree.names[symbol.name.value]==name;
      Check(facts.shadowed[index(i)]==expected);Check(bool(facts.unique[index(i)])==(matches==1));
      Check(facts.names[tree.symbols[index(i)].name.value]==facts.bindings[index(i)]);
    }
    // Every retained-name mask is checked independently of production's forest.
    if(count==5)for(unsigned mask=0;mask<32;++mask) {
      std::vector<SourceBindingPresence> presence(count);
      for(unsigned i=0;i<count;++i)presence[index(i)]=mask&(1U<<i)?SourceBindingPresence::kRetained:SourceBindingPresence::kElided;
      std::vector<TreeScopedReference> queries;std::vector<TreeScopedName> names;
      std::vector<bool> expected,free;
      for(unsigned scope=0;scope<count;++scope)for(unsigned binding=0;binding<count;++binding) {
        const auto name=tree.symbols[index(binding)].name;
        auto owner=std::optional{scope};std::optional<SymbolId> nearest;
        while(owner){if((mask&(1U<<*owner))&&tree.names[tree.symbols[index(*owner)].name.value]==tree.names[name.value]){nearest=SymbolId{index(*owner)};break;}owner=parents[*owner];}
        queries.push_back({SymbolId{index(binding)},ScopeId{index(scope)}});names.push_back({name,ScopeId{index(scope)}});
        expected.push_back(nearest==SymbolId{index(binding)});free.push_back(!nearest);
      }
      const auto resolved=ResolveTreeReferences(tree,queries,presence);
      const auto resolved_names=ResolveTreeNames(tree,names,presence);
      for(unsigned i=0;i<queries.size();++i){Check(bool(resolved[i])==expected[i]);Check(bool(resolved_names[i])==free[i]);}
    }
  };
  for(unsigned encoded=0;encoded<24;++encoded)for(unsigned pattern=0;pattern<27;++pattern)
    for(bool reverse:{false,true})run(5,encoded,pattern,reverse);
  for(unsigned count:{200U,201U,400U,800U})for(bool reverse:{false,true})run(count,1,1,reverse);
}
void StorageNameOracle() {
  std::uint64_t cases=0;
  for(unsigned count=1;count<=4;++count)for(unsigned encoded=0;encoded<(1U<<(count*2));++encoded)
    for(unsigned positions=0;positions<(1U<<count);++positions)for(bool reverse:{false,true}) {
      const auto index=[&](unsigned i){return reverse?count-1-i:i;};
      BindingInterference graph;std::vector<StorageBinding> bindings(count);
      std::vector<StorageShadow> shadows;std::vector<StorageReference> reads;
      unsigned word=encoded;
      for(unsigned i=0;i<count;++i) {
        const SymbolId id{index(i)};bindings[id.value].eligible=true;
        bindings[id.value].unique_spelling=false;bindings[id.value].native_declaration=i%2==0;
        bindings[id.value].initialization_order=i+1;
        reads.push_back({id,SourcePosition{positions&(1U<<i)?2U:0U}});
        switch(word%4) {
          case 0:break;
          case 1:shadows.push_back({id,SourceRegion{{0},{1}}});break;
          case 2:shadows.push_back({id,SourceRegion{{2},{3}}});break;
          case 3:shadows.push_back({id,{}});break;
        }
        word/=4;if(i)graph.affinities.push_back({SymbolId{index(0)},id,false});
      }
      const auto rank=[&](unsigned candidate) {
        bool visible=true;
        for(const auto& shadow:shadows)if(shadow.binding.value==candidate) {
          if(!shadow.region)visible=false;
          else for(const auto& read:reads)if(read.position>=shadow.region->first&&read.position<shadow.region->last)visible=false;
        }
        return std::tuple{!visible,!bindings[candidate].native_declaration,*bindings[candidate].initialization_order,candidate};
      };
      unsigned expected=0;for(unsigned i=1;i<count;++i)if(rank(i)<rank(expected))expected=i;
      const auto result=std::get<StorageCoalescing>(PlanStorageCoalescing(graph,bindings,StorageNames{shadows,reads}));
      for(unsigned i=0;i<count;++i)Check(result.storage[i]==(i==expected?std::nullopt:std::optional{SymbolId{expected}}));
      if(count==4&&!encoded&&!positions&&!reverse) {
      }
      ++cases;
    }
  std::cout<<"independent storage name cases "<<cases<<'\n';
}
void StoragePrerequisitePreference() {
  unsigned cases=0;
  for(unsigned availability=0;availability<16;++availability)for(unsigned names=0;names<4;++names)for(unsigned style=0;style<4;++style)for(bool reverse:{false,true}) {
    const auto id=[&](unsigned i){return SymbolId{reverse?1-i:i};};
    BindingInterference facts;facts.affinities.push_back({id(0),id(1),false});
    std::array<StorageBinding,2> bindings;std::vector<StorageShadow> shadows;
    const std::array reads{StorageReference{id(0),{2}},StorageReference{id(1),{2}}};
    for(unsigned i=0;i<2;++i) {
      auto& binding=bindings[id(i).value];binding.eligible=true;binding.reference_region=SourceRegion{{2},{3}};
      binding.binding_region=availability&(1U<<i)?SourceRegion{{0},{4}}:SourceRegion{{0},{1}};
      binding.reachable_references=CompletionRegion{2,3};binding.initialized_region=availability&(1U<<(i+2))?CompletionRegion{0,4}:CompletionRegion{0,1};
      binding.unique_spelling=(style&(1U<<i))!=0;binding.native_declaration=i==0;binding.initialization_order=i+1;
      if(names&(1U<<i))shadows.push_back({id(i),SourceRegion{{2},{3}}});
    }
    const auto rank=[&](unsigned i){const bool feasible=(availability&(1U<<i))&&(availability&(1U<<(i+2)));return std::tuple{!feasible,(names&(1U<<i))!=0,!(style&(1U<<i)),i!=0,i,id(i).value};};
    const auto winner=rank(0)<rank(1)?id(0):id(1);
    const auto result=std::get<StorageCoalescing>(PlanStorageCoalescing(facts,bindings,StorageNames{shadows,reads}));
    for(unsigned i=0;i<2;++i)Check(result.storage[i]==(i==winner.value?std::nullopt:std::optional{winner}));++cases;
  }
  std::cout<<"independent storage prerequisite ranks "<<cases<<'\n';
}
void StorageInitializationSubsets() {
  unsigned cases=0;
  for(unsigned edges=0;edges<4;++edges)for(unsigned roots=0;roots<4;++roots)for(unsigned mask=0;mask<4;++mask) {
    RecoveryFlow flow{};flow.entry={0};flow.events.resize(7);flow.statements.resize(4);flow.bindings.resize(4);
    for(unsigned i=0;i<6;++i)Link(flow,i,i+1);
    if(edges&1){Link(flow,0,2);flow.edges.back().completion=FlowCompletion::kThrow;}
    if(edges&2){Link(flow,5,2);flow.edges.back().completion=FlowCompletion::kResumeNext;}
    for(unsigned i=0;i<4;++i){flow.bindings[i]={BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate,StmtId{i}};flow.definitions.push_back({{i+1},{i},FlowDefinitionKind::kUndefined,{},{},StmtId{i}});flow.events[i+1].definition=FlowDefinitionId{i};}
    flow.events[5].read=SymbolId{2};flow.events[6].read=SymbolId{3};
    const auto reachable=[&](unsigned removed,unsigned destination){std::array<bool,7> seen{};std::vector<unsigned> pending{0};seen[0]=true;while(!pending.empty()){const auto from=pending.back();pending.pop_back();for(const auto& edge:flow.edges)if(edge.from.value==from&&edge.to.value!=removed&&!seen[edge.to.value]){seen[edge.to.value]=true;pending.push_back(edge.to.value);}}return seen[destination];};
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    const std::array<LiveBinding,4> queries{{{{3},{0}},{{3},{1}},{{4},{0}},{{4},{1}}}};
    const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow,queries));
    std::array<std::optional<SymbolId>,4> proposal{};proposal[2]=SymbolId{roots&1};proposal[3]=SymbolId{(roots>>1)&1};
    const auto full=std::get<StorageInitializations>(PlanStorageInitializations(flow,live,initialized,proposal));
    for(unsigned i=0;i<2;++i)if(!(mask&(1U<<i)))proposal[i+2].reset();
    const auto subset=std::get<StorageInitializations>(PlanStorageInitializations(flow,live,initialized,proposal));
    for(unsigned i=2;i<4;++i) {
      const bool blocked=proposal[i]&&reachable(proposal[i]->value+1,i+1);
      Check(bool(subset.blocked[i])==blocked);Check(subset.stores[i]==(proposal[i]&&!blocked?proposal[i]:std::nullopt));
      if(proposal[i])Check(subset.stores[i]==full.stores[i]&&subset.blocked[i]==full.blocked[i]);
    }
    ++cases;
  }
  std::cout<<"independent storage initialization subsets "<<cases<<'\n';
}
void StorageNameHoles() {
  for(bool observed:{false,true})for(bool reverse:{false,true}) {
    std::uint64_t previous=0;
    for(unsigned count:{2U,200U,201U,400U,800U}) {
      const auto id=[&](unsigned i){return SymbolId{reverse?count-1-i:i};};
      BindingInterference graph;std::vector<StorageBinding> bindings(count);
      std::vector<StorageShadow> shadows;std::vector<StorageReference> reads;
      for(unsigned i=0;i<count;++i) {
        bindings[id(i).value].eligible=true;bindings[id(i).value].unique_spelling=i!=0;
        bindings[id(i).value].initialization_order=i+1;
        // Group uses are at 0 and 2: the hole [1,2) lies inside the bounding
        // extent but contains no use. A min/max visibility approximation fails.
        const auto hidden=i==0?(observed?SourceRegion{{2},{3}}:SourceRegion{{1},{2}}):
            i==1?(observed?SourceRegion{{3},{4}}:SourceRegion{{2},{3}}):SourceRegion{{0},{1}};
        shadows.push_back({id(i),hidden});
        reads.push_back({id(i),{i+1==count?2U:0U}});
        if(i)graph.affinities.push_back({id(0),id(i),false});
      }
      if(reverse){std::reverse(graph.affinities.begin(),graph.affinities.end());std::reverse(reads.begin(),reads.end());std::reverse(shadows.begin(),shadows.end());}
      const auto plan=std::get<StorageCoalescing>(PlanStorageCoalescing(graph,bindings,StorageNames{shadows,reads}));
      const auto expected=id(observed?1:0);
      for(unsigned i=0;i<count;++i)Check(plan.storage[i]==(SymbolId{i}==expected?std::nullopt:std::optional{expected}));

    }
  }
}
void InitialValueObligations() {
  for(bool needed:{false,true})for(bool private_binding:{false,true})
    for(bool inert:{false,true})for(bool required:{false,true})for(bool modeled:{false,true}) {
      RecoveryFlow flow{};FlowDemand demand;
      flow.bindings.push_back({BindingKind::kCompilerTemporary,
          private_binding?FlowBindingExposure::kPrivate:FlowBindingExposure::kObservable});
      flow.events.resize(1);flow.events[0].discarded=DiscardedId{0};
      flow.definitions.push_back({{0},{0},FlowDefinitionKind::kInitializer,{},ExprId{7},StmtId{2},{},
          inert?FlowWriteEffect::kInert:FlowWriteEffect::kObservable});
      flow.discarded.push_back({{2},required?ExpressionEvaluation::kRequired:ExpressionEvaluation::kInert,
          modeled?std::optional{SymbolId{0}}:std::nullopt,ExprId{7}});
      demand.definitions={std::uint8_t(needed)};demand.retained={std::uint8_t(required)};
      const auto result=std::get<DefinitionElisions>(PlanDefinitionElisions(flow,demand));
      const bool remove=!needed&&private_binding&&inert&&modeled;
      Check(result.initial_values.size()==std::size_t(remove));
      if(remove)Check(result.initial_values[0].evaluation==(required?std::optional{ExprId{7}}:std::nullopt));
    }
  // Outlining a required RHS must survive both binding removal and later
  // dead-slot-write removal. Neither decision can erase its evaluation.
  RecoveryFlow flow{};flow.bindings={{BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate}};
  flow.events.resize(1);flow.events[0].definition=FlowDefinitionId{0};flow.events[0].discarded=DiscardedId{0};
  flow.discarded={{{2},ExpressionEvaluation::kRequired,SymbolId{0},ExprId{7}}};
  flow.definitions={{{0},{0},FlowDefinitionKind::kUndefined,{},{},StmtId{2},{},FlowWriteEffect::kInert}};
  FlowDemand demand;demand.definitions={0};demand.retained={1};
  const auto binding=std::get<BindingElisions>(FindUnusedBindings(flow,demand));
  Check(binding.declarations.size()==1&&binding.declarations[0].value==ExprId{7});
  flow.definitions[0].kind=FlowDefinitionKind::kUndefinedStore;flow.discarded[0].initializer.reset();
  const auto store=std::get<DefinitionElisions>(PlanDefinitionElisions(flow,demand));
  Check(store.writes.size()==1&&store.writes[0].value==ExprId{7}&&store.statements.empty());

  // Elide both values on one unchanged flow while retaining the initializer's
  // declaration commit and the effects at both RHS occurrences.
  flow.events.resize(2);
  flow.events[1].discarded=DiscardedId{1};
  flow.discarded.push_back({{3},ExpressionEvaluation::kRequired,SymbolId{0},ExprId{8}});
  flow.definitions.push_back({{1},{0},FlowDefinitionKind::kInitializer,{},ExprId{8},StmtId{3},{},FlowWriteEffect::kInert});
  demand.definitions.push_back(0);
  demand.retained.push_back(1);
  const auto together=std::get<DefinitionElisions>(PlanDefinitionElisions(flow,demand));
  Check(together.writes==store.writes&&together.statements.empty());
  Check(together.initial_values.size()==1&&together.initial_values[0].statement==StmtId{3}&&
      together.initial_values[0].evaluation==ExprId{8});
}
void ProjectedBindingRetirement() {
  for (const bool keep_rhs : {false, true}) for (const bool remove_read : {false, true}) {
    RecoveryFlow flow{};
    flow.statements.resize(4);
    flow.expressions.resize(4);
    flow.events.resize(4);
    flow.bindings = {{BindingKind::kCompilerTemporary, FlowBindingExposure::kPrivate},
                     {BindingKind::kCompilerTemporary, FlowBindingExposure::kPrivate}};
    flow.definitions = {{{0},{0},FlowDefinitionKind::kInitializer,{},ExprId{0},StmtId{0},ExprId{1},FlowWriteEffect::kInert},
                        {{1},{1},FlowDefinitionKind::kUndefined,{},{},StmtId{1}}};
    flow.events[0].definition = FlowDefinitionId{0};
    flow.events[0].discarded = DiscardedId{0};
    flow.events[1].definition = FlowDefinitionId{1};
    flow.events[2].read = SymbolId{1};
    flow.events[2].discarded = DiscardedId{1};
    flow.events[3].read = SymbolId{0};
    flow.events[3].discarded = DiscardedId{1};
    flow.discarded = {{{0},ExpressionEvaluation::kRequired,SymbolId{0},ExprId{0}}, {{2}}};
    FlowDemand demand;
    demand.definitions = {0,0};
    demand.retained = {std::uint8_t(keep_rhs),std::uint8_t(!remove_read)};
    const auto edits = std::get<DefinitionElisions>(PlanDefinitionElisions(flow,demand));
    auto rebuilt = flow;
    rebuilt.definitions[0].kind = FlowDefinitionKind::kUndefined;
    rebuilt.definitions[0].write.reset();
    if (!keep_rhs) rebuilt.events[0].discarded.reset();
    if (remove_read) {
      rebuilt.events[2].read.reset();
      rebuilt.events[3].read.reset();
    }
    const auto expected = std::get<BindingElisions>(FindUnusedBindings(rebuilt,demand));
    Check(std::get<TreeStructureError>(FindUnusedBindings(rebuilt,demand,edits)) ==
          TreeStructureError::kOwnership);
    const auto actual = std::get<BindingElisions>(FindUnusedBindings(flow,demand,edits));
    Check(actual.declarations==expected.declarations);
    Check(actual.declarations.size()==(remove_read?2U:0U));
  }
}
void DefinitionSites() {
  // Cartesian semantic obligations: site representation cannot decide whether
  // a value write is removable. Completion/updates and observable writes stay.
  for(const auto kind:{FlowDefinitionKind::kParameter,FlowDefinitionKind::kUndefined,
      FlowDefinitionKind::kInitializer,FlowDefinitionKind::kAssignment,FlowDefinitionKind::kUpdate,
      FlowDefinitionKind::kCatch,FlowDefinitionKind::kUndefinedStore,FlowDefinitionKind::kFunctionSelf})
    for(bool statement:{false,true})for(bool needed:{false,true})for(bool inert:{false,true}) {
      RecoveryFlow flow{};FlowDemand demand;flow.events.resize(1);
      flow.definitions.push_back({{0},{0},kind,{},kind==FlowDefinitionKind::kUndefinedStore?std::nullopt:std::optional{ExprId{9}},
          statement?std::optional{StmtId{4}}:std::nullopt,
          statement?std::nullopt:std::optional{ExprId{3}},
          inert?FlowWriteEffect::kInert:FlowWriteEffect::kObservable});
      demand.definitions.push_back(needed);
      const auto result=std::get<DefinitionElisions>(PlanDefinitionElisions(flow,demand));
      const bool remove=!needed&&inert&&(kind==FlowDefinitionKind::kAssignment||kind==FlowDefinitionKind::kUndefinedStore);
      Check(result.writes.size()==std::size_t(remove));
      Check(result.initial_values.empty()); // Value-only graphs lack binding exposure.
      if(remove) {
        Check(result.writes[0].site==(statement?FlowReferenceSite{StmtId{4}}:FlowReferenceSite{ExprId{3}}));
        Check(result.writes[0].value==flow.definitions[0].value);
      }
    }
}
void LongPredecessorChain() {
  // The backward walk reaches two writes and an already visited back edge.
  // Exercise both a fresh and an already known final predecessor.
  constexpr unsigned tail = 65536;
  for (bool cycle_last : {false, true}) {
    RecoveryFlow flow{};
    flow.events.resize(tail + 1);
    flow.bindings = {{BindingKind::kCompilerTemporary}};
    if (cycle_last) Link(flow, tail, 2);
    for (unsigned i = 0; i < 2; ++i) {
      flow.events[i].definition = FlowDefinitionId{i};
      flow.definitions.push_back({{i}, {0}, FlowDefinitionKind::kAssignment, {}, {}, {}});
      Link(flow, i, 2);
    }
    if (!cycle_last) Link(flow, tail, 2);
    for (unsigned i = 2; i < tail; ++i) Link(flow, i, i + 1);
    flow.events[tail].read = SymbolId{0};
    const auto live = std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    Check(live.live_in.size() == tail - 1);
    Check(live.live_definitions.size() == 2 && live.live_definitions[0] && live.live_definitions[1]);
    const auto demand = std::get<FlowDemand>(AnalyzeFlowDemand(flow));
    Check(demand.definitions == live.live_definitions);
  }
}
void Scaling() {
  LongPredecessorChain();
  std::uint64_t previous=0;
  for(unsigned size:{200U,201U,400U,800U,1600U})for(bool reverse:{false,true}) {
    RecoveryFlow graph{};graph.events.resize(size);graph.bindings={{BindingKind::kCompilerTemporary}};
    const auto point=[&](unsigned i){return reverse?size-1-i:i;};
    std::vector<ReachingDefinition> expected;
    for(unsigned i=0;i<size;++i) {
      const auto at=point(i);
      if(i%2==0){graph.events[at].definition=FlowDefinitionId{static_cast<std::uint32_t>(graph.definitions.size())};
        graph.definitions.push_back({{at},{0},FlowDefinitionKind::kAssignment,{},{},{}});}
      else {graph.events[at].read=SymbolId{0};expected.push_back({{at},{i/2}});}
      if(i)Link(graph,point(i-1),at);
    }
    std::sort(expected.begin(),expected.end());
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(graph));
    const auto definitions=std::get<FlowDefinitions>(AnalyzeFlowDefinitions(graph,live));
    Check(definitions.reads==expected);
    Check(std::count(live.live_definitions.begin(),live.live_definitions.end(),1)==size/2);
    const auto dominance=std::get<FlowDominance>(AnalyzeFlowDominance(graph));
    Check(dominance.Tree().nodes.size()==size);
    if(!reverse){const auto work=graph.events.size()+graph.edges.size();
      if(size>=800)Check(work<previous*3);previous=work;
      std::cout<<"flow facts size "<<size<<" work "<<work<<'\n';}
  }
}
void SparseProjection() {
  constexpr std::uint32_t count = 1024;
  FunctionTree tree{};
  tree.callable = CallableKind::kFunction;
  tree.strictness = Strictness::kStrict;
  tree.parameter_scope = {0};
  tree.body_scope = {1};
  tree.body = {0};
  tree.scopes = {{ScopeKind::kParameters, {}}, {ScopeKind::kFunctionBody, ScopeId{0}}};
  tree.names = {u"input"};
  tree.origins = {OriginalSite{{0}, {0}}};
  tree.symbols = {{{0}, {0}, BindingKind::kParameter, DeclarationKind::kParameter, NameEvidence::kMetadata, {}}};
  tree.parameters = {{{0}, {}, false}};
  tree.statements.push_back({BlockStmt{{1}, 0, count}, {0}});
  for (std::uint32_t i = 0; i < count; ++i) {
    tree.expressions.push_back({SymbolExpr{{0}}, {0}});
    tree.statements.push_back({ExpressionStmt{{i}}, {0}});
    tree.children.push_back({i + 1});
  }
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  std::vector<std::optional<SymbolId>> aliases(1);
  std::vector<std::optional<PrimitiveId>> literals(1);
  std::vector<std::optional<ExprId>> replacements(count);
  std::vector<std::uint8_t> omitted(count + 1, 1), normal(count);
  omitted.front() = 0;
  std::vector<ExpressionEvaluation> evaluations(count, ExpressionEvaluation::kRequired);
  const LegacyFlowProjection projection{aliases, literals, replacements, omitted, evaluations, normal};
  auto sparse = std::get<RecoveryFlow>(BuildRecoveryFlow(tree, projection));
  Check(sparse.references.empty());
  const auto sparse_edges = sparse.edges.size();
  std::fill(omitted.begin(), omitted.end(), 0);
  auto full = std::get<RecoveryFlow>(BuildRecoveryFlow(tree, projection, std::move(sparse)));
  Check(full.references.size() == count && full.edges.size() > sparse_edges);
  const auto edges = full.edges.size();
  const auto events = full.events.size();
  const auto fresh = std::get<RecoveryFlow>(BuildRecoveryFlow(tree, projection));
  Check(edges == fresh.edges.size() && events == fresh.events.size());
  Check(full.expressions == fresh.expressions && full.statements == fresh.statements);
  std::fill(omitted.begin() + 1, omitted.end(), 1);
  auto reset = std::get<RecoveryFlow>(BuildRecoveryFlow(tree, projection, std::move(full)));
  Check(reset.references.empty() && reset.edges.size() == sparse_edges);

  // A standalone rebuild may take the current graph's domain column or
  // a subrange of it. Transferring ownership must preserve the input.
  using K = analysis::ValueKinds;
  auto borrowed = projection;
  reset.normal_kinds.assign(count + 1, K::Number());
  reset.normal_kinds.front() = K::Language();
  reset.normal_kinds.back() = K::Boolean();
  const auto* storage = reset.normal_kinds.data();
  borrowed.normal_kinds = std::span<const K>(reset.normal_kinds).subspan(1);
  auto shifted = std::get<RecoveryFlow>(BuildRecoveryFlow(tree, borrowed, std::move(reset)));
  Check(shifted.normal_kinds.size() == count && shifted.normal_kinds.data() == storage);
  Check(shifted.normal_kinds.front() == K::Number() && shifted.normal_kinds.back() == K::Boolean());
  borrowed.normal_kinds = shifted.normal_kinds;
  auto same = std::get<RecoveryFlow>(BuildRecoveryFlow(tree, borrowed, std::move(shifted)));
  Check(same.normal_kinds.data() == storage && same.normal_kinds.back() == K::Boolean());
  auto empty = std::get<RecoveryFlow>(BuildRecoveryFlow(tree, projection, std::move(same)));
  Check(empty.normal_kinds.empty());
}
void SourceEvents() {
  SparseProjection();
  FunctionTree tree{};tree.callable=CallableKind::kFunction;tree.strictness=Strictness::kStrict;
  tree.parameter_scope={0};tree.body_scope={1};tree.body={0};
  tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}}};
  tree.names={u"input",u"x",u"y"};tree.origins={OriginalSite{{0},{0}}};
  tree.symbols={{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kMetadata,{}},
    {{1},{1},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses},
    {{1},{2},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses}};
  tree.parameters={{{0},{},false}};
  tree.expressions={{SymbolExpr{{0}},{0}},{AssignmentExpr{SymbolTarget{{1}},{0}},{0}},
    {SymbolExpr{{1}},{0}},{AssignmentExpr{SymbolTarget{{2}},{2}},{0}},
    {UpdateExpr{{2},UpdateDirection::kIncrement,UpdateResult::kPrefix},{0}},{SymbolExpr{{2}},{0}}};
  tree.statements={{BlockStmt{{1},0,6},{0}},{DeclarationStmt{{1},{}},{0}},{DeclarationStmt{{2},{}},{0}},
    {ExpressionStmt{{1}},{0}},{ExpressionStmt{{3}},{0}},{ExpressionStmt{{4}},{0}},{ReturnStmt{ExprId{5}},{0}}};
  tree.children={{1},{2},{3},{4},{5},{6}};
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  std::vector<std::optional<SymbolId>> aliases(tree.symbols.size());
  std::vector<std::optional<PrimitiveId>> literals(tree.symbols.size());std::vector<std::optional<ExprId>> replacements(tree.expressions.size());
  std::vector<std::uint8_t> omitted(tree.statements.size()),normal(tree.expressions.size());
  std::vector<ExpressionEvaluation> evaluations(tree.expressions.size(),ExpressionEvaluation::kRequired);
  const LegacyFlowProjection projection{aliases,literals,replacements,omitted,evaluations,normal};
  const auto built=BuildRecoveryFlow(tree,projection);Check(std::holds_alternative<RecoveryFlow>(built));
  const auto& flow=std::get<RecoveryFlow>(built);unsigned parameters=0,undefined=0,assignments=0,updates=0,scopes=0;
  Check(flow.value_uses==std::vector<FlowValueUse>{FlowValueUse::kObserved,FlowValueUse::kDiscarded,
      FlowValueUse::kObserved,FlowValueUse::kDiscarded,FlowValueUse::kDiscarded,FlowValueUse::kObserved});
  for(const auto& reference:flow.references) {Check(reference.exceptions.has_value());Check(reference.exceptions->thrown==flow.terminal);}
  const std::array<StmtId,6> owners{{{3},{3},{4},{4},{5},{6}}};
  for(const auto& reference:flow.references)
    Check(reference.owner==owners[std::get<ExprId>(reference.site).value]);
  for(std::size_t i=0;i<owners.size();++i)Check(flow.ExpressionOwner(ExprId{static_cast<std::uint32_t>(i)})==owners[i]);
  // Supplied normal values are authoritative even when unknown. The coarse
  // direct-read fallback must not infer a second answer for the same projection.
  for(bool known:{false,true}){
    auto projected=projection;std::vector<std::optional<SymbolId>> results(tree.expressions.size());
    if(known)results={SymbolId{0},SymbolId{1},SymbolId{1},SymbolId{2},SymbolId{2},SymbolId{2}};
    projected.normal_bindings=results;const auto normal=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,projected));
    for(const auto& definition:normal.definitions){
      if(known&&definition.kind==FlowDefinitionKind::kAssignment)Check(definition.copy==SymbolId{definition.binding.value==1?0U:1U});
      else Check(!definition.copy);}
    results[0]=SymbolId{static_cast<std::uint32_t>(tree.symbols.size())};Check(std::get<TreeStructureError>(BuildRecoveryFlow(tree,projected))==TreeStructureError::kBinding);
    projected.normal_bindings=std::span<const std::optional<SymbolId>>{results}.first(results.size()-1);
    Check(std::get<TreeStructureError>(BuildRecoveryFlow(tree,projected))==TreeStructureError::kOwnership);
  }
  // ReadValues follows the actual slot; assignment/update still use that
  // slot, including both update halves. Old immutable facts stay unchanged.
  for(bool alias:{false,true})for(bool shared:{false,true})for(bool value:{false,true})for(bool occurrence:{false,true}){
    auto projected=projection;auto copy_aliases=aliases;
    std::vector<std::optional<SymbolId>> storage(tree.symbols.size()),read_values(tree.symbols.size());
    if(alias)copy_aliases[2]=SymbolId{1};if(shared)storage[2]=SymbolId{1};if(value)read_values[1]=SymbolId{0};
    std::vector<std::optional<SymbolId>> sources(tree.expressions.size());
    if(occurrence){sources[5]=SymbolId{0};sources[4]=SymbolId{0};}
    projected.aliases=copy_aliases;projected.storage=storage;projected.read_bindings=read_values;projected.read_sources=sources;
    const auto composed=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,projected));
    unsigned writes=0,update_reads=0,returns=0;
    for(const auto& reference:composed.references){const auto expression=std::get<ExprId>(reference.site);
      if(expression==ExprId{3}&&reference.kind==FlowReferenceKind::kWrite){Check(reference.binding==SymbolId{alias||shared?1U:2U});++writes;}
      if(expression==ExprId{4}){Check(reference.binding==SymbolId{alias||shared?1U:2U});if(reference.kind==FlowReferenceKind::kRead)++update_reads;else ++writes;}
      if(expression==ExprId{5}){Check(reference.binding==SymbolId{occurrence?0U:alias||shared?(value?0U:1U):2U});Check(reference.owner==StmtId{6});++returns;}}
    Check(writes==2&&update_reads==1&&returns==1);
    auto invalid=projected;invalid.read_sources=std::span<const std::optional<SymbolId>>{sources}.first(sources.size()-1);
    Check(std::get<TreeStructureError>(BuildRecoveryFlow(tree,invalid))==TreeStructureError::kOwnership);
    auto out_of_range=sources;out_of_range[5]=SymbolId{static_cast<std::uint32_t>(tree.symbols.size())};invalid.read_sources=out_of_range;
    Check(std::get<TreeStructureError>(BuildRecoveryFlow(tree,invalid))==TreeStructureError::kBinding);
  }
  // The same original read now executes in the return, not in its omitted
  // source store. Rebuilding must publish the destination, without mutating
  // the previous immutable result or confusing the read with its replacement.
  omitted[3]=1;replacements[5]=ExprId{0};
  const auto moved=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,projection));
  unsigned forwarded=0;
  for(const auto& reference:moved.references)if(reference.site==FlowReferenceSite{ExprId{0}}) {
    Check(reference.owner==StmtId{6});++forwarded;
  }
  Check(forwarded==1);Check(moved.ExpressionOwner(ExprId{0})==StmtId{6});Check(!moved.ExpressionOwner(ExprId{1}));
  omitted[3]=0;
  std::vector<std::optional<ExpressionTransport>> transports(tree.expressions.size());
  std::vector<std::optional<SymbolId>> transported_reads(tree.expressions.size());
  transports[1]=ExpressionTransport{{0},{0}};
  transported_reads[5]=SymbolId{1};
  auto transport_projection=projection;transport_projection.transports=transports;transport_projection.transported_reads=transported_reads;
  const auto transported=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,transport_projection));
  Check(transported.ExpressionOwner(ExprId{1})==StmtId{3});Check(transported.ExpressionOwner(ExprId{0})==StmtId{6});
  Check(!transported.expression_transports[1]);Check(transported.expression_transports[0]==SymbolId{1});
  forwarded=0;
  for(const auto& reference:transported.references) {
    Check(reference.site!=FlowReferenceSite{ExprId{1}});
    if(reference.site==FlowReferenceSite{ExprId{0}}){Check(reference.owner==StmtId{6});++forwarded;}
  }
  Check(forwarded==1);
  // Nested RHSs inherit the outer transport identity. This is the dependency
  // on its projected environment, not a grouping by destination statement.
  transports[3]=ExpressionTransport{{2},{0}};replacements[5]=ExprId{2};replacements[2]=ExprId{0};
  transported_reads[5]=SymbolId{2};transported_reads[2]=SymbolId{1};
  auto nested=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,transport_projection));
  Check(nested.expression_transports[0]==SymbolId{2});Check(nested.expression_transports[2]==SymbolId{2});
  Check(nested.ExpressionOwner(ExprId{0})==StmtId{6});Check(nested.ExpressionOwner(ExprId{2})==StmtId{6});
  Check(!nested.expression_transports[1]);Check(!nested.expression_transports[3]);
  auto committed_transport=transport_projection;committed_transport.transported_reads={};
  const auto reset=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,committed_transport,std::move(nested)));
  Check(reset.expression_transports.empty());
  replacements[5].reset();replacements[2].reset();
  // Explicit free names retain their identity and follow the current owner,
  // independently of local binding references and reusable graph capacity.
  tree.names.push_back(u"free");tree.expressions[0].expression=GlobalNameExpr{{3}};
  auto named=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,{aliases,literals,replacements,omitted,evaluations,normal}));
  Check(named.names.size()==1&&named.names[0].name==NameId{3}&&named.names[0].site==ExprId{0}&&named.names[0].owner==StmtId{3});
  omitted[3]=1;replacements[5]=ExprId{0};
  const auto moved_name=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,{aliases,literals,replacements,omitted,evaluations,normal}));
  Check(moved_name.names.size()==1&&moved_name.names[0].owner==StmtId{6}&&moved_name.names[0].site==ExprId{0});
  Check(std::holds_alternative<FlowRefinement>(RefineRecoveryFlowEffects(named,tree,evaluations,normal)));
  Check(named.names.size()==1&&named.names[0].owner==StmtId{3});
  omitted[3]=0;replacements[5].reset();tree.expressions[0].expression=SymbolExpr{{0}};tree.names.pop_back();
  const auto cleared=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,{aliases,literals,replacements,omitted,evaluations,normal},std::move(named)));
  Check(cleared.names.empty());Check(cleared.ExpressionOwner(ExprId{0})==StmtId{3});
  Check(cleared.numeric_updates.size()==1);
  auto without_update=omitted;without_update[5]=1;
  const auto removed_update=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,without_update,evaluations,normal},cleared));
  Check(removed_update.numeric_updates.empty());

  std::optional<FlowPoint> read,convert,write;
  for(const auto& definition:flow.definitions) {
    parameters+=definition.kind==FlowDefinitionKind::kParameter;
    undefined+=definition.kind==FlowDefinitionKind::kUndefined;
    assignments+=definition.kind==FlowDefinitionKind::kAssignment;
    updates+=definition.kind==FlowDefinitionKind::kUpdate;
    if(definition.kind==FlowDefinitionKind::kUpdate)write=definition.point;
  }
  for(unsigned i=0;i<flow.events.size();++i){const auto& event=flow.events[i];
    scopes+=event.kind==FlowEventKind::kEnterScope||event.kind==FlowEventKind::kLeaveScope;
    if(event.expression==ExprId{4}){if(event.kind==FlowEventKind::kRead)read=FlowPoint{i};if(event.kind==FlowEventKind::kEvaluation)convert=FlowPoint{i};}}
  Check(parameters==1&&undefined==2&&assignments==2&&updates==1&&scopes==2);
  Check(read&&convert&&write);
  const auto has=[&](FlowPoint from,FlowPoint to,FlowCompletion completion){
    for(const auto& edge:flow.edges)if(edge.from==from&&edge.to==to&&edge.completion==completion)return true;return false;};
  Check(flow.numeric_updates.size()==1);
  const auto& ports=flow.numeric_updates.front();
  Check(ports.read==read&&ports.conversion.before==convert&&ports.set.before==write);
  Check(ports.conversion.normal==ports.calculation.before&&ports.calculation.normal==write);
  Check(has(*read,*convert,FlowCompletion::kNormal));
  Check(has(*convert,ports.calculation.before,FlowCompletion::kNormal));
  Check(has(ports.calculation.before,*write,FlowCompletion::kNormal));
  Check(has(*convert,flow.terminal,FlowCompletion::kThrow));Check(!has(*convert,*write,FlowCompletion::kThrow));
  // Initialization proofs are obtained before removing impossible binding
  // throws. Refinement preserves semantic occurrences and coercion exceptions.
  const auto initialized_reads=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow));
  auto refined_evaluations=evaluations;auto refined_normal=normal;
  for(const auto& reference:flow.references)if(const auto* expression=std::get_if<ExprId>(&reference.site)) {
    if(!initialized_reads.Completed(reference.binding,reference.point))continue;
    if(std::holds_alternative<SymbolExpr>(tree.expressions[expression->value].expression))refined_evaluations[expression->value]=ExpressionEvaluation::kInert;
    if(std::holds_alternative<AssignmentExpr>(tree.expressions[expression->value].expression))refined_normal[expression->value]=1;
  }
  auto refined=flow;
  const auto refinement=std::get<FlowRefinement>(RefineRecoveryFlowEffects(refined,tree,refined_evaluations,refined_normal));
  Check(refined.events.size()==flow.events.size()&&refined.references.size()==flow.references.size());
  Check(refined.value_uses==flow.value_uses);
  for(std::size_t i=0;i<flow.references.size();++i)Check(refined.references[i].exceptions==flow.references[i].exceptions && refined.references[i].owner==flow.references[i].owner);
  Check(refined.edges.size()==flow.edges.size()&&refined.ActiveEdgeCount()<flow.ActiveEdgeCount());
  const auto refined_initializations=std::get<FlowInitializations>(AnalyzeFlowInitializations(refined));
  bool coercion_throw=false;
  for(const auto& edge:refined.edges) {
    if(!edge.active)continue;
    if(edge.from==*convert&&edge.completion==FlowCompletion::kThrow)coercion_throw=true;
    if(edge.completion==FlowCompletion::kThrow && refined.events[edge.from.value].expression==ExprId{0})Check(false);
  }
  Check(coercion_throw);
  Check(refined.events[convert->value].effect==ExpressionEvaluation::kRequired);
  bool inert_read=false;
  for(const auto& event:refined.events)if(event.expression==ExprId{0} && event.read) {
    Check(event.effect==ExpressionEvaluation::kInert);inert_read=true;
  }
  Check(inert_read);
  for(const auto& reference:refined.references)if(initialized_reads.Completed(reference.binding,reference.point))
    Check(refined_initializations.Completed(reference.binding,reference.point));
  for(unsigned boundary=0;boundary<3;++boundary) {
    auto copy=flow;const auto result=RefineRecoveryFlowEffects(copy,tree,refined_evaluations,refined_normal);
    if(!boundary)Check(std::holds_alternative<FlowRefinement>(result));
    else {}
  }
  const auto liveness=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
  const auto definitions=std::get<FlowDefinitions>(AnalyzeFlowDefinitions(flow,liveness));
  for(unsigned i=0;i<flow.definitions.size();++i)
    Check(bool(liveness.live_definitions[i])==(flow.definitions[i].kind!=FlowDefinitionKind::kUndefined));
  Check(!definitions.reads.empty());
  // Projection declarations are initialization definitions, not assignments
  // that may disappear merely because their resulting value is dead.
  std::vector<std::optional<BindingInitializer>> native(tree.statements.size());
  native[3]=BindingInitializer{{1},{1},DeclarationKind::kLet};
  std::vector<std::uint8_t> private_bindings(tree.symbols.size(),1);
  const auto projected=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings}));
  bool initialized=false;
  for(const auto& definition:projected.definitions)if(definition.write==ExprId{1}) {
    Check(definition.kind==FlowDefinitionKind::kInitializer&&definition.declaration==StmtId{3});initialized=true;
  }
  Check(initialized);
  Check(std::holds_alternative<UnmodeledBindingScope>(projected.bindings[1].scope));
  Check(!projected.BindingInScope({1},StmtId{3}));
  std::vector<SourceRegion> regions{{{0},{2}},{{1},{2}}};
  std::vector<std::optional<SourcePosition>> positions(tree.statements.size(),SourcePosition{0});positions[3]=SourcePosition{1};
  std::vector<SourceBindingScope> source_bindings(tree.symbols.size());source_bindings[1]=ProjectedBindingScope{{1}};
  auto scoped=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings,{},{},{},{},{regions,positions,source_bindings}}));
  Check(scoped.BindingInScope({1},StmtId{3})&&!scoped.BindingInScope({1},StmtId{4}));
  // Original bindings use the same published facts and boundary validation.
  source_bindings[1]=OriginalBindingScope{SourceRegionId{1}};
  const auto original=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings,{},{},{},{},{regions,positions,source_bindings}}));
  Check(original.BindingInScope({1},StmtId{3})&&!original.BindingInScope({1},StmtId{4}));
  Check(!original.BindingInScope({1},{}));
  source_bindings[1]=OriginalBindingScope{SourceRegionId{2}};
  Check(std::get<TreeStructureError>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings,{},{},{},{},{regions,positions,source_bindings}}))==TreeStructureError::kOwnership);
  source_bindings[1]=ProjectedBindingScope{{2}};
  Check(std::get<TreeStructureError>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings,{},{},{},{},{regions,positions,source_bindings}}))==TreeStructureError::kOwnership);
  source_bindings[1]=OriginalBindingScope{SourceRegionId{1}};
  std::vector<SourceBindingShadow> shadows{{{1},SourceRegionId{1}}};
  std::vector<std::uint8_t> unique(tree.symbols.size(),1);unique[1]=0;
  auto spelled=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings,{},{},{},{},{regions,positions,source_bindings,shadows,unique}}));
  Check(spelled.source_shadows.size()==1&&!spelled.bindings[1].unique_spelling);
  shadows[0].region=SourceRegionId{2};
  Check(std::get<TreeStructureError>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings,{},{},{},{},{regions,positions,source_bindings,shadows,unique}}))==TreeStructureError::kOwnership);
  shadows[0]={SymbolId{static_cast<std::uint32_t>(tree.symbols.size())},{}};
  Check(std::get<TreeStructureError>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings,{},{},{},{},{regions,positions,source_bindings,shadows,unique}}))==TreeStructureError::kOwnership);
  std::fill(spelled.binding_presence.begin(),spelled.binding_presence.end(),SourceBindingPresence::kElided);
  spelled.source_names=SourceNameIndex{};spelled.source_spellings.assign(tree.symbols.size(),SourceSpellingId{0});spelled.source_name_spellings={SourceSpellingId{0}};
  const auto unnamed=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings},std::move(spelled)));
  Check(unnamed.source_shadows.empty()&&unnamed.bindings[1].unique_spelling);
  Check(!unnamed.source_names&&unnamed.source_spellings.empty()&&unnamed.source_name_spellings.empty());
  Check(unnamed.binding_presence.size()==tree.symbols.size()&&unnamed.binding_presence[1]==SourceBindingPresence::kRetained);
  const auto cleared_scopes=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings},std::move(scoped)));
  Check(cleared_scopes.source_regions.empty()&&cleared_scopes.source_occurrences.empty());
  Check(std::holds_alternative<UnmodeledBindingScope>(cleared_scopes.bindings[1].scope));
  // The native declaration remains authoritative when its value is pruned.
  // Its discarded RHS runs before lexical completion; throw never commits.
  std::vector<std::optional<DeclarationCompletion>> completions(tree.statements.size());
  completions[3]=DeclarationCompletion{{1},ExprId{0},DeclarationKind::kLet};
  const auto outlined=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings,{},{},{},completions}));
  Check(outlined.bindings[1].declaration==StmtId{3}&&outlined.bindings[1].initialization==FlowDefinitionKind::kUndefined);
  Check(outlined.value_uses[0]==FlowValueUse::kDiscarded);
  std::vector<LiveBinding> outlined_queries;
  for(const auto& definition:outlined.definitions)outlined_queries.push_back({definition.point,{0}});
  const auto completion_order=std::get<FlowInitializations>(AnalyzeFlowInitializations(outlined,outlined_queries));
  bool before=false,after=false;
  for(const auto& reference:outlined.references) {
    if(reference.site==FlowReferenceSite{ExprId{0}}) {
      Check(!completion_order.Completed({1},reference.point));before=true;
    }
    if(reference.site==FlowReferenceSite{ExprId{2}}) {
      Check(completion_order.Completed({1},reference.point));after=true;
    }
  }
  Check(before&&after);
  // Shared-slot initialization planning owns the recovered completion too,
  // independently of the original empty placeholder's statement identity.
  const auto outlined_live=std::get<FlowLiveness>(AnalyzeFlowLiveness(outlined));
  std::vector<std::optional<SymbolId>> outlined_storage(tree.symbols.size());outlined_storage[1]=SymbolId{0};
  const auto outlined_stores=std::get<StorageInitializations>(PlanStorageInitializations(
      outlined,outlined_live,completion_order,outlined_storage));
  Check(!outlined_stores.blocked[1]&&outlined_stores.stores[3]==SymbolId{0});
  // Storage is a current semantic identity, not an immutable value copy.
  // Updating the removed slot must read and commit the retained binding.
  std::vector<std::optional<SymbolId>> storage(tree.symbols.size());storage[2]=SymbolId{1};
  omitted[2]=1;
  const auto shared=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings,storage}));
  unsigned shared_updates=0,shared_reads=0;
  for(const auto& definition:shared.definitions) {
    Check(definition.binding!=SymbolId{2});
    if(definition.kind==FlowDefinitionKind::kUpdate){Check(definition.binding==SymbolId{1});++shared_updates;}
  }
  for(const auto& event:shared.events) {
    Check(event.read!=SymbolId{2});
    if(event.expression==ExprId{4}&&event.read){Check(event.read==SymbolId{1});++shared_reads;}
  }
  Check(shared_updates==1&&shared_reads==1);
  // Rebuilding from prepaid buffers must retain no prior semantic identity.
  // Compare against a fresh graph after storage/declaration projection changes.
  const auto reused=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings,storage},flow));
  Check(reused.events.size()==shared.events.size()&&reused.edges.size()==shared.edges.size());
  Check(reused.definitions.size()==shared.definitions.size()&&reused.references.size()==shared.references.size());
  for(std::size_t i=0;i<shared.events.size();++i) {
    const auto& a=reused.events[i];const auto& b=shared.events[i];
    Check(std::tie(a.kind,a.read,a.definition,a.expression,a.scope,a.incoming,a.outgoing,a.discarded,a.effect)==
        std::tie(b.kind,b.read,b.definition,b.expression,b.scope,b.incoming,b.outgoing,b.discarded,b.effect));
  }
  for(std::size_t i=0;i<shared.edges.size();++i) {
    const auto& a=reused.edges[i];const auto& b=shared.edges[i];
    Check(std::tie(a.from,a.to,a.completion,a.incoming,a.outgoing)==std::tie(b.from,b.to,b.completion,b.incoming,b.outgoing));
  }
  for(std::size_t i=0;i<shared.definitions.size();++i) {
    const auto& a=reused.definitions[i];const auto& b=shared.definitions[i];
    Check(std::tie(a.point,a.binding,a.kind,a.copy,a.value,a.declaration,a.write,a.effect)==
        std::tie(b.point,b.binding,b.kind,b.copy,b.value,b.declaration,b.write,b.effect));
  }
  for(std::size_t i=0;i<shared.references.size();++i) {
    const auto& a=reused.references[i];const auto& b=shared.references[i];
    Check(std::tie(a.point,a.binding,a.kind,a.site,a.exceptions,a.owner)==std::tie(b.point,b.binding,b.kind,b.site,b.exceptions,b.owner));
  }
  Check(reused.value_uses==shared.value_uses);
  unsigned read_references=0,write_references=0;
  for(const auto& reference:shared.references) {
    Check(reference.binding!=SymbolId{2});
    if(reference.site==FlowReferenceSite{ExprId{4}}) {
      if(reference.kind==FlowReferenceKind::kRead)++read_references;else ++write_references;
    }
  }
  Check(read_references==1&&write_references==1);
  std::vector<std::optional<SymbolId>> undefined_stores(tree.statements.size());undefined_stores[2]=SymbolId{1};
  omitted[2]=0;
  const auto preserved=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,
      {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings,storage,undefined_stores}));
  unsigned resets=0;
  for(const auto& definition:preserved.definitions)if(definition.kind==FlowDefinitionKind::kUndefinedStore) {
    Check(definition.binding==SymbolId{1}&&definition.declaration==StmtId{2});++resets;
  }
  Check(resets==1&&preserved.bindings[1].declaration==StmtId{3});omitted[2]=1;
  // A later read through the retained name demands a write through the removed
  // name. Using the pre-storage graph would falsely classify that write dead.
  const auto original_update=tree.expressions[4],original_return=tree.expressions[5];
  tree.expressions.push_back({TreeLiteral{IntegerLiteral{42}},{0}});
  tree.expressions[4].expression=AssignmentExpr{SymbolTarget{{2}},{6}};
  tree.expressions[5].expression=SymbolExpr{{1}};
  replacements.resize(tree.expressions.size());normal.resize(tree.expressions.size());normal[4]=1;
  evaluations.resize(tree.expressions.size(),ExpressionEvaluation::kRequired);
  const auto check_storage=[&](bool applied) {
    const auto current=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,
        {aliases,literals,replacements,omitted,evaluations,normal,native,private_bindings,
         applied?std::span<const std::optional<SymbolId>>(storage):std::span<const std::optional<SymbolId>>{}}));
    const auto demand=std::get<FlowDemand>(AnalyzeFlowDemand(current));bool found=false;
    for(unsigned i=0;i<current.definitions.size();++i)if(current.definitions[i].write==ExprId{4}) {
      Check(bool(demand.definitions[i])==applied);found=true;
    }
    Check(found);
  };
  check_storage(false);check_storage(true);
  tree.expressions.pop_back();tree.expressions[4]=original_update;tree.expressions[5]=original_return;
  replacements.resize(tree.expressions.size());normal.assign(tree.expressions.size(),0);
  evaluations.resize(tree.expressions.size());omitted[2]=0;
  const auto rebuild=[&]() {
    replacements.resize(tree.expressions.size());normal.resize(tree.expressions.size());
    evaluations.resize(tree.expressions.size(),ExpressionEvaluation::kRequired);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    auto result=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,{aliases,literals,replacements,omitted,evaluations,normal}));
    for(const auto& reference:result.references) {
      const auto expression=std::get<ExprId>(reference.site).value;
      Check(reference.owner==StmtId{expression<2?3U:expression<4?4U:expression==4?5U:6U});
    }
    return result;
  };
  tree.expressions[5].expression=ConditionalExpr{{6},{7},{8}};
  tree.expressions.push_back({SymbolExpr{{0}},{0}});
  tree.expressions.push_back({TreeLiteral{IntegerLiteral{1}},{0}});
  tree.expressions.push_back({TreeLiteral{IntegerLiteral{2}},{0}});
  const auto selection=rebuild();
  std::optional<FlowPoint> branch;
  for(unsigned i=0;i<selection.events.size();++i)if(selection.events[i].kind==FlowEventKind::kTruthBranch)branch=FlowPoint{i};
  Check(branch.has_value());unsigned arms=0;
  for(const auto& edge:selection.edges)if(edge.from==*branch){
    if(edge.completion==FlowCompletion::kTaken){Check(edge.to==selection.expressions[7]);++arms;}
    if(edge.completion==FlowCompletion::kNotTaken){Check(edge.to==selection.expressions[8]);++arms;}}
  Check(arms==2);
  tree.expressions.resize(8);
  for(const auto operation:{TreeLogical::kAnd,TreeLogical::kOr,TreeLogical::kNullish}) {
    tree.expressions[5].expression=LogicalExpr{operation,{6},{7}};const auto logical=rebuild();
    unsigned right_edges=0;
    for(const auto& edge:logical.edges)if(edge.to==logical.expressions[7]) {
      Check(edge.completion==(operation==TreeLogical::kOr?FlowCompletion::kNotTaken:FlowCompletion::kTaken));
      Check(logical.events[edge.from.value].kind==(operation==TreeLogical::kNullish?FlowEventKind::kNullishBranch:FlowEventKind::kTruthBranch));++right_edges;}
    Check(right_edges==1);
  }
  tree.expressions.resize(7);
  for(bool generator:{false,true}) {
    tree.callable=generator?CallableKind::kGenerator:CallableKind::kAsyncFunction;
    tree.expressions[5].expression=generator?TreeExpression{YieldExpr{ExprId{6}}}:TreeExpression{AwaitExpr{{6}}};
    const auto paused=rebuild();unsigned next=0,thrown=0,returned=0;
    Check(paused.actions.empty());std::optional<FlowPoint> action;
    for(const auto& edge:paused.edges)if(paused.events[edge.from.value].kind==FlowEventKind::kSuspend){
      action=edge.from;
      next+=edge.completion==FlowCompletion::kResumeNext;thrown+=edge.completion==FlowCompletion::kResumeThrow;
      returned+=edge.completion==FlowCompletion::kResumeReturn;}
    Check(next==1&&thrown==1&&returned==unsigned(generator));
    // Correspondence locates suspension; it cannot erase external mutation
    // during next/throw/return resumption by borrowing an ordinary action cap.
    auto bounded=paused;bounded.original_effects.resize(tree.expressions.size());
    bounded.original_effects[5]=SourceEffects{};
    Check(action.has_value());auto event=paused.events[action->value];event.original_effect_valid=true;
    const auto effects=EvaluateFlowEventEffects(bounded,tree,event,{evaluations,normal,evaluations,{}});
    Check(effects.retention==ExpressionEvaluation::kRequired&&effects.intrinsic);
    event.effect=effects.retention;event.effects=effects.intrinsic;
    for(const auto completion:{FlowCompletion::kResumeNext,FlowCompletion::kResumeThrow,FlowCompletion::kResumeReturn})
      Check(event.MayInvokeUserCode(completion));
  }
  tree.callable=CallableKind::kFunction;tree.expressions.resize(6);tree.expressions[5].expression=SymbolExpr{{2}};
  tree.statements[6].statement=ThrowStmt{{5}};const auto thrown=rebuild();unsigned explicit_throw=0;
  for(const auto& edge:thrown.edges)explicit_throw+=edge.completion==FlowCompletion::kThrow&&
      thrown.events[edge.from.value].kind==FlowEventKind::kControl&&edge.to==thrown.terminal;
  Check(explicit_throw==1);

}
}

namespace {
void GroupOracle(){
  constexpr unsigned bindings=4,pairs=bindings*(bindings-1)/2;
  unsigned variants=1;for(unsigned i=0;i<pairs;++i)variants*=4;
  unsigned cases=0;
  for(unsigned encoded=0;encoded<variants;++encoded)for(unsigned policy=0;policy<11;++policy){
    BindingInterference facts;std::array<std::array<bool,bindings>,bindings> conflict{};
    unsigned remaining=encoded;
    for(unsigned a=0;a<bindings;++a)for(unsigned b=a+1;b<bindings;++b){
      const auto kind=remaining%4;remaining/=4;
      if(kind&1)facts.affinities.push_back({{a},{b},bool(kind&2)});
      if(kind&2){facts.conflicts.push_back({{a},{b}});conflict[a][b]=conflict[b][a]=true;}
    }
    std::array<StorageBinding,bindings> admission{};std::array<unsigned,bindings> owner{};
    for(unsigned i=0;i<bindings;++i){owner[i]=i;admission[i]={policy!=1||i!=0,policy!=2||i%2==0,policy==3?bindings-i:i,policy!=4||i%2==0};
      if(policy>=5) {
        admission[i].reference_region=i%2?SourceRegion{{6},{7}}:SourceRegion{{2},{3}};
        switch((i+policy)%4) {
          case 0:break;
          case 1:admission[i].binding_region=SourceRegion{{0},{10}};break;
          case 2:admission[i].binding_region=SourceRegion{{2},{4}};break;
          case 3:admission[i].binding_region=SourceRegion{{6},{8}};break;
        }
        admission[i].native_declaration=i%2==0;admission[i].unique_spelling=i%3!=0;
        if(policy==6&&i%2)admission[i].initialization_order.reset();
        admission[i].unlocated_reference=policy==7&&i==3;
      }
      if(policy>=8) {
        admission[i].reachable_references=CompletionRegion{i*2+1,i*2+2};
        admission[i].initialized_region=CompletionRegion{i*2+1,bindings*2+1};
        if(policy==9&&i==0)admission[i].initialized_region.reset();
        if(policy==10&&i%2)admission[i].reachable_references.reset();
      }
    }
    // Independent tiny dense oracle: inspect every cross-group member pair,
    // then rewrite all labels. No DSU, sparse adjacency or production helpers.
    for(const auto& affinity:facts.affinities){const auto a=affinity.first.value,b=affinity.second.value;
      if(!admission[a].eligible||!admission[b].eligible||owner[a]==owner[b])continue;
      const auto first=owner[a],second=owner[b];bool blocked=false;
      for(unsigned i=0;i<bindings;++i)for(unsigned j=0;j<bindings;++j)if(owner[i]==first&&owner[j]==second)blocked|=conflict[i][j];
      if(blocked)continue;
      for(auto& label:owner)if(label==second)label=first;
    }
    // Enumerate every candidate and every original member's observations. This
    // intentionally slow tiny oracle uses neither DSU nor interval summaries.
    const auto rank=[&](unsigned candidate) {
      const auto& slot=admission[candidate];bool covers=true;
      if(slot.binding_region)for(unsigned member=0;member<bindings;++member)if(owner[member]==owner[candidate]) {
        if(admission[member].unlocated_reference)covers=false;
        if(const auto& observed=admission[member].reference_region;observed&&
            (observed->first<slot.binding_region->first||observed->last>slot.binding_region->last))covers=false;
      }
      for(unsigned member=0;member<bindings;++member)if(owner[member]==owner[candidate])
        if(const auto& observed=admission[member].reachable_references;observed&&
            (!slot.initialized_region||observed->first<slot.initialized_region->first||observed->last>slot.initialized_region->last))covers=false;
      return std::tuple{!covers,!slot.unique_spelling,!slot.native_declaration,
          !slot.initialization_order.has_value(),slot.initialization_order.value_or(0),candidate};
    };
    const auto value=PlanStorageCoalescing(facts,admission);Check(std::holds_alternative<StorageCoalescing>(value));
    const auto& result=std::get<StorageCoalescing>(value);
    for(unsigned i=0;i<bindings;++i){auto expected=i;
      for(unsigned candidate=0;candidate<bindings;++candidate)if(owner[candidate]==owner[i]&&rank(candidate)<rank(expected))expected=candidate;
      Check(result.storage[i]==(expected==i?std::nullopt:std::optional{SymbolId{expected}}));}
    if(encoded==variants-1&&policy==0){
    }
    ++cases;
  }
  std::cout<<"independent whole-group representatives "<<cases<<'\n';
}
}
void DeclarationValues() {
  FunctionTree tree{};tree.callable=CallableKind::kFunction;tree.strictness=Strictness::kStrict;
  tree.parameter_scope={0};tree.body_scope={1};tree.body={0};
  tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}}};
  tree.names={u"input",u"current",u"scratch"};tree.origins={OriginalSite{{0},{0}}};
  tree.symbols={{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kSynthesized,{}},
      {{1},{1},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses},
      {{1},{2},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses}};
  tree.parameters={{{0},{},false}};
  tree.expressions={{SymbolExpr{{0}},{0}},{SymbolExpr{{1}},{0}},{SymbolExpr{{2}},{0}}};
  tree.statements={{BlockStmt{{1},0,3},{0}},{DeclarationStmt{{1},ExprId{0}},{0}},
      {DeclarationStmt{{2},ExprId{1}},{0}},{ReturnStmt{ExprId{2}},{0}}};tree.children={{1},{2},{3}};
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  std::vector<std::optional<SymbolId>> aliases(3),storage(3);
  std::vector<std::optional<PrimitiveId>> literals(3);std::vector<std::optional<ExprId>> replacements(3);
  std::vector<std::uint8_t> omitted(4),normal(3),private_bindings{0,1,1};
  std::vector<ExpressionEvaluation> evaluations(3,ExpressionEvaluation::kRequired);
  std::vector<std::optional<BindingInitializer>> initializers(4);
  std::vector<std::optional<DeclarationValue>> values(4);
  const auto build=[&](RecoveryFlow capacity=RecoveryFlow{}) {
    return std::get<RecoveryFlow>(BuildRecoveryFlow(tree,{aliases,literals,replacements,omitted,
        evaluations,normal,initializers,private_bindings,storage,{},values},std::move(capacity)));
  };
  auto flow=build();unsigned definitions=0,writes=0;
  for(const auto& definition:flow.definitions)if(definition.kind==FlowDefinitionKind::kInitializer) {
    ++definitions;Check(definition.value&&definition.declaration&&!definition.write);
    Check(definition.copy==SymbolId{definition.binding.value-1});
  }
  for(const auto& reference:flow.references)if(reference.kind==FlowReferenceKind::kWrite) {
    ++writes;Check(std::get<StmtId>(reference.site)==reference.owner);
    Check(reference.exceptions&&reference.exceptions->thrown==flow.terminal);
  }
  Check(definitions==2&&writes==2);
  const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow));
  for(const auto& reference:flow.references) {
    Check(initialized.Completed(reference.binding,reference.point));
    if(reference.site==FlowReferenceSite{ExprId{1}})Check(!initialized.Completed({2},reference.point));
  }
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
  const auto interference=std::get<BindingInterference>(FindBindingInterference(flow,live));
  Check(!interference.affinities.empty());
  // A retained value write is an assignment, not a second initialization.
  values[2]=DeclarationValue{{1},SymbolId{1}};storage[2]=SymbolId{1};
  auto projected=build(std::move(flow));
  Check(projected.bindings[1].declaration==StmtId{1});
  Check(projected.value_uses[1]==FlowValueUse::kObserved);
  unsigned assignments=0;
  for(const auto& definition:projected.definitions)if(definition.kind==FlowDefinitionKind::kAssignment) {
    ++assignments;Check(definition.binding==SymbolId{1}&&definition.copy==SymbolId{1});
    Check(definition.effect==FlowWriteEffect::kInert&&definition.value==ExprId{1});
    Check(definition.WriteSite()==FlowReferenceSite{StmtId{2}});
  }
  Check(assignments==1);
  values[2]->target.reset();projected=build(std::move(projected));
  Check(projected.value_uses[1]==FlowValueUse::kDiscarded);
  for(const auto& definition:projected.definitions)Check(definition.kind!=FlowDefinitionKind::kAssignment);
  // Restoring the declaration with a self-read restores TDZ, even while buffer
  // capacity is reused. No definition or reference fact survives publication.
  values[2].reset();storage[2].reset();tree.expressions[1].expression=SymbolExpr{{2}};
  projected=build(std::move(projected));
  const auto tdz=std::get<FlowInitializations>(AnalyzeFlowInitializations(projected));
  bool checked=false;
  for(const auto& reference:projected.references)if(reference.site==FlowReferenceSite{ExprId{1}}) {
    Check(!tdz.Completed({2},reference.point));checked=true;
  }
  Check(checked);
}
void StableValues() {
  // Independent backwards origin closure: two opaque entry values, three
  // copy nodes, arbitrary cycles/conflicts/unknown leaves and reversed IDs.
  for(unsigned mask=0;mask<512;++mask)for(unsigned encoded=0;encoded<64;++encoded) {
    RecoveryFlow flow{};flow.bindings.resize(5);FlowLiveness live{};std::vector<FlowDefinitionValue> values;
    const auto id=[&](unsigned i){return SymbolId{mask%2?4-i:i};};
    const auto add=[&](unsigned target,FlowDefinitionKind kind,FlowDefinitionValue value){flow.definitions.push_back({{},id(target),kind});values.push_back(value);live.live_definitions.push_back(1);};
    for(unsigned i=0;i<5;++i){auto& binding=flow.bindings[id(i).value];binding.kind=i<2?BindingKind::kParameter:BindingKind::kCompilerTemporary;binding.exposure=i<2?FlowBindingExposure::kObservable:FlowBindingExposure::kPrivate;binding.stable_entry=i<2;}
    add(0,FlowDefinitionKind::kParameter,UnknownFlowValue{});add(1,FlowDefinitionKind::kParameter,UnknownFlowValue{});
    std::array<unsigned,3> seeds{};auto code=encoded;
    for(unsigned i=0;i<3;++i){seeds[i]=code%4;code/=4;if(seeds[i])add(i+2,FlowDefinitionKind::kAssignment,seeds[i]==3?FlowDefinitionValue{UnknownFlowValue{}}:FlowDefinitionValue{FlowBindingValue{id(seeds[i]-1)}});}
    for(unsigned source=0;source<3;++source)for(unsigned target=0;target<3;++target)if(mask&(1U<<(source*3+target)))add(target+2,FlowDefinitionKind::kAssignment,FlowBindingValue{id(source+2)});
    const auto result=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,values));
    std::array<bool,3> grounded{};
    for(unsigned root=0;root<3;++root){std::array<bool,3> seen{};std::vector<unsigned> pending{root};seen[root]=true;
      while(!pending.empty()){const auto at=pending.back();pending.pop_back();grounded[root]|=seeds[at]==1||seeds[at]==2;for(unsigned source=0;source<3;++source)if((mask&(1U<<(source*3+at)))&&!seen[source]){seen[source]=true;pending.push_back(source);}}}
    for(unsigned root=0;root<3;++root){std::array<bool,3> seen{};std::vector<unsigned> pending{root};seen[root]=true;bool unknown=false;std::optional<SymbolId> expected;
      while(!pending.empty()){const auto at=pending.back();pending.pop_back();if(seeds[at]==3||!grounded[at])unknown=true;
        else if(seeds[at]){const auto source=id(seeds[at]-1);if(expected&&*expected!=source)unknown=true;else expected=source;}
        for(unsigned source=0;source<3;++source)if((mask&(1U<<(source*3+at)))&&!seen[source]){seen[source]=true;pending.push_back(source);}}
      Check(result.bindings[id(root+2).value]==(unknown?std::nullopt:expected));Check(!result.values[id(root+2).value]);}
  }
  std::uint64_t previous=0;
  for(unsigned count:{200U,201U,400U,800U}){
    RecoveryFlow flow{};flow.bindings.resize(count);FlowLiveness live{};std::vector<FlowDefinitionValue> values;
    for(unsigned i=0;i<count;++i){flow.bindings[i].kind=i?BindingKind::kCompilerTemporary:BindingKind::kParameter;flow.bindings[i].exposure=i?FlowBindingExposure::kPrivate:FlowBindingExposure::kObservable;flow.bindings[i].stable_entry=!i;
      flow.definitions.push_back({{},SymbolId{i},i?FlowDefinitionKind::kAssignment:FlowDefinitionKind::kParameter});values.push_back(i?FlowDefinitionValue{FlowBindingValue{{i-1}}}:FlowDefinitionValue{UnknownFlowValue{}});live.live_definitions.push_back(1);}
    flow.definitions.push_back({{},SymbolId{1},FlowDefinitionKind::kAssignment});values.push_back(FlowBindingValue{{count-1}});live.live_definitions.push_back(1);
    const auto result=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,values));for(const auto& value:result.bindings)Check(value==SymbolId{0});

    flow.definitions.push_back({{},SymbolId{1},FlowDefinitionKind::kUndefined});values.push_back(FlowPrimitiveValue{UndefinedLiteral{},{}});live.live_definitions.push_back(0);
    const auto dead_initial=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,values));for(const auto& value:dead_initial.bindings)Check(value==SymbolId{0});
    live.live_definitions.back()=1;const auto initialized=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,values));
    Check(initialized.bindings[0]==SymbolId{0});for(unsigned i=1;i<count;++i)Check(!initialized.bindings[i]);live.live_definitions.back()=0;
    flow.bindings[0].stable_entry=false;const auto unavailable=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,values));for(const auto& value:unavailable.bindings)Check(!value);
    flow.bindings[0].stable_entry=true;flow.definitions.push_back({{},SymbolId{0},FlowDefinitionKind::kAssignment});values.push_back(UnknownFlowValue{});live.live_definitions.push_back(1);
    const auto written=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,values));for(const auto& value:written.bindings)Check(!value);
    flow.bindings[0].kind=BindingKind::kLocal;Check(std::get<TreeStructureError>(AnalyzeFlowConstants(flow,live,values))==TreeStructureError::kBinding);
  }
  for(bool equal:{false,true})for(unsigned operation=0;operation<4;++operation)for(bool reverse:{false,true}) {
    RecoveryFlow flow{};flow.bindings.resize(3);FlowLiveness live{};live.live_definitions={1,1,1};
    for(unsigned i=0;i<3;++i){flow.bindings[i].kind=i<2?BindingKind::kParameter:BindingKind::kCompilerTemporary;flow.bindings[i].exposure=i<2?FlowBindingExposure::kObservable:FlowBindingExposure::kPrivate;flow.bindings[i].stable_entry=i<2;}
    const auto id=[&](unsigned i){return ExprId{reverse?3-i:i};};std::vector<FlowValueEquation> equations(4);
    equations[id(0).value]=UnknownFlowValue{};equations[id(1).value]=FlowBindingValue{{0}};equations[id(2).value]=FlowBindingValue{{equal?0U:1U}};
    if(!operation)equations[id(3).value]=FlowChoiceValue{id(0),id(1),id(2)};
    else equations[id(3).value]=FlowLogicalValue{operation==1?TreeLogical::kAnd:operation==2?TreeLogical::kOr:TreeLogical::kNullish,id(1),id(2)};
    flow.definitions={{{},{0},FlowDefinitionKind::kParameter},{{},{1},FlowDefinitionKind::kParameter},{{},{2},FlowDefinitionKind::kInitializer}};
    const std::vector<FlowDefinitionValue> values{UnknownFlowValue{},UnknownFlowValue{},FlowExpressionValue{id(3)}};
    const auto result=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,values,equations,{},{}));Check(result.bindings[2]==(equal?std::optional{SymbolId{0}}:std::nullopt));
  }
  std::cout<<"independent stable binding value cases 32768\n";
}
void ConstantEquations() {
  // Independent backwards origin closure, deliberately slow and test-only.
  // It knows no SCC order and compares semantic integer seeds, not source IDs.
  for(unsigned mask=0;mask<512;++mask)for(unsigned encoded=0;encoded<64;++encoded) {
    RecoveryFlow flow{};flow.bindings.resize(3);FlowLiveness live{};
    std::vector<FlowDefinitionValue> values;std::array<unsigned,3> seeds{};auto code=encoded;
    const bool reverse=mask%2;const auto id=[&](unsigned i){return SymbolId{reverse?2-i:i};};
    const auto add=[&](unsigned target,FlowDefinitionValue value) {
      flow.definitions.push_back({{},id(target),FlowDefinitionKind::kAssignment});values.push_back(value);live.live_definitions.push_back(1);
    };
    for(unsigned i=0;i<3;++i) {
      flow.bindings[i].kind=BindingKind::kCompilerTemporary;flow.bindings[i].exposure=FlowBindingExposure::kPrivate;
      seeds[i]=code%4;code/=4;
      if(seeds[i]==3)add(i,UnknownFlowValue{});
      else if(seeds[i])add(i,FlowPrimitiveValue{IntegerLiteral{static_cast<std::int32_t>(seeds[i]-1)},PrimitiveId{i}});
    }
    for(unsigned source=0;source<3;++source)for(unsigned target=0;target<3;++target)
      if(mask&(1U<<(source*3+target)))add(target,FlowBindingValue{id(source)});
    const auto result=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,values));
    std::array<bool,3> grounded{};
    for(unsigned root=0;root<3;++root) {
      std::array<bool,3> seen{};std::vector<unsigned> pending{root};seen[root]=true;
      while(!pending.empty()) {
        const auto at=pending.back();pending.pop_back();grounded[root]|=seeds[at]==1||seeds[at]==2;
        for(unsigned source=0;source<3;++source)if((mask&(1U<<(source*3+at)))&&!seen[source]){seen[source]=true;pending.push_back(source);}
      }
    }
    for(unsigned root=0;root<3;++root) {
      std::array<bool,3> seen{};std::vector<unsigned> pending{root};seen[root]=true;
      bool unknown=false;std::optional<unsigned> expected;
      while(!pending.empty()) {
        const auto at=pending.back();pending.pop_back();
        if(seeds[at]==3||!grounded[at])unknown=true;
        else if(seeds[at]){if(expected&&*expected!=seeds[at]-1)unknown=true;else expected=seeds[at]-1;}
        for(unsigned source=0;source<3;++source)if((mask&(1U<<(source*3+at)))&&!seen[source]){seen[source]=true;pending.push_back(source);}
      }
      const auto& value=result.values[id(root).value];Check(bool(value)==(!unknown&&expected.has_value()));
      if(value)Check(std::get<IntegerLiteral>(value->value).value==static_cast<std::int32_t>(*expected));
    }
  }
  std::uint64_t small=0,large=0;
  for(unsigned count:{200U,201U,400U,800U}) {
    RecoveryFlow flow{};flow.bindings.resize(count);FlowLiveness live{};std::vector<FlowDefinitionValue> values;
    const auto add=[&](unsigned target,FlowDefinitionKind kind,FlowDefinitionValue value,bool needed=true) {
      flow.definitions.push_back({{1},{target},kind});values.push_back(value);live.live_definitions.push_back(needed);
    };
    for(unsigned i=0;i<count;++i) {
      flow.bindings[i].kind=BindingKind::kCompilerTemporary;flow.bindings[i].exposure=FlowBindingExposure::kPrivate;
      add(i,FlowDefinitionKind::kAssignment,FlowBindingValue{{(i+1)%count}});
    }
    add(0,FlowDefinitionKind::kInitializer,FlowPrimitiveValue{IntegerLiteral{42},PrimitiveId{0}});
    add(0,FlowDefinitionKind::kUndefined,FlowPrimitiveValue{UndefinedLiteral{},{}},false);
    auto result=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,values));
    for(const auto& value:result.values)Check(value&&std::get<IntegerLiteral>(value->value).value==42);
    if(count==400)small=result.values.size();if(count==800)large=result.values.size();
    const auto unknown=[&] {
      const auto analyzed=AnalyzeFlowConstants(flow,live,values);
      for(const auto& value:std::get<FlowConstants>(analyzed).values)Check(!value);
    };
    live.live_definitions.back()=1;
    unknown();
    live.live_definitions.back()=0;
    flow.bindings[0].exposure=FlowBindingExposure::kObservable;
    unknown();
    flow.bindings[0].exposure=FlowBindingExposure::kPrivate;live.live_in.push_back({flow.entry,{0}});
    unknown();
    live.live_in.clear();add(0,FlowDefinitionKind::kUpdate,UnknownFlowValue{},false);
    // An otherwise dead successful write still supplies normal-result values.
    unknown();
  }
  Check(large<small*3);std::cout<<"independent constant equations 32768\n";
}
void ExpressionConstants() {
  // Independent finite truth/selection table; no production transfer function,
  // lattice solver or source ID traversal is used to compute these answers.
  const std::vector<TreeLiteral> primitives{BooleanLiteral{false},BooleanLiteral{true},IntegerLiteral{42},IntegerLiteral{43},
      NullLiteral{},IntegerLiteral{0},NumberLiteral{std::bit_cast<std::uint64_t>(std::numeric_limits<double>::quiet_NaN())},
      NumberLiteral{std::bit_cast<std::uint64_t>(-0.0)},TextId{0},TextId{1},UndefinedLiteral{}};
  const std::array<bool,11> truth{false,true,true,true,false,false,false,false,false,true,false};
  const std::array<bool,11> nullish{false,false,false,false,true,false,false,false,false,false,true};
  const std::vector<std::u16string> texts{u"",u"value"};
  std::size_t cases=0;
  for(unsigned condition=0;condition<=primitives.size();++condition)for(unsigned a=2;a<=4;++a)for(unsigned b=2;b<=4;++b)
    for(unsigned operation=0;operation<4;++operation)for(bool reverse:{false,true}) {
      RecoveryFlow flow{};flow.bindings.resize(1);flow.bindings[0].kind=BindingKind::kCompilerTemporary;flow.bindings[0].exposure=FlowBindingExposure::kPrivate;
      flow.definitions.push_back({{},{0},FlowDefinitionKind::kAssignment});FlowLiveness live{};live.live_definitions={1};
      std::vector<FlowValueEquation> equations(4);
      if(condition<primitives.size())equations[0]=FlowPrimitiveReference{{condition}};
      if(a<4)equations[1]=FlowPrimitiveReference{{a}};
      if(b<4)equations[2]=FlowPrimitiveReference{{b}};
      if(!operation)equations[3]=FlowChoiceValue{{0},{1},{2}};
      else equations[3]=FlowLogicalValue{operation==1?TreeLogical::kAnd:operation==2?TreeLogical::kOr:TreeLogical::kNullish,{0},{1}};
      std::optional<unsigned> expected;
      if(!operation) {
        if(condition<primitives.size()){const auto selected=truth[condition]?a:b;if(selected<4)expected=selected;}
        else if(a==b&&a<4)expected=a;
      }else if(condition<primitives.size()) {
        const bool right=operation==1?truth[condition]:operation==2?!truth[condition]:nullish[condition];
        if(!right)expected=condition;else if(a<4)expected=a;
      }
      std::vector<FlowDefinitionValue> values{FlowExpressionValue{{3}}};
      if(reverse) {
        const auto remap=[](ExprId id){return ExprId{3-id.value};};
        for(auto& equation:equations)std::visit([&](auto& value){using T=std::decay_t<decltype(value)>;
          if constexpr(std::is_same_v<T,FlowChoiceValue>){value.condition=remap(value.condition);value.consequent=remap(value.consequent);value.alternate=remap(value.alternate);}
          else if constexpr(std::is_same_v<T,FlowLogicalValue>){value.left=remap(value.left);value.right=remap(value.right);}
        },equation);
        std::reverse(equations.begin(),equations.end());values[0]=FlowExpressionValue{{0}};
      }
      const auto result=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,values,equations,primitives,texts));
      Check(bool(result.values[0])==bool(expected));if(expected)Check(result.values[0]->literal==PrimitiveId{*expected});
      // Same independent expected result through a borrowed current projection.
      // Terminal values now arise from binding facts, and a committed root
      // replacement owns the selection. The base root itself is unknown.
      auto base=equations;std::vector<FlowValueEquation> binding_values;
      const auto original=std::get<FlowExpressionValue>(values[0]).expression;
      const ExprId projected{static_cast<std::uint32_t>(base.size())};base.push_back(base[original.value]);
      base[original.value]=UnknownFlowValue{};
      for(auto& equation:base)if(const auto* literal=std::get_if<FlowPrimitiveReference>(&equation)) {
        const SymbolId binding{static_cast<std::uint32_t>(binding_values.size())};
        binding_values.push_back(*literal);equation=FlowBindingValue{binding};
      }
      std::vector<std::optional<ExprId>> replacements(base.size());replacements[original.value]=projected;
      const auto borrowed=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,values,
          FlowValueEquations{base,replacements,binding_values},primitives,texts));
      Check(bool(borrowed.values[0])==bool(expected));if(expected)Check(borrowed.values[0]->literal==PrimitiveId{*expected});
      if(condition==0&&a==2&&b==2) {
      }
      ++cases;
    }
  // A temporarily known arm cannot hide an ungrounded competing source.
  RecoveryFlow flow{};flow.bindings.resize(2);
  for(auto& binding:flow.bindings){binding.kind=BindingKind::kCompilerTemporary;binding.exposure=FlowBindingExposure::kPrivate;}
  flow.definitions.push_back({{},{0},FlowDefinitionKind::kAssignment});FlowLiveness live{};live.live_definitions={1};
  const std::vector<FlowValueEquation> equations{UnknownFlowValue{},FlowPrimitiveReference{{2}},FlowBindingValue{{1}},FlowChoiceValue{{0},{1},{2}}};
  const std::vector<FlowDefinitionValue> values{FlowExpressionValue{{3}}};
  const auto result=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,values,equations,primitives,texts));
  Check(!result.values[0]&&!result.values[1]);
  const std::vector<std::optional<ExprId>> wrong_replacements(1);
  Check(std::get<TreeStructureError>(AnalyzeFlowConstants(flow,live,values,
      FlowValueEquations{equations,wrong_replacements,{}},primitives,texts))==TreeStructureError::kOwnership);
  std::cout<<"independent expression equations "<<cases<<'\n';
}
void ReadConstants() {
  // Independent finite-set forward oracle. It recomputes incoming possibilities
  // on a three-point graph, then grounds empty cycles as unknown. No production
  // normal-value lattice or sparse dependency machinery computes the answer.
  const std::vector<TreeLiteral> primitives{IntegerLiteral{42},IntegerLiteral{43}};
  const std::vector<std::uint8_t> completed(3,1);
  std::size_t cases=0;
  for(bool symbolic:{false,true})for(unsigned edges=0;edges<512;++edges)for(unsigned actions=0;actions<64;++actions) {
    RecoveryFlow flow{};flow.events.resize(3);flow.bindings.resize(symbolic?3:1);
    if(symbolic)for(unsigned i=1;i<3;++i){flow.bindings[i].kind=BindingKind::kParameter;flow.bindings[i].exposure=FlowBindingExposure::kObservable;flow.bindings[i].stable_entry=true;}
    flow.bindings[0].exposure=FlowBindingExposure::kPrivate;
    std::vector<FlowDefinitionValue> definitions;std::vector<FlowValueEquation> equations(3,FlowBindingValue{{0}});
    std::array<unsigned,3> action{};auto encoded=actions;
    for(unsigned i=0;i<3;++i) {
      action[i]=encoded%4;encoded/=4;flow.events[i].read=SymbolId{0};
      flow.references.push_back({{i},{0},FlowReferenceKind::kRead,ExprId{i}});
      if(action[i]) {
        const auto id=static_cast<std::uint32_t>(definitions.size());
        flow.events[i].definition=FlowDefinitionId{id};flow.definitions.push_back({{i},{0},FlowDefinitionKind::kAssignment});
        if(action[i]==3)definitions.push_back(UnknownFlowValue{});
        else if(symbolic)definitions.push_back(FlowBindingValue{SymbolId{action[i]}});
        else definitions.push_back(FlowPrimitiveValue{primitives[action[i]-1],PrimitiveId{action[i]-1}});
      }
    }
    for(unsigned i=0;i<9;++i)if(edges&(1U<<i)){Link(flow,i/3,i%3);flow.edges.back().completion=i%2?FlowCompletion::kThrow:FlowCompletion::kResumeNext;}
    std::array<bool,3> reachable{true,false,false};bool growing=true;
    while(growing){growing=false;for(unsigned i=0;i<9;++i)if(edges&(1U<<i)){
      if(reachable[i/3]&&!reachable[i%3]){reachable[i%3]=true;growing=true;}
    }}
    std::array<unsigned,3> expected{};
    const auto close=[&] {
      bool changed=true;
      while(changed) {
        changed=false;
        for(unsigned i=0;i<3;++i) {
          unsigned incoming=i==0?1U:0U;bool predecessor=false;
          for(unsigned j=0;j<3;++j)if(reachable[j]&&(edges&(1U<<(j*3+i)))) {
            predecessor=true;incoming|=action[j]?action[j]==3?1U:1U<<action[j]:expected[j];
          }
          if(!predecessor)incoming|=1U;
          incoming|=expected[i];if(incoming!=expected[i]){expected[i]=incoming;changed=true;}
        }
      }
    };
    close();for(auto& state:expected)if(!state)state=1;close();
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    for(unsigned i=0;i<3;++i)Check(bool(live.reachable[i])==reachable[i]);
    if(edges==2&&actions==1){
      const auto shared=std::get<FlowMotion>(AnalyzeFlowMotion(flow,live));
      const auto standalone=std::get<FlowMotion>(AnalyzeFlowMotion(flow));
      Check(shared.next==standalone.next&&shared.previous==standalone.previous);
      auto invalid=live;invalid.reachable.pop_back();
      Check(std::get<TreeStructureError>(AnalyzeFlowMotion(flow,invalid))==TreeStructureError::kOwnership);
    }
    const auto result=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,definitions,
        FlowValueEquations{equations,{},{},completed,{}},primitives,{}));
    for(unsigned i=0;i<3;++i) {
      const bool known=reachable[i]&&(expected[i]==2||expected[i]==4);
      if(symbolic){
        const auto found=std::find_if(result.binding_reads.begin(),result.binding_reads.end(),[&](const auto& read){return read.expression==ExprId{i};});
        Check((found!=result.binding_reads.end())==known);
        if(known)Check(found->binding==SymbolId{expected[i]==2?1U:2U});
        Check(result.reads.empty());
      }else{
        const auto found=std::find_if(result.reads.begin(),result.reads.end(),[&](const auto& read){return read.expression==ExprId{i};});
        Check((found!=result.reads.end())==known);
        if(known)Check(found->primitive==PrimitiveId{expected[i]==2?0U:1U});
        Check(result.binding_reads.empty());
      }
    }
    if(edges==2&&actions==1) {
      const std::vector<std::uint8_t> unavailable(3,0);
      const auto missing=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,definitions,FlowValueEquations{equations,{},{},unavailable,{}},primitives,{}));
      Check(missing.reads.empty()&&missing.binding_reads.empty());
      flow.bindings[0].exposure=FlowBindingExposure::kObservable;
      const auto exposed=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,definitions,FlowValueEquations{equations,{},{},completed,{}},primitives,{}));
      Check(exposed.reads.empty()&&exposed.binding_reads.empty());
      if(symbolic){flow.bindings[0].exposure=FlowBindingExposure::kPrivate;
        flow.definitions.push_back({{},SymbolId{1},FlowDefinitionKind::kAssignment});definitions.push_back(UnknownFlowValue{});
        auto written_live=live;written_live.live_definitions.push_back(1);
        const auto written=std::get<FlowConstants>(AnalyzeFlowConstants(flow,written_live,definitions,FlowValueEquations{equations,{},{},completed,{}},primitives,{}));
        Check(written.binding_reads.empty());
      }
    }
    ++cases;
  }
  // The invariant pass resolves an ordinary read to a literal. An explicit
  // redirected read of the same binding still needs its own contextual fact.
  {
    RecoveryFlow flow{};
    flow.events.resize(3);
    flow.bindings.resize(1);
    flow.bindings[0].exposure = FlowBindingExposure::kPrivate;
    flow.events[0].definition = FlowDefinitionId{0};
    flow.definitions.push_back({{0}, {0}, FlowDefinitionKind::kAssignment});
    for (std::uint32_t i = 1; i < 3; ++i) {
      Link(flow, i - 1, i);
      flow.events[i].read = SymbolId{0};
      flow.references.push_back({{i}, {0}, FlowReferenceKind::kRead, ExprId{i}});
    }
    const auto live = std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    const std::array<FlowDefinitionValue, 1> definitions{
        FlowPrimitiveValue{primitives[0], PrimitiveId{0}}};
    const std::vector<FlowValueEquation> equations(3, FlowBindingValue{{0}});
    std::vector<std::optional<SymbolId>> sources(3);
    sources[2] = SymbolId{0};
    const auto result = std::get<FlowConstants>(AnalyzeFlowConstants(flow, live, definitions,
        FlowValueEquations{equations, {}, {}, completed, {}, {}, {}, sources}, primitives, {}));
    Check(result.values[0] && result.values[0]->literal == PrimitiveId{0});
    Check(result.reads.size() == 1 && result.reads[0].expression == ExprId{2} &&
          result.reads[0].primitive == PrimitiveId{0});

    // An unavailable redirected read does not cancel validation of the
    // invariant substituted into the ordinary read. A redirected source
    // itself takes precedence over that invariant.
    auto invalid = definitions;
    std::get<FlowPrimitiveValue>(invalid[0]).literal = PrimitiveId{2};
    auto disconnected = live;
    disconnected.reachable[2] = 0;
    const FlowValueEquations projection{equations, {}, {}, completed, {}, {}, {}, sources};
    Check(std::get<TreeStructureError>(AnalyzeFlowConstants(
        flow, disconnected, invalid, projection, primitives, {})) == TreeStructureError::kOwnership);
    sources[0] = sources[1] = SymbolId{0};
    const auto redirected = std::get<FlowConstants>(AnalyzeFlowConstants(
        flow, live, definitions, projection, primitives, {}));
    Check(redirected.reads.size() == 2 && redirected.reads[0].expression == ExprId{1} &&
          redirected.reads[1].expression == ExprId{2});

    // An unknown source has no occurrence value. Still reject a mismatched
    // binding before deciding that the invariant solution can be retained.
    flow.bindings.push_back(flow.bindings[0]);
    flow.references[1].binding = SymbolId{1};
    const std::array<FlowDefinitionValue, 1> unknown{UnknownFlowValue{}};
    Check(std::get<TreeStructureError>(AnalyzeFlowConstants(
        flow, live, unknown, projection, primitives, {})) == TreeStructureError::kOwnership);
  }
  // The same known reads must survive a dense bitmap and a sparse selection
  // from the liveness relation. Proof-only roots never supply a value.
  constexpr std::uint32_t point_count = 130;
  for (std::uint32_t bindings : {2U, 22U}) for (const bool bypass : {false, true}) {
    RecoveryFlow flow{};
    flow.events.resize(point_count);
    flow.bindings.resize(bindings);
    flow.bindings[0].exposure = FlowBindingExposure::kPrivate;
    std::vector<FlowValueEquation> equations(point_count, FlowBindingValue{{0}});
    std::vector<std::uint8_t> completed_reads(point_count, 1);
    for (std::uint32_t point = 0; point < point_count; ++point) {
      flow.events[point].read = SymbolId{0};
      flow.references.push_back({{point}, {0}, FlowReferenceKind::kRead, ExprId{point}});
      if (point) Link(flow, point - 1, point);
    }
    flow.events[0].definition = FlowDefinitionId{0};
    flow.events[64].definition = FlowDefinitionId{1};
    flow.definitions = {{{0}, {0}, FlowDefinitionKind::kAssignment},
                        {{64}, {0}, FlowDefinitionKind::kAssignment}};
    if (bypass) Link(flow, 63, 65);
    const std::array<FlowDefinitionValue, 2> definitions{
        FlowPrimitiveValue{primitives[0], PrimitiveId{0}},
        FlowPrimitiveValue{primitives[1], PrimitiveId{1}}};
    std::vector<LiveBinding> proof_queries;
    for (std::uint32_t binding = 1; binding < bindings; ++binding)
      proof_queries.push_back({{point_count - 1}, {binding}});
    const auto live = std::get<FlowLiveness>(AnalyzeFlowLiveness(flow, proof_queries));
    const auto result = std::get<FlowConstants>(AnalyzeFlowConstants(flow, live, definitions,
        FlowValueEquations{equations, {}, {}, completed_reads, {}}, primitives, {}));
    const auto known = bypass ? 64U : point_count - 1;
    Check(result.reads.size() == known);
    for (std::uint32_t i = 0; i < known; ++i) {
      Check(result.reads[i].expression == ExprId{i + 1});
      Check(result.reads[i].primitive == PrimitiveId{i >= 64 ? 1U : 0U});
    }
  }
  std::cout<<"independent per-read normal values "<<cases<<'\n';
}
void InitializedRepresentatives() {
  std::array<StorageBinding,2> bindings{};BindingInterference facts;
  for(auto& binding:bindings){binding.eligible=true;binding.binding_region=SourceRegion{{0},{10}};binding.reference_region=SourceRegion{{2},{3}};}
  bindings[0].initialized_region=CompletionRegion{1,5};bindings[0].reachable_references=CompletionRegion{1,2};
  bindings[1].native_declaration=true;bindings[1].initialized_region=CompletionRegion{3,5};bindings[1].reachable_references=CompletionRegion{3,4};
  facts.affinities.push_back({{0},{1},false});
  // Native spelling cannot make a later initialization cover earlier writes.
  auto plan=std::get<StorageCoalescing>(PlanStorageCoalescing(facts,bindings));
  Check(!plan.storage[0]);Check(plan.storage[1]==SymbolId{0});
  // Unreachable syntax has no completion-order demand; source scope remains.
  bindings[0].reachable_references.reset();
  plan=std::get<StorageCoalescing>(PlanStorageCoalescing(facts,bindings));
  Check(plan.storage[0]==SymbolId{1});Check(!plan.storage[1]);
}
void GroupRepresentatives() {
  // A candidate discarded in an early contraction can be the only slot whose
  // known scope covers the final group. Source placement must not depend on
  // affinity order or on which component root survived DSU balancing.
  std::uint64_t small=0,large=0;
  for(unsigned count:{3U,200U,201U,400U,800U})for(bool reverse:{false,true})
    for(bool reordered:{false,true})for(bool projected:{false,true}) {
      const auto id=[&](unsigned i){return SymbolId{reverse?count-1-i:i};};
      const auto outer=id(0);std::vector<StorageBinding> bindings(count);
      BindingInterference facts;
      for(unsigned i=0;i<count;++i) {
        auto& binding=bindings[id(i).value];binding.eligible=true;
        binding.native_declaration=i!=0;binding.initialization_order=i+1;
        binding.reference_region=i+1==count?SourceRegion{{6},{7}}:SourceRegion{{2},{3}};
        if(i)binding.binding_region=i+1==count?SourceRegion{{6},{8}}:SourceRegion{{2},{4}};
        else if(projected)binding.binding_region=SourceRegion{{0},{10}};
        if(i)facts.affinities.push_back({id(i-1),id(i),false});
      }
      if(reordered)std::reverse(facts.affinities.begin(),facts.affinities.end());
      const auto result=PlanStorageCoalescing(facts,bindings);
      Check(std::holds_alternative<StorageCoalescing>(result));
      const auto& plan=std::get<StorageCoalescing>(result);
      if(!reverse&&!reordered&&!projected){if(count==400)small=plan.storage.size();if(count==800)large=plan.storage.size();}
      for(unsigned i=0;i<count;++i) {
        if(plan.storage[i]!=(i==outer.value?std::nullopt:std::optional{outer}))
          std::cerr<<"group representative count="<<count<<" reverse="<<reverse<<" reordered="<<reordered<<" projected="<<projected<<'\n';
        Check(plan.storage[i]==(i==outer.value?std::nullopt:std::optional{outer}));
      }
      if(count<=201) {
      }
    }
  Check(large<small*3);
}
void StorageScopePreference() {
  // A native narrow slot must not win merely because placement ran first.
  // A broader representative is only a proposal; source integration still
  // proves completion, spelling and activation for every remapped reference.
  for(unsigned count:{2U,200U,201U,400U,800U})for(bool reverse:{false,true})
    for(bool projected:{false,true}) {
      std::vector<StorageBinding> bindings(count);
      const SymbolId outer{reverse?count-1:0};BindingInterference facts;
      for(unsigned i=0;i<count;++i) {
        bindings[i].eligible=true;bindings[i].native_declaration=i!=outer.value;
        bindings[i].initialization_order=i==outer.value?2:1;
        if(i!=outer.value)bindings[i].binding_region=SourceRegion{{2},{4}};
        else if(projected)bindings[i].binding_region=SourceRegion{{0},{6}};
        bindings[i].reference_region=i==outer.value?SourceRegion{{0},{6}}:SourceRegion{{2},{4}};
        if(i!=outer.value)facts.affinities.push_back({SymbolId{i},outer,false});
      }
      const auto result=PlanStorageCoalescing(facts,bindings);
      Check(std::holds_alternative<StorageCoalescing>(result));
      const auto& plan=std::get<StorageCoalescing>(result);
      for(unsigned i=0;i<count;++i)Check(plan.storage[i]==(i==outer.value?std::nullopt:std::optional{outer}));
    }
  std::array<StorageBinding,2> bindings{};BindingInterference facts;
  for(auto& binding:bindings){binding.eligible=true;binding.reference_region=SourceRegion{{2},{4}};}
  bindings[1].native_declaration=true;bindings[1].binding_region=SourceRegion{{2},{4}};
  facts.affinities.push_back({{0},{1},false});
  // Both candidates cover all references: keep the native narrow spelling.
  const auto plan=std::get<StorageCoalescing>(PlanStorageCoalescing(facts,bindings));
  Check(plan.storage[0]==SymbolId{1});Check(!plan.storage[1]);
}
void SnapshotCheckpoints() {
  const auto rejects=[](const auto& action){try{action();return false;}catch(TreeStructureError error){return error==TreeStructureError::kOwnership;}};
  const auto cleanup=[](TestRecoverySchedule& schedule){for(const auto pass:{RecoveryPass::kDeadDefinitions,RecoveryPass::kBindings}){schedule.Start(pass);Check(!schedule.Finish());}};
  // Keeping the result for BindingValues does not authorize intervening
  // passes to consume constants or keep them past a semantic revision.
  for (auto pass : {RecoveryPass::kDeclarations, RecoveryPass::kAliases,
                    RecoveryPass::kSnapshots, RecoveryPass::kStorage}) {
    Check(RetainedFacts(pass).Contains(RecoveryFact::kConstants));
    Check(!RequiredFacts(pass).Contains(RecoveryFact::kConstants));
  }
  Check(!RetainedFacts(RecoveryPass::kDeclarationKinds).Contains(RecoveryFact::kConstants));
  for(unsigned count:{0U,1U,200U,201U,400U,800U})for(bool changes:{false,true}) {
    TestRecoverySchedule schedule;Check(rejects([&]{schedule.Start(RecoveryPass::kSnapshots);}));
    cleanup(schedule);schedule.EnterStorage();Check(rejects([&]{schedule.EnterReadValues();}));
    schedule.Start(RecoveryPass::kSnapshots);Check(!schedule.AlreadyStable());
    Check(rejects([&]{schedule.RequireFact(RecoveryFact::kConstants);}));
    Check(!schedule.Finish());
    for(unsigned i=0;i<count;++i) {
      schedule.Start(RecoveryPass::kStorage);if(changes)Check(schedule.Commit());Check(schedule.Finish()==changes);
      cleanup(schedule);schedule.Start(RecoveryPass::kAliases);Check(!schedule.Finish());
      const auto previous=schedule.Revision();schedule.Start(RecoveryPass::kSnapshots);
      Check(schedule.AlreadyStable()==!changes);
      if(changes)Check(schedule.Commit());Check(schedule.Finish()==changes);
      if(changes)Check(rejects([&]{schedule.RequireCurrent(previous);}));
      Check(!schedule.DemandCleanupNeeded());
    }
    Check(schedule.Revision().value==(changes?count*2:0));schedule.EnterReadValues();
    Check(rejects([&]{schedule.Start(RecoveryPass::kSnapshots);}));
    schedule.Start(RecoveryPass::kBindingValues);
    schedule.RequireFact(RecoveryFact::kConstants);
    Check(!schedule.Finish());schedule.EnterGrammar();
  }
  TestRecoverySchedule dirty;cleanup(dirty);dirty.EnterStorage();
  dirty.Start(RecoveryPass::kInertOperands);Check(dirty.Commit());Check(dirty.Finish());
  dirty.Start(RecoveryPass::kSnapshots);Check(dirty.Commit());Check(dirty.Finish());
  Check(dirty.DemandCleanupNeeded()); // Motion cannot invent a clean checkpoint.
  cleanup(dirty);dirty.Start(RecoveryPass::kSnapshots);Check(dirty.Commit());Check(dirty.Finish());
  Check(!dirty.DemandCleanupNeeded()); // It may transport an existing checkpoint.
  // Even a no-op cleanup must finish its ordered owners before another pass.
  TestRecoverySchedule clean;cleanup(clean);clean.EnterStorage();
  clean.Start(RecoveryPass::kDeadDefinitions);Check(!clean.Finish());
  Check(rejects([&]{clean.Start(RecoveryPass::kSnapshots);}));
  clean.Start(RecoveryPass::kBindings);Check(!clean.Finish());
  clean.Start(RecoveryPass::kSnapshots);Check(!clean.Finish());
  std::cout<<"snapshot shared epoch/cleanup/stage counterexamples passed\n";
}
void ScopedCopyRoots() {
  // Model counterexamples: saved storage can survive a source unit's exit or
  // reallocation. The same static binding must never mean the same new cell.
  // These explicit scope facts are not a certificate for a decoded source tree.
  for(const auto kind:{BindingKind::kLocal,BindingKind::kCatchParameter})
    for(unsigned form=0;form<10;++form)for(bool reverse:{false,true}) {
      const auto point=[&](unsigned i){return FlowPoint{reverse?2-i:i};};
      const auto symbol=[&](unsigned i){return SymbolId{reverse?1-i:i};};
      FunctionTree tree{};tree.scopes={{ScopeKind::kBlock,{}}};
      RecoveryFlow flow{};
      auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
      scopes.events.resize(3);
      for(auto& event:scopes.events)event={ScopeId{0},ScopeId{0}};
      flow.events.resize(3);flow.bindings.resize(2);flow.entry=point(0);
      flow.bindings[symbol(0).value]={BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate};
      auto& root=flow.bindings[symbol(1).value];root.kind=kind;
      root.lifetime=ScopeBindingLifetime{{0},point(0),point(2)};
      flow.definitions={{point(0),symbol(0),FlowDefinitionKind::kAssignment,symbol(1)}};
      flow.events[point(0).value].definition=FlowDefinitionId{0};
      auto& middle=flow.events[point(1).value];
      if(form==1)flow.references.push_back({point(1),symbol(1),FlowReferenceKind::kWrite,StmtId{0}});
      if(form==2){middle.kind=FlowEventKind::kEnterScope;middle.scope=ScopeId{0};}
      if(form==3){middle.kind=FlowEventKind::kLeaveScope;middle.scope=ScopeId{0};}
      if(form==4)scopes.events[point(1).value]={UnmodeledScope{},UnmodeledScope{}};
      if(form==5||form==7)middle.effects=CallbackEffects();
      if(form==6)middle.effects=SourceEffects{analysis::LanguageEffect::kGuard,analysis::LanguageEffect::kGuard,
          analysis::ExceptionalCompletion::kMayThrow};
      if(form==8)middle.effects=SourceEffects{analysis::LanguageEffect::kUserCode,analysis::LanguageEffect::kNone,
          analysis::ExceptionalCompletion::kMayThrow};
      if(form>=5)middle.effect=ExpressionEvaluation::kRequired;
      if(form==9)root.lifetime=UnmodeledBindingLifetime{};
      Link(flow,point(0).value,point(1).value);Link(flow,point(1).value,point(2).value);
      if(form==7||form==8)flow.edges.back().completion=FlowCompletion::kThrow;
      flow.events[point(2).value].read=symbol(0);
      flow.references.push_back({point(2),symbol(0),FlowReferenceKind::kRead,ExprId{0}});
      const std::array<FlowValueEquation,1> equations{FlowBindingValue{symbol(0)}};
      const std::array<std::uint8_t,1> completed{1};
      const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
      const auto result=std::get<FlowCopies>(AnalyzeFlowCopies(flow,live,{equations,{},{},completed}));
      const bool preserved=form==0||form==6||form==8;
      Check(!result.reads.empty()==preserved);
      if(preserved)Check(result.reads.size()==1&&result.reads[0].source==symbol(1));
    }
}
void ScopedCopyOracle() {
  // Independent finite concrete paths: copy makes a snapshot equal to the
  // current value; a write, new unit or callback may replace that value. The
  // reference solver uses neither production transfer nor its copy lattice.
  std::uint64_t cases=0;
  constexpr std::array<std::pair<unsigned,unsigned>,6> routes{{{0,1},{0,2},{1,1},{1,2},{2,0},{2,2}}};
  for(unsigned mask=0;mask<64;++mask)for(unsigned encoded=0;encoded<125;++encoded)for(bool reverse:{false,true}){
    const auto point=[&](unsigned i){return FlowPoint{reverse?2-i:i};};
    const auto symbol=[&](unsigned i){return SymbolId{reverse?1-i:i};};
    FunctionTree tree{};tree.scopes={{ScopeKind::kBlock,{}}};
    RecoveryFlow flow{};
    auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
    scopes.events.resize(3);
    for(auto& event:scopes.events)event={ScopeId{0},ScopeId{0}};
    flow.events.resize(3);flow.bindings.resize(2);flow.entry=point(0);
    flow.bindings[symbol(0).value]={BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate};
    flow.bindings[symbol(1).value].kind=BindingKind::kLocal;
    flow.bindings[symbol(1).value].lifetime=ScopeBindingLifetime{{0},point(0),point(2)};
    std::array<unsigned,3> operations{};auto code=encoded;
    std::array<FlowValueEquation,3> equations;const std::array<std::uint8_t,3> completed{1,1,1};
    for(unsigned i=0;i<3;++i){
      operations[i]=code%5;code/=5;auto& event=flow.events[point(i).value];event.read=symbol(0);
      equations[i]=FlowBindingValue{symbol(0)};
      flow.references.push_back({point(i),symbol(0),FlowReferenceKind::kRead,ExprId{i}});
      if(operations[i]==1){const FlowDefinitionId id{static_cast<std::uint32_t>(flow.definitions.size())};
        event.definition=id;flow.definitions.push_back({point(i),symbol(0),FlowDefinitionKind::kAssignment,symbol(1)});}
      if(operations[i]==2)flow.references.push_back({point(i),symbol(1),FlowReferenceKind::kWrite,StmtId{i}});
      if(operations[i]==3){event.kind=FlowEventKind::kEnterScope;event.scope=ScopeId{0};}
      if(operations[i]==4){event.effects=CallbackEffects();event.effect=ExpressionEvaluation::kRequired;}
    }
    for(unsigned i=0;i<routes.size();++i)if(mask&(1U<<i))Link(flow,point(routes[i].first).value,point(routes[i].second).value);
    std::array<std::array<bool,2>,3> seen{};std::vector<std::pair<unsigned,unsigned>> pending{{0,0}};seen[0][0]=true;
    while(!pending.empty()){
      const auto [at,input]=pending.back();pending.pop_back();
      const auto output=operations[at]==1?1U:operations[at]>=2?0U:input;
      for(unsigned i=0;i<routes.size();++i)if((mask&(1U<<i))&&routes[i].first==at){
        const auto to=routes[i].second;if(!seen[to][output]){seen[to][output]=true;pending.push_back({to,output});}}
    }
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    const auto actual=std::get<FlowCopies>(AnalyzeFlowCopies(flow,live,{equations,{},{},completed}));
    for(unsigned i=0;i<3;++i){const auto found=std::find_if(actual.reads.begin(),actual.reads.end(),[&](const auto& read){return read.expression==ExprId{i};});
      Check((found!=actual.reads.end())==(seen[i][1]&&!seen[i][0]));if(found!=actual.reads.end())Check(found->source==symbol(1));}
    ++cases;
  }
  std::cout<<"independent current-unit copy graphs "<<cases<<'\n';
}
void AvailableCopyOracle() {
  std::uint64_t cases=0;
  // Independent finite concrete state exploration. Roots denote distinct
  // entry values; each source write creates a fresh value. The state records
  // which current root the temporary equals, with no production lattice,
  // sparse facts, dependency graph or transfer helper in the oracle.
  for(unsigned mask=0;mask<512;++mask)for(unsigned encoded=0;encoded<216;++encoded)for(bool reverse:{false,true}) {
    const auto id=[&](unsigned i){return SymbolId{reverse?2-i:i};};
    RecoveryFlow flow{};flow.events.resize(3);flow.bindings.resize(3);flow.entry={0};
    flow.bindings[id(0).value].kind=BindingKind::kCompilerTemporary;flow.bindings[id(0).value].exposure=FlowBindingExposure::kPrivate;
    for(unsigned root=1;root<=2;++root){flow.bindings[id(root).value].kind=BindingKind::kParameter;flow.bindings[id(root).value].stable_entry=(mask&(1U<<(root-1)))!=0;}
    std::array<unsigned,3> operations{};auto code=encoded;
    std::array<FlowValueEquation,3> equations;std::array<std::uint8_t,3> completed{1,std::uint8_t(encoded%2),1};
    for(unsigned point=0;point<3;++point) {
      operations[point]=code%6;code/=6;flow.events[point].read=id(0);equations[point]=FlowBindingValue{id(0)};
      // A reference inside an update is not a replaceable SymbolExpr read.
      if(point==1&&encoded%5==0)equations[point]=UnknownFlowValue{};
      flow.references.push_back({{point},id(0),FlowReferenceKind::kRead,ExprId{point}});
      if(operations[point]) {
        const auto definition=FlowDefinitionId{static_cast<std::uint32_t>(flow.definitions.size())};flow.events[point].definition=definition;
        const bool root_write=operations[point]==3||operations[point]==4;
        const auto target=id(root_write?operations[point]-2:0);
        const auto kind=root_write?FlowDefinitionKind::kUpdate:operations[point]==5?FlowDefinitionKind::kUndefined:FlowDefinitionKind::kAssignment;
        flow.definitions.push_back({{point},target,kind,operations[point]<=2?std::optional{id(operations[point])}:std::nullopt});
      }
    }
    for(unsigned from=0;from<3;++from)for(unsigned to=0;to<3;++to)if(mask&(1U<<(from*3+to)))Link(flow,from,to);
    std::array<std::array<bool,3>,3> seen{};std::vector<std::pair<unsigned,unsigned>> pending{{0,0}};seen[0][0]=true;
    while(!pending.empty()) {
      const auto [point,input]=pending.back();pending.pop_back();auto output=input;
      switch(operations[point]) {
        case 0:break;case 1:output=1;break;case 2:output=2;break;
        case 3:if(input==1)output=0;break;case 4:if(input==2)output=0;break;
        case 5:output=0;break;
      }
      for(unsigned target=0;target<3;++target)if((mask&(1U<<(point*3+target)))&&!seen[target][output]){seen[target][output]=true;pending.push_back({target,output});}
    }
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    const FlowValueEquations expressions{equations,{},{},completed};
    const auto result=std::get<FlowCopies>(AnalyzeFlowCopies(flow,live,expressions));
    std::array<std::optional<SymbolId>,3> actual{};for(const auto& read:result.reads)actual[read.expression.value]=read.source;
    for(unsigned point=0;point<3;++point) {
      std::optional<SymbolId> expected;
      if(completed[point]&&std::holds_alternative<FlowBindingValue>(equations[point])&&!seen[point][0]) {
        if(seen[point][1]&&!seen[point][2]&&flow.bindings[id(1).value].stable_entry)expected=id(1);
        if(seen[point][2]&&!seen[point][1]&&flow.bindings[id(2).value].stable_entry)expected=id(2);
      }
      Check(actual[point]==expected);
    }
    if(!mask&&encoded==1&&!reverse) {
      auto invalid=live;invalid.reachable.pop_back();Check(std::get<TreeStructureError>(AnalyzeFlowCopies(flow,invalid,expressions))==TreeStructureError::kOwnership);
      auto short_reads=expressions;short_reads.completed_reads=std::span{completed}.first(2);Check(std::get<TreeStructureError>(AnalyzeFlowCopies(flow,live,short_reads))==TreeStructureError::kOwnership);
      auto invalid_flow=flow;invalid_flow.definitions[0].point={3};Check(std::get<TreeStructureError>(AnalyzeFlowCopies(invalid_flow,live,expressions))==TreeStructureError::kOwnership);
      invalid_flow=flow;invalid_flow.definitions[0].copy=id(3);Check(std::get<TreeStructureError>(AnalyzeFlowCopies(invalid_flow,live,expressions))==TreeStructureError::kBinding);
    }
    ++cases;
  }
  // A write reference without a modeled normal value still changes storage.
  // Test both destination and source kills; never infer an unchanged value
  // from the absence of a FlowDefinition.
  for(unsigned target:{0U,1U}) {
    RecoveryFlow flow{};flow.events.resize(3);flow.bindings.resize(2);flow.entry={0};
    flow.bindings[0].kind=BindingKind::kCompilerTemporary;flow.bindings[0].exposure=FlowBindingExposure::kPrivate;
    flow.bindings[1].kind=BindingKind::kParameter;flow.bindings[1].stable_entry=true;
    flow.definitions={{{0},{0},FlowDefinitionKind::kAssignment,SymbolId{1}}};flow.events[0].definition=FlowDefinitionId{0};
    Link(flow,0,1);Link(flow,1,2);flow.events[2].read=SymbolId{0};
    flow.references={{{1},{target},FlowReferenceKind::kWrite,StmtId{0}},{{2},{0},FlowReferenceKind::kRead,ExprId{0}}};
    const std::array<FlowValueEquation,1> equations{FlowBindingValue{{0}}};const std::array<std::uint8_t,1> completed{1};
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    Check(std::get<FlowCopies>(AnalyzeFlowCopies(flow,live,{equations,{},{},completed})).reads.empty());
  }
  std::uint64_t small=0,large=0;
  for(unsigned count:{200U,201U,400U,800U}) {
    RecoveryFlow flow{};flow.events.resize(count);flow.bindings.resize(2);flow.entry={0};
    flow.bindings[0].kind=BindingKind::kCompilerTemporary;flow.bindings[0].exposure=FlowBindingExposure::kPrivate;
    flow.bindings[1].kind=BindingKind::kParameter;flow.bindings[1].stable_entry=true;
    flow.definitions={{{0},{0},FlowDefinitionKind::kAssignment,SymbolId{1}},{{count/2},{1},FlowDefinitionKind::kUpdate}};
    flow.events[0].definition=FlowDefinitionId{0};flow.events[count/2].definition=FlowDefinitionId{1};
    std::vector<FlowValueEquation> equations(count,FlowBindingValue{{0}});std::vector<std::uint8_t> completed(count,1);
    for(unsigned i=1;i<count;++i){Link(flow,i-1,i);flow.events[i].read=SymbolId{0};flow.references.push_back({{i},{0},FlowReferenceKind::kRead,ExprId{i}});}
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));const FlowValueEquations expressions{equations,{},{},completed};
    const auto result=std::get<FlowCopies>(AnalyzeFlowCopies(flow,live,expressions));Check(result.reads.size()==count/2);
    for(unsigned i=0;i<result.reads.size();++i)Check(result.reads[i].expression==ExprId{i+1}&&result.reads[i].source==SymbolId{1});
    if(count==400)small=result.reads.size();if(count==800)large=result.reads.size();
  }
  Check(large<small*3);std::cout<<"independent current-copy path states "<<cases<<'\n';
}
void TransitiveCopyOracle() {
  enum class Action : unsigned {kNone,kLeftFirst,kLeftSecond,kRightLeft,kLeftRight,kWriteFirst,kWriteSecond,kClearRight};
  constexpr unsigned actions=8;std::uint64_t cases=0;
  // Concrete finite states retain both private cells' equality with the two
  // current entry values. Copying a private cell transfers its value; changing
  // it cannot retroactively change the other cell's saved value. No production
  // lattice, live fact, query seed or dependency helper computes expectations.
  for(unsigned mask=0;mask<512;++mask)for(unsigned encoded=0;encoded<actions*actions*actions;++encoded)for(bool reverse:{false,true}) {
    const auto id=[&](unsigned i){return SymbolId{reverse?3-i:i};};
    RecoveryFlow flow{};flow.events.resize(3);flow.bindings.resize(4);flow.entry={0};
    for(unsigned cell=0;cell<2;++cell){flow.bindings[id(cell).value].kind=BindingKind::kCompilerTemporary;flow.bindings[id(cell).value].exposure=FlowBindingExposure::kPrivate;}
    for(unsigned root=2;root<4;++root){flow.bindings[id(root).value].kind=BindingKind::kParameter;flow.bindings[id(root).value].stable_entry=(mask&(1U<<(root-2)))!=0;}
    std::array<Action,3> operations{};auto code=encoded;
    std::array<FlowValueEquation,3> equations;std::array<std::uint8_t,3> completed{1,std::uint8_t(encoded%2),1};
    for(unsigned point=0;point<3;++point) {
      operations[point]=static_cast<Action>(code%actions);code/=actions;flow.events[point].read=id(point%2);equations[point]=FlowBindingValue{id(point%2)};
      if(point==1&&encoded%5==0)equations[point]=UnknownFlowValue{};
      flow.references.push_back({{point},id(point%2),FlowReferenceKind::kRead,ExprId{point}});
      std::optional<unsigned> target,source;auto kind=FlowDefinitionKind::kAssignment;
      switch(operations[point]) {
        case Action::kNone:break;
        case Action::kLeftFirst:target=0;source=2;break;case Action::kLeftSecond:target=0;source=3;break;
        case Action::kRightLeft:target=1;source=0;break;case Action::kLeftRight:target=0;source=1;break;
        case Action::kWriteFirst:target=2;kind=FlowDefinitionKind::kUpdate;break;
        case Action::kWriteSecond:target=3;kind=FlowDefinitionKind::kUpdate;break;
        case Action::kClearRight:target=1;kind=FlowDefinitionKind::kUndefined;break;
      }
      if(target){flow.events[point].definition=FlowDefinitionId{static_cast<std::uint32_t>(flow.definitions.size())};flow.definitions.push_back({{point},id(*target),kind,source?std::optional{id(*source)}:std::nullopt});}
    }
    for(unsigned from=0;from<3;++from)for(unsigned to=0;to<3;++to)if(mask&(1U<<(from*3+to)))Link(flow,from,to);
    std::array<std::array<bool,9>,3> seen{};std::vector<std::pair<unsigned,unsigned>> pending{{0,0}};seen[0][0]=true;
    while(!pending.empty()) {
      const auto [point,state]=pending.back();pending.pop_back();unsigned left=state%3,right=state/3;
      switch(operations[point]) {
        case Action::kNone:break;case Action::kLeftFirst:left=1;break;case Action::kLeftSecond:left=2;break;
        case Action::kRightLeft:right=left;break;case Action::kLeftRight:left=right;break;
        case Action::kWriteFirst:if(left==1)left=0;if(right==1)right=0;break;
        case Action::kWriteSecond:if(left==2)left=0;if(right==2)right=0;break;
        case Action::kClearRight:right=0;break;
      }
      const auto output=left+3*right;
      for(unsigned target=0;target<3;++target)if((mask&(1U<<(point*3+target)))&&!seen[target][output]){seen[target][output]=true;pending.push_back({target,output});}
    }
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));const FlowValueEquations expressions{equations,{},{},completed};
    const auto result=std::get<FlowCopies>(AnalyzeFlowCopies(flow,live,expressions));std::array<std::optional<SymbolId>,3> actual{};
    for(const auto& read:result.reads)actual[read.expression.value]=read.source;
    for(unsigned point=0;point<3;++point) {
      std::array<bool,3> values{};for(unsigned state=0;state<9;++state)if(seen[point][state])values[point%2?state/3:state%3]=true;
      std::optional<SymbolId> expected;
      if(completed[point]&&std::holds_alternative<FlowBindingValue>(equations[point])&&!values[0]) {
        if(values[1]&&!values[2]&&flow.bindings[id(2).value].stable_entry)expected=id(2);
        if(values[2]&&!values[1]&&flow.bindings[id(3).value].stable_entry)expected=id(3);
      }
      Check(actual[point]==expected);
    }
    ++cases;
  }
  // Completion queries support proofs but cannot keep an unobserved copy alive.
  RecoveryFlow query{};query.events.resize(3);query.bindings.resize(3);query.entry={0};Link(query,0,1);Link(query,1,2);
  query.definitions={{{0},{0},FlowDefinitionKind::kAssignment,SymbolId{2}},{{1},{1},FlowDefinitionKind::kAssignment,SymbolId{0}}};
  query.events[0].definition=FlowDefinitionId{0};query.events[1].definition=FlowDefinitionId{1};
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(query));
  Check(live.live_in.Contains({{1},{0}}));Check(live.live_definitions[0]);
  const auto demand=std::get<FlowDemand>(AnalyzeFlowDemand(query));Check(demand.definitions==std::vector<std::uint8_t>({0,0}));
  auto invalid=query;invalid.definitions[0].copy=SymbolId{3};Check(std::get<TreeStructureError>(AnalyzeFlowLiveness(invalid))==TreeStructureError::kOwnership);
  invalid=query;invalid.definitions[0].point=FlowPoint{3};Check(std::get<TreeStructureError>(AnalyzeFlowLiveness(invalid))==TreeStructureError::kOwnership);
  for(bool split:{false,true})for(bool reverse:{false,true}) {
  std::uint64_t previous=0;
  for(unsigned count:{200U,201U,400U,800U}) {
    RecoveryFlow flow{};flow.events.resize(count+1);flow.bindings.resize(count+1);flow.entry={0};
    flow.bindings[0].kind=BindingKind::kParameter;flow.bindings[0].stable_entry=true;
    for(unsigned i=1;i<=count;++i){flow.bindings[i].kind=BindingKind::kCompilerTemporary;flow.bindings[i].exposure=FlowBindingExposure::kPrivate;Link(flow,i-1,i);
      flow.events[i-1].definition=FlowDefinitionId{i-1};flow.definitions.push_back({{i-1},{i},FlowDefinitionKind::kAssignment,SymbolId{i-1}});}
    if(split){
      for(unsigned i=1;i<=count;++i)flow.events.emplace_back();
      flow.edges.clear();for(auto& event:flow.events){event.incoming.reset();event.outgoing.reset();}
      for(unsigned i=1;i<=count;++i){Link(flow,i-1,count+i);Link(flow,count+i,i);}
    }
    auto read_point=FlowPoint{count};
    if(reverse){
      const auto mapped=[&](FlowPoint point){return FlowPoint{static_cast<std::uint32_t>(flow.events.size()-1-point.value)};};
      for(auto& edge:flow.edges){edge.from=mapped(edge.from);edge.to=mapped(edge.to);}
      for(auto& definition:flow.definitions)definition.point=mapped(definition.point);
      flow.entry=mapped(flow.entry);read_point=mapped(read_point);std::reverse(flow.events.begin(),flow.events.end());
    }
    flow.events[read_point.value].read=SymbolId{count};flow.references={{{read_point},{count},FlowReferenceKind::kRead,ExprId{0}}};
    const std::array<FlowValueEquation,1> equations{FlowBindingValue{{count}}};const std::array<std::uint8_t,1> completed{1};
    const auto lives=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));const FlowValueEquations expressions{equations,{},{},completed};
    const auto result=std::get<FlowCopies>(AnalyzeFlowCopies(flow,lives,expressions));Check(result.reads.size()==1&&result.reads[0].source==SymbolId{0});
    const auto work=flow.events.size()+flow.edges.size();if(count>=400)Check(work<previous*3);previous=work;
    // An exposed intermediate can change independently of graph writes. It
    // cannot transfer an entry-root proof through an unmodeled external cell.
    flow.bindings[count/2].exposure=FlowBindingExposure::kObservable;
    Check(std::get<FlowCopies>(AnalyzeFlowCopies(flow,lives,expressions)).reads.empty());
  }
  }
  std::cout<<"independent transitive-copy path states "<<cases<<'\n';
}
void CompletionCycles() {
  std::uint64_t cases=0;
  for(unsigned mask=0;mask<512;++mask)for(bool reverse:{false,true})for(bool split:{false,true}) {
    RecoveryFlow flow{};flow.events.resize(3);bool reach[3][3]{};
    for(unsigned edge=0;edge<9;++edge)if(mask&(1U<<edge)) {
      reach[edge/3][edge%3]=true;
      if(split){const auto middle=static_cast<unsigned>(flow.events.size());flow.events.emplace_back();Link(flow,edge/3,middle);Link(flow,middle,edge%3);}
      else Link(flow,edge/3,edge%3);
      flow.edges.back().completion=edge%2?FlowCompletion::kResumeThrow:FlowCompletion::kConservativeCleanup;
    }
    if(reverse) {
      const auto remap=[&](FlowPoint point){return FlowPoint{static_cast<unsigned>(flow.events.size()-1-point.value)};};
      for(auto& edge:flow.edges){edge.from=remap(edge.from);edge.to=remap(edge.to);}std::reverse(flow.events.begin(),flow.events.end());
    }
    for(unsigned k=0;k<3;++k)for(unsigned i=0;i<3;++i)for(unsigned j=0;j<3;++j)reach[i][j]|=reach[i][k]&&reach[k][j];
    const auto result=std::get<FlowCycles>(AnalyzeFlowCycles(flow));
    for (const auto& edge : flow.edges) {
      const auto from = result.components[edge.from.value];
      const auto to = result.components[edge.to.value];
      Check(from <= to);
    }

    const auto vertex = [&](unsigned i) { return reverse ? flow.events.size() - 1 - i : i; };
    for (unsigned i = 0; i < 3; ++i) {
      Check(bool(result.cyclic[vertex(i)]) == reach[i][i]);
      for (unsigned j = 0; j < i; ++j) {
        const bool same = result.components[vertex(i)] == result.components[vertex(j)];
        Check(same == (reach[i][j] && reach[j][i]));
      }
    }
    ++cases;
  }
  for(bool cycle:{false,true}) {
    std::uint64_t previous=0;
    for(unsigned count:{200U,201U,400U,800U}) {
      RecoveryFlow flow{};flow.events.resize(count);
      for(unsigned i=1;i<count;++i)Link(flow,i-1,i);if(cycle)Link(flow,count-1,0);
      const auto result=std::get<FlowCycles>(AnalyzeFlowCycles(flow));for(const auto point:result.cyclic)Check(bool(point)==cycle);

      flow.edges[0].to=FlowPoint{count};Check(std::get<TreeStructureError>(AnalyzeFlowCycles(flow))==TreeStructureError::kTarget);
    }
  }
  std::cout<<"independent completion cycle graphs "<<cases<<'\n';
}
void LocalCompletionOracle() {
  // A dense reference walks each jump's actual ancestor chain. Production
  // indexes active normal exits and accumulates differences once instead.
  std::uint64_t cases=0;
  for(unsigned p2=0;p2<2;++p2)for(unsigned p3=0;p3<3;++p3)
    for(unsigned encoded=0;encoded<81;++encoded)for(unsigned targets=0;targets<81;++targets)for(bool reverse:{false,true}) {
      RecoveryFlow flow{};flow.events.resize(7);flow.statements.resize(4);flow.statement_semantics.resize(4);
      std::array<unsigned,4> parent{0,0,p2,p3},exits{};std::array<bool,4> expected{};unsigned boundaries=encoded,destinations=targets;
      const auto id=[&](unsigned i){return StmtId{reverse?3-i:i};};
      for(unsigned i=0;i<4;++i) {
        const auto at=id(i);exits[i]=4+boundaries%3;boundaries/=3;flow.statement_order.push_back(at);
        flow.statement_semantics[at.value]=FlowStatement{i?std::optional{id(parent[i])}:std::nullopt,FlowStatementCompletion::kJump,FlowStatementProgress::kFinite,FlowPoint{exits[i]}};
        flow.events[i].owner=at;const auto target=4+destinations%3;destinations/=3;
        Link(flow,i,target);flow.edges.back().completion=FlowCompletion::kJump;
        auto current=i;
        while(exits[current]!=target) {expected[current]=true;if(!current)break;current=parent[current];}
      }
      const auto result=std::get<FlowStatements>(AnalyzeFlowStatements(flow));
      for(unsigned i=0;i<4;++i)Check(result.rows[id(i).value].full.abrupt==expected[i]);++cases;
    }
  for(bool consumed:{false,true}) {
    std::uint64_t previous=0;
    for(unsigned count:{200U,201U,400U,800U}) {
      RecoveryFlow flow{};flow.events.resize(count+2);flow.statements.resize(count);flow.statement_semantics.resize(count);
      for(unsigned i=0;i<count;++i) {
        flow.statement_order.push_back({i});flow.statement_semantics[i]=FlowStatement{i?std::optional{StmtId{i-1}}:std::nullopt,FlowStatementCompletion::kJump,FlowStatementProgress::kFinite,FlowPoint{count}};
        flow.events[i].owner=StmtId{i};Link(flow,i,consumed?count:count+1);flow.edges.back().completion=FlowCompletion::kJump;
      }
      const auto result=std::get<FlowStatements>(AnalyzeFlowStatements(flow));for(const auto& row:result.rows)Check(row.full.Inert()==consumed);

      flow.edges[0].completion=FlowCompletion::kConservativeCleanup;
      Check(std::get<FlowStatements>(AnalyzeFlowStatements(flow)).rows[0].full.cleanup);
    }
  }
  for(const auto completion:{FlowCompletion::kThrow,FlowCompletion::kReturn,FlowCompletion::kResumeThrow,FlowCompletion::kResumeReturn,FlowCompletion::kResumeNext}) {
    RecoveryFlow flow{};flow.events.resize(2);flow.events[0].owner=StmtId{0};flow.statements.resize(1);
    flow.statement_order={{0}};flow.statement_semantics={FlowStatement{{},FlowStatementCompletion::kNormal,FlowStatementProgress::kFinite,FlowPoint{1}}};
    Link(flow,0,1);flow.edges.back().completion=completion;
    const auto result=std::get<FlowStatements>(AnalyzeFlowStatements(flow));
    Check(result.rows[0].full.abrupt==(completion!=FlowCompletion::kResumeNext));
    Check(result.rows[0].full.suspension==(completion==FlowCompletion::kResumeNext||completion==FlowCompletion::kResumeThrow||completion==FlowCompletion::kResumeReturn));
  }
  std::cout<<"independent local completion forests "<<cases<<'\n';
}
void StatementObservationOracle() {
  // Slow independent reference: inspect each descendant separately. Production
  // must aggregate once, including unreachable retained syntax and private defs.
  std::uint64_t cases=0;
  for(unsigned p2=0;p2<2;++p2)for(unsigned p3=0;p3<3;++p3)
    for(unsigned encoded=0;encoded<2401;++encoded)for(bool reverse:{false,true}) {
      RecoveryFlow flow{};flow.statements.resize(4);flow.statement_semantics.resize(4);
      std::array<unsigned,4> direct{},parents{0,0,p2,p3};unsigned values=encoded;
      const auto id=[&](unsigned i){return StmtId{reverse?3-i:i};};
      for(unsigned i=0;i<4;++i) {
        const auto feature=values%7;values/=7;direct[i]=feature?1U<<(feature-1):0;
        const auto at=id(i);flow.statement_order.push_back(at);
        flow.statement_semantics[at.value]=FlowStatement{i?std::optional{id(parents[i])}:std::nullopt};
        auto& statement=*flow.statement_semantics[at.value];
        if(direct[i]&4)statement.completion=FlowStatementCompletion::kAbrupt;
        if(direct[i]&8)statement.completion=FlowStatementCompletion::kCleanup;
        if(direct[i]&16)statement.progress=FlowStatementProgress::kMayRepeat;
        FlowEvent event;event.owner=at;
        if(direct[i]&1)event.effect=ExpressionEvaluation::kRequired;
        if(direct[i]&2) {
          event.definition=FlowDefinitionId{static_cast<unsigned>(flow.definitions.size())};
          flow.definitions.push_back({FlowPoint{static_cast<unsigned>(flow.events.size())},{0},FlowDefinitionKind::kUndefined});
        }
        if(direct[i]&32)event.kind=FlowEventKind::kSuspend;
        flow.events.push_back(event);
      }
      if(reverse)std::reverse(flow.events.begin(),flow.events.end());
      const auto result=std::get<FlowStatements>(AnalyzeFlowStatements(flow));
      for(unsigned i=0;i<4;++i) {
        unsigned expected=direct[i];
        for(unsigned j=i+1;j<4;++j) {
          auto parent=parents[j];while(parent>i)parent=parents[parent];
          if(parent==i)expected|=direct[j];
        }
        const auto& actual=result.rows[id(i).value].full;
        const unsigned mask=(actual.evaluation==ExpressionEvaluation::kRequired?1U:0U)|
            (actual.definitions?2U:0U)|(actual.abrupt?4U:0U)|(actual.cleanup?8U:0U)|
            (actual.repetition?16U:0U)|(actual.suspension?32U:0U);
        Check(mask==expected);Check(actual.Inert()==!expected);
      }
      ++cases;
    }
  for(bool chain:{false,true}) {
    std::uint64_t previous=0;
    for(unsigned count:{200U,201U,400U,800U}) {
      RecoveryFlow flow{};flow.statements.resize(count);flow.statement_semantics.resize(count);
      for(unsigned i=0;i<count;++i) {
        flow.statement_semantics[i]=FlowStatement{i?std::optional{StmtId{chain?i-1:0}}:std::nullopt};flow.statement_order.push_back({i});
        FlowEvent event;event.owner=StmtId{i};if(i==count-1)event.effect=ExpressionEvaluation::kRequired;flow.events.push_back(event);
      }
      const auto result=std::get<FlowStatements>(AnalyzeFlowStatements(flow));
      for(unsigned i=0;i<count;++i)Check(result.rows[i].full.Inert()==!(chain||i==0||i==count-1));

      auto invalid=flow;invalid.statement_order.push_back({0});Check(std::get<TreeStructureError>(AnalyzeFlowStatements(invalid))==TreeStructureError::kOwnership);
      invalid=flow;invalid.statement_semantics[0]->parent=StmtId{count-1};Check(std::get<TreeStructureError>(AnalyzeFlowStatements(invalid))==TreeStructureError::kOwnership);
      invalid=flow;invalid.events[0].owner=StmtId{count};Check(std::get<TreeStructureError>(AnalyzeFlowStatements(invalid))==TreeStructureError::kOwnership);
    }
  }
  TestRecoverySchedule schedule;schedule.Start(RecoveryPass::kInertStatements);
  schedule.RequireFact(RecoveryFact::kStatements);schedule.RequireFact(RecoveryFact::kCycles);schedule.RequireFact(RecoveryFact::kExpressions);schedule.RequireFact(RecoveryFact::kFlow);
  const auto revision=schedule.Revision();Check(schedule.Commit());
  const auto rejects=[](const auto& action){try{action();return false;}catch(TreeStructureError error){return error==TreeStructureError::kOwnership;}};
  Check(rejects([&]{schedule.RequireFact(RecoveryFact::kStatements);}));Check(rejects([&]{schedule.RequireFact(RecoveryFact::kCycles);}));Check(schedule.Finish());
  Check(rejects([&]{schedule.RequireCurrent(revision);}));
  schedule.Start(RecoveryPass::kInertOperands);Check(rejects([&]{schedule.RequireFact(RecoveryFact::kStatements);}));Check(!schedule.Finish());
  std::cout<<"independent statement observation forests "<<cases<<'\n';
}
void StatementEntryOracle() {
  // Reference walks each descendant and excludes only the queried statement's
  // own carried evaluation. AST completion/lifetime and child effects remain.
  std::uint64_t cases=0;
  for(bool chain:{false,true})for(unsigned encoded=0;encoded<512;++encoded)
    for(unsigned carried=0;carried<8;++carried)for(bool reverse:{false,true}) {
      RecoveryFlow flow;flow.statements.resize(3);flow.expressions.resize(3);flow.statement_semantics.resize(3);
      std::array<unsigned,3> full{},local{},parents{0,0,chain?1U:0U};unsigned code=encoded;
      const auto id=[&](unsigned i){return StmtId{reverse?2-i:i};};
      for(unsigned i=0;i<3;++i) {
        const auto feature=code%8;code/=8;const bool entry=(carried&(1U<<i))!=0;
        flow.statement_order.push_back(id(i));auto& statement=flow.statement_semantics[id(i).value];
        statement=FlowStatement{i?std::optional{id(parents[i])}:std::nullopt};
        if(entry)statement->entry_value=ExprId{i};
        FlowEvent event;event.owner=id(i);event.entry_evaluation=entry;
        switch(feature) {
          case 0:break;
          case 1:event.effect=ExpressionEvaluation::kRequired;full[i]=1;break;
          case 2:event.definition=FlowDefinitionId{0};full[i]=2;break;
          case 3:statement->completion=FlowStatementCompletion::kAbrupt;full[i]=4;break;
          case 4:statement->completion=FlowStatementCompletion::kCleanup;full[i]=8;break;
          case 5:statement->progress=FlowStatementProgress::kMayRepeat;full[i]=16;break;
          case 6:event.kind=FlowEventKind::kSuspend;full[i]=32;break;
          case 7:full[i]=4;break;
        }
        local[i]=entry&&(feature==1||feature==2||feature==6||feature==7)?0:full[i];
        flow.events.push_back(event);
        if(feature==7){FlowEvent target;flow.events.push_back(target);Link(flow,flow.events.size()-2,flow.events.size()-1);flow.edges.back().completion=FlowCompletion::kThrow;}
      }
      const auto result=std::get<FlowStatements>(AnalyzeFlowStatements(flow));
      const auto mask=[](const StatementObservations& o){return (o.evaluation==ExpressionEvaluation::kRequired?1U:0U)|(o.definitions?2U:0U)|(o.abrupt?4U:0U)|(o.cleanup?8U:0U)|(o.repetition?16U:0U)|(o.suspension?32U:0U);};
      for(unsigned i=0;i<3;++i) {
        auto expected=full[i],residual=local[i];
        for(unsigned j=i+1;j<3;++j){auto parent=parents[j];while(parent>i)parent=parents[parent];if(parent==i){expected|=full[j];residual|=full[j];}}
        Check(mask(result.rows[id(i).value].full)==expected);Check(mask(result.rows[id(i).value].residual)==residual);
      }
      ++cases;
    }
  for(const auto completion:{FlowCompletion::kThrow,FlowCompletion::kReturn,FlowCompletion::kResumeNext,FlowCompletion::kResumeThrow,FlowCompletion::kResumeReturn,FlowCompletion::kConservativeCleanup}) {
    RecoveryFlow flow;flow.events.resize(2);flow.events[0].owner=StmtId{0};flow.events[0].entry_evaluation=true;
    flow.statements.resize(1);flow.expressions.resize(1);flow.statement_order={{0}};flow.statement_semantics={FlowStatement{}};flow.statement_semantics[0]->entry_value=ExprId{0};
    Link(flow,0,1);flow.edges.back().completion=completion;
    const auto result=std::get<FlowStatements>(AnalyzeFlowStatements(flow));
    Check(result.rows[0].residual.Inert()==(completion!=FlowCompletion::kReturn&&completion!=FlowCompletion::kConservativeCleanup));
    flow.statement_semantics[0]->entry_value.reset();Check(std::get<TreeStructureError>(AnalyzeFlowStatements(flow))==TreeStructureError::kOwnership);
  }
  const auto rejects=[](const auto& action){try{action();return false;}catch(TreeStructureError error){return error==TreeStructureError::kOwnership;}};
  TestRecoverySchedule schedule;Check(rejects([&]{schedule.Start(RecoveryPass::kStatementValues);}));
  const auto cleanup=[&]{for(const auto pass:{RecoveryPass::kDeadDefinitions,RecoveryPass::kBindings}){schedule.Start(pass);Check(!schedule.Finish());}};
  cleanup();schedule.EnterStorage();schedule.Start(RecoveryPass::kSnapshots);Check(!schedule.Finish());schedule.EnterReadValues();
  Check(rejects([&]{schedule.Start(RecoveryPass::kStatementValues);}));
  schedule.Start(RecoveryPass::kBindingValues);Check(schedule.Commit());Check(schedule.Finish());
  Check(rejects([&]{schedule.Start(RecoveryPass::kStatementValues);}));cleanup();
  const auto revision=schedule.Revision();schedule.Start(RecoveryPass::kStatementValues);
  schedule.RequireFact(RecoveryFact::kStatements);schedule.RequireFact(RecoveryFact::kCycles);schedule.RequireFact(RecoveryFact::kFlow);
  Check(schedule.Commit());Check(rejects([&]{schedule.RequireCurrent(revision);}));Check(schedule.Finish());
  Check(schedule.DemandCleanupNeeded());cleanup();schedule.EnterGrammar();
  Check(rejects([&]{schedule.Start(RecoveryPass::kStatementValues);}));
  std::cout<<"independent statement entry forests "<<cases<<'\n';
}
void InitializationInvalidation() {
  const auto rejects=[](const auto& action) {
    try {action();return false;}catch(TreeStructureError error){return error==TreeStructureError::kOwnership;}
  };
  const auto cleanup=[](TestRecoverySchedule& schedule) {
    for(const auto pass:{RecoveryPass::kDeadDefinitions,RecoveryPass::kBindings}) {
      schedule.Start(pass);Check(!schedule.Finish());
    }
  };
  // Every commit invalidates occurrence initialization. There is no per-pass
  // preservation whitelist or API for blessing an old proof as a new one.
  const std::array obligations{
      RecoveryPass::kDeclarations,RecoveryPass::kConstants,RecoveryPass::kBindingValues,
      RecoveryPass::kAliases,RecoveryPass::kStoredResults,RecoveryPass::kDeadDefinitions,
      RecoveryPass::kBindings,RecoveryPass::kSnapshots,
      RecoveryPass::kStorage,RecoveryPass::kInertStatements,RecoveryPass::kInertOperands,
      RecoveryPass::kStatementValues,RecoveryPass::kLoopInitializers,RecoveryPass::kLoopDeclarations,RecoveryPass::kDeclarationKinds};
  for(const auto pass:obligations)for(bool commit:{false,true}) {
    TestRecoverySchedule schedule;
    if(pass==RecoveryPass::kDeclarations||pass==RecoveryPass::kAliases)cleanup(schedule);
    const bool grammar=PassContract(pass).scope==RecoveryPassScope::kGrammar;
    if(pass==RecoveryPass::kSnapshots||pass==RecoveryPass::kStorage||
        pass==RecoveryPass::kBindingValues||pass==RecoveryPass::kStatementValues||grammar) {
      cleanup(schedule);schedule.EnterStorage();
      if(pass!=RecoveryPass::kSnapshots&&pass!=RecoveryPass::kStorage) {
        schedule.Start(RecoveryPass::kSnapshots);Check(!schedule.Finish());schedule.EnterReadValues();
        if(pass!=RecoveryPass::kBindingValues) {
          schedule.Start(RecoveryPass::kBindingValues);Check(!schedule.Finish());if(grammar)schedule.EnterGrammar();
        }
      }
    }
    if(pass==RecoveryPass::kBindings) {
      schedule.Start(RecoveryPass::kDeadDefinitions);Check(!schedule.Finish());
    }
    const auto source=schedule.Revision();
    schedule.Start(pass);schedule.RequireCurrent(source);
    if(commit) {
      Check(schedule.Commit());const auto target=schedule.Revision();
      Check(target.value==source.value+1);
      Check(rejects([&]{schedule.RequireCurrent(target);})); // No reads during a partly committed batch.
      Check(!schedule.Commit()); // Further writes do not create another evidence revision.
      Check(schedule.Finish());schedule.RequireCurrent(target);
      Check(rejects([&]{schedule.RequireCurrent(source);}));
    }else{Check(!schedule.Finish());schedule.RequireCurrent(source);}
  }
  for(unsigned count:{0U,1U,200U,201U,400U,800U}) {
    TestRecoverySchedule schedule;auto proof=schedule.Revision();
    for(unsigned i=0;i<count;++i) {
      // Consecutive commits cannot carry an old occurrence proof through a
      // normalization pass. Fresh analysis owns the new revision.
      schedule.Start(i%2?RecoveryPass::kStoredResults:RecoveryPass::kInertOperands);
      schedule.RequireCurrent(proof);Check(schedule.Commit());
      Check(rejects([&]{schedule.RequireCurrent(proof);}));
      const auto next=schedule.Revision();Check(!schedule.Commit());Check(schedule.Finish());
      Check(rejects([&]{schedule.RequireCurrent(proof);}));proof=next;schedule.RequireCurrent(proof);
    }
    Check(proof.value==count);
    schedule.Start(RecoveryPass::kConstants);Check(schedule.Commit());Check(schedule.Finish());
    Check(rejects([&]{schedule.RequireCurrent(proof);}));
  }
  std::cout<<"initialization evidence phase/revision/invalidation counterexamples passed\n";
}
void StablePassAttempts() {
  using Pass=RecoveryPass;
  const auto rejects=[](const auto& action){try{action();return false;}catch(TreeStructureError error){return error==TreeStructureError::kOwnership;}};
  for(const unsigned count:{1U,200U,201U,400U,800U}) {
    TestRecoverySchedule schedule;unsigned runs=0;
    Check(rejects([&]{(void)schedule.AlreadyStable();}));
    const auto attempt=[&](Pass pass,bool change) {
      schedule.Start(pass);
      const bool stable=schedule.AlreadyStable();
      if(!stable){++runs;if(change){Check(schedule.Commit());Check(rejects([&]{(void)schedule.AlreadyStable();}));}}
      Check(schedule.Finish()==(!stable&&change));
      return stable;
    };
    Check(!attempt(Pass::kInertOperands,false));
    for(unsigned i=0;i<count;++i)Check(attempt(Pass::kInertOperands,false));
    Check(runs==1);
    // A different owner changes the projection. The previous no-op is stale.
    Check(!attempt(Pass::kStoredResults,true));
    Check(!attempt(Pass::kInertOperands,false));Check(runs==3);
    // A modifying attempt never certifies its own new projection as stable.
    Check(!attempt(Pass::kStoredResults,false));
    Check(attempt(Pass::kStoredResults,false));Check(runs==4);
    for(const auto pass:{Pass::kDeadDefinitions,Pass::kBindings})Check(!attempt(pass,false));
    Check(!schedule.DemandCleanupNeeded());
    // Stage legality and prerequisite checks remain mandatory, but unchanged
    // semantic inputs retain their no-op certificate across the barrier.
    schedule.EnterStorage();Check(attempt(Pass::kInertOperands,false));
    Check(attempt(Pass::kInertOperands,false));
    Check(!attempt(Pass::kSnapshots,false));schedule.EnterReadValues();
    Check(attempt(Pass::kInertOperands,false));
    Check(!attempt(Pass::kBindingValues,false));schedule.EnterGrammar();
    Check(rejects([&]{schedule.Start(Pass::kInertOperands);}));
  }
}
void PassPrerequisites() {
  using Pass=RecoveryPass;using Barrier=RecoveryBarrier;
  const std::vector<Pass> cleanup{Pass::kDeadDefinitions,Pass::kBindings};
  const auto rejects=[](const auto& action){try{action();return false;}catch(TreeStructureError error){return error==TreeStructureError::kOwnership;}};
  const auto commit=[](Pass pass,unsigned changes) {
    switch(pass) {
      case Pass::kDeadDefinitions:return bool(changes&1U);
      case Pass::kBindings:return bool(changes&2U);
      case Pass::kBindingValues:return bool(changes&4U);
      case Pass::kSnapshots:return bool(changes&8U);
      default:Check(false);return false;
    }
  };
  const auto prepare=[&](TestRecoverySchedule& schedule,auto request,unsigned changes) {
    std::vector<Pass> trace;
    while(const auto dependency=schedule.Prerequisite(request)) {
      trace.push_back(*dependency);
      // An unfinished cleanup can precede read values and their cleanup.
      // This independent protocol bound catches cycles in the scheduler.
      Check(trace.size()<=2*cleanup.size()+1);
      const auto before=schedule.Revision();schedule.Start(*dependency);
      if(commit(*dependency,changes))Check(schedule.Commit());
      Check(schedule.Finish()==commit(*dependency,changes));
      Check(schedule.Revision().value==before.value+unsigned(commit(*dependency,changes)));
    }
    return trace;
  };
  for(unsigned changes=0;changes<16;++changes) {
    for(const auto consumer:{Pass::kDeclarations,Pass::kAliases}) {
      TestRecoverySchedule schedule;
      Check(rejects([&]{schedule.Start(consumer);}));
      Check(prepare(schedule,consumer,changes)==cleanup);
      Check(!schedule.DemandCleanupNeeded());
      schedule.Start(consumer);Check(!schedule.Finish());
      Check(prepare(schedule,consumer,changes).empty());
      schedule.Start(consumer);Check(schedule.Commit());Check(schedule.Finish());
      Check(prepare(schedule,consumer,changes)==cleanup);
    }
    for(bool dirty:{false,true})for(bool resumed:{false,true}) {
      TestRecoverySchedule schedule;const auto original=schedule.Revision();
      Check(!schedule.Prerequisite(Pass::kConstants));
      Check(!schedule.Prerequisite(Pass::kStoredResults));
      Check(rejects([&]{(void)schedule.Prerequisite(Barrier::kGrammar);}));
      Check(rejects([&]{schedule.Arrive(Barrier::kStorage);}));
      Check(schedule.Revision().value==original.value);
      Check(prepare(schedule,Barrier::kStorage,changes)==cleanup);schedule.Arrive(Barrier::kStorage);
      if(dirty){schedule.Start(Pass::kStorage);Check(schedule.Commit());
        Check(rejects([&]{(void)schedule.Prerequisite(Barrier::kReadValues);}));Check(schedule.Finish());}
      Check(!schedule.Prerequisite(Pass::kAliases)); // Values-only cleanup prerequisite.
      auto expected=std::vector<Pass>{Pass::kSnapshots};if(dirty)expected.insert(expected.end(),cleanup.begin(),cleanup.end());
      Check(prepare(schedule,Barrier::kReadValues,changes)==expected);schedule.Arrive(Barrier::kReadValues);
      if(resumed){schedule.Start(Pass::kDeadDefinitions);Check(!schedule.Finish());}
      Check(rejects([&]{schedule.Start(Pass::kStatementValues);}));
      expected=resumed?std::vector<Pass>{Pass::kBindings}:std::vector<Pass>{};
      expected.push_back(Pass::kBindingValues);if(changes&4U)expected.insert(expected.end(),cleanup.begin(),cleanup.end());
      Check(prepare(schedule,Pass::kStatementValues,changes)==expected);
      schedule.Start(Pass::kStatementValues);Check(schedule.Commit());Check(schedule.Finish());
      Check(prepare(schedule,Barrier::kGrammar,changes)==cleanup);schedule.Arrive(Barrier::kGrammar);
      Check(rejects([&]{(void)schedule.Prerequisite(Pass::kConstants);}));
      Check(rejects([&]{(void)schedule.Prerequisite(Barrier::kDemand);}));
    }
    TestRecoverySchedule pending;
    pending.Start(Pass::kDeadDefinitions);Check(!pending.Finish());
    Check(prepare(pending,Pass::kAliases,changes)==std::vector<Pass>{Pass::kBindings});
    Check(!pending.Prerequisite(Pass::kAliases));
  }
  for(unsigned count:{200U,201U,400U,800U}) {
    TestRecoverySchedule schedule;std::size_t attempts=0;
    for(unsigned i=0;i<count;++i) {
      attempts+=prepare(schedule,Pass::kAliases,0).size();
      schedule.Start(Pass::kAliases);Check(schedule.Commit());Check(schedule.Finish());
    }
    Check(attempts==count*cleanup.size());Check(schedule.Revision().value==count);
    std::cout<<"prerequisite requests "<<count<<" dependency attempts "<<attempts<<'\n';
  }
}
void PassContracts() {
  const auto rejects=[](const auto& action) {
    try {action();return false;}catch(TreeStructureError error){return error==TreeStructureError::kOwnership;}
  };
  const auto cleanup=[](TestRecoverySchedule& schedule) {
    for(const auto pass:{RecoveryPass::kDeadDefinitions,RecoveryPass::kBindings}) {
      schedule.Start(pass);Check(!schedule.Finish());
    }
  };
  // These are ownership/order counterexamples, independent of source layout.
  // A proposal can only read its declared facts on its unchanged projection.
  TestRecoverySchedule schedule;
  schedule.Start(RecoveryPass::kStoredResults);
  const auto original=schedule.Revision();
  schedule.RequireFact(RecoveryFact::kExpressions);
  schedule.RequireFact(RecoveryFact::kFlow); // Joint expression/flow bootstrap.
  schedule.RequireFact(RecoveryFact::kLoopEntries);
  Check(rejects([&]{schedule.RequireFact(RecoveryFact::kConstants);}));
  Check(rejects([&]{schedule.RequireFact(RecoveryFact::kCopies);}));
  Check(rejects([&]{schedule.Start(RecoveryPass::kAliases);}));
  Check(schedule.Commit());Check(!schedule.Commit());
  Check(rejects([&]{schedule.RequireFact(RecoveryFact::kExpressions);}));
  Check(rejects([&]{schedule.RequireFact(RecoveryFact::kLoopEntries);}));
  Check(rejects([&]{schedule.RequireCurrent(original);}));
  Check(schedule.Finish());
  Check(schedule.Revision().value==original.value+1);
  Check(rejects([&]{schedule.RequireCurrent(original);})); // Stale even after commit has finished.
  Check(rejects([&]{schedule.Start(RecoveryPass::kAliases);}));
  Check(rejects([&]{schedule.EnterStorage();}));
  schedule.Start(RecoveryPass::kConstants);
  schedule.RequireFact(RecoveryFact::kConstants);
  schedule.RequireFact(RecoveryFact::kLiveness);
  schedule.RequireCurrent(schedule.Revision());
  Check(!schedule.Finish()); // No proposal: neither revision nor cleanup changes.
  Check(schedule.DemandCleanupNeeded());cleanup(schedule);
  Check(!schedule.DemandCleanupNeeded());
  schedule.Start(RecoveryPass::kAliases);Check(!schedule.Finish());
  Check(!schedule.DemandCleanupNeeded());
  Check(rejects([&]{schedule.Start(RecoveryPass::kLoopInitializers);}));
  Check(rejects([&]{schedule.Start(RecoveryPass::kLoopDeclarations);}));
  Check(rejects([&]{schedule.Start(RecoveryPass::kBindingValues);}));
  schedule.EnterStorage();
  Check(rejects([&]{schedule.EnterReadValues();}));
  Check(rejects([&]{schedule.Start(RecoveryPass::kConstants);}));Check(rejects([&]{schedule.Start(RecoveryPass::kBindingValues);}));
  // Snapshot motion preserves the demand checkpoint only when one exists.
  schedule.Start(RecoveryPass::kSnapshots);Check(schedule.Commit());Check(schedule.Finish());
  Check(!schedule.DemandCleanupNeeded());
  schedule.Start(RecoveryPass::kStorage);Check(schedule.Commit());Check(schedule.Finish());
  Check(schedule.DemandCleanupNeeded());Check(rejects([&]{schedule.EnterReadValues();}));
  schedule.Start(RecoveryPass::kSnapshots);Check(schedule.Commit());Check(schedule.Finish());
  Check(schedule.DemandCleanupNeeded());
  Check(rejects([&]{schedule.EnterGrammar();}));cleanup(schedule);
  schedule.EnterReadValues();Check(rejects([&]{schedule.EnterGrammar();}));
  for(const auto pass:{RecoveryPass::kAliases,RecoveryPass::kStorage,RecoveryPass::kSnapshots})Check(rejects([&]{schedule.Start(pass);}));
  schedule.Start(RecoveryPass::kBindingValues);schedule.RequireFact(RecoveryFact::kConstants);schedule.RequireFact(RecoveryFact::kLiveness);
  schedule.RequireFact(RecoveryFact::kCopies);
  Check(schedule.Commit());Check(schedule.Finish());Check(rejects([&]{schedule.EnterGrammar();}));cleanup(schedule);
  schedule.EnterGrammar();
  Check(rejects([&]{schedule.Start(RecoveryPass::kAliases);}));
  Check(rejects([&]{schedule.EnterStorage();}));
  schedule.Start(RecoveryPass::kLoopInitializers);
  schedule.RequireFact(RecoveryFact::kFlow);schedule.RequireFact(RecoveryFact::kLoopEntries);
  Check(!schedule.Finish());
  schedule.Start(RecoveryPass::kLoopDeclarations);
  schedule.RequireFact(RecoveryFact::kLoopEntries);
  Check(rejects([&]{schedule.RequireFact(RecoveryFact::kFlow);}));
  Check(!schedule.Finish());
  schedule.Start(RecoveryPass::kDeclarationKinds);schedule.RequireFact(RecoveryFact::kFlow);
  Check(!schedule.Finish());
  for(unsigned count:{200U,201U,400U,800U}) {
    TestRecoverySchedule repeated;cleanup(repeated);
    for(unsigned i=0;i<count;++i) {
      repeated.Start(RecoveryPass::kStoredResults);
      Check(!repeated.Finish());Check(!repeated.DemandCleanupNeeded());
      repeated.Start(RecoveryPass::kInertOperands);Check(repeated.Commit());
      Check(repeated.Finish());Check(repeated.DemandCleanupNeeded());cleanup(repeated);
    }
    Check(repeated.Revision().value==count);
  }
  TestRecoverySchedule unfinished;
  Check(rejects([&]{unfinished.Start(RecoveryPass::kAliases);}));
  Check(rejects([&]{unfinished.Start(RecoveryPass::kBindings);}));
  unfinished.Start(RecoveryPass::kDeadDefinitions);Check(!unfinished.Finish());
  Check(rejects([&]{unfinished.Start(RecoveryPass::kConstants);}));
  Check(rejects([&]{unfinished.EnterStorage();}));
  unfinished.Start(RecoveryPass::kBindings);Check(!unfinished.Finish());
  Check(!unfinished.DemandCleanupNeeded());
  unfinished.Start(RecoveryPass::kAliases);unfinished.RequireFact(RecoveryFact::kFlow);
  Check(unfinished.Commit());Check(unfinished.Finish());Check(unfinished.DemandCleanupNeeded());
  Check(rejects([&]{unfinished.Start(RecoveryPass::kAliases);}));
  Check(rejects([&]{unfinished.EnterStorage();}));cleanup(unfinished);
  unfinished.Start(RecoveryPass::kAliases);Check(!unfinished.Finish());
  Check(!unfinished.DemandCleanupNeeded());
  std::cout<<"pass ownership, dependency and cleanup counterexamples passed\n";
}
void SparseLoopIndexReuse() {
  const StmtId outer{90001}, inner{7}, absent{22};
  const std::array<FlowLoopMember, 2> members{{{inner, outer}, {outer, {}}}};
  SharedLoopIndex cache;
  FlowScopes base, candidate;
  base.loops = BuildLoopFlowIndex(members, &cache);
  candidate.loops = BuildLoopFlowIndex(members, &cache);
  Check(base.loops == candidate.loops && base.loops->Paths().size() == 2);
  Check(!base.LoopRegion(absent));
  base.loop_events = {{inner, inner}, {inner, inner}};
  candidate.loop_events = {{inner, ExitedLoopScope{inner}}, {ExitedLoopScope{inner}, outer}};
  Check(base.LoopTransfer(inner, {0}, {1}) == FlowUnitTransfer::kPreserved);
  Check(candidate.LoopTransfer(inner, {0}, {1}) == FlowUnitTransfer::kEnded);
  Check(candidate.LoopTransfer(outer, {0}, {1}) == FlowUnitTransfer::kPreserved);
  Check(candidate.LoopTransfer(absent, {0}, {1}) == FlowUnitTransfer::kUnmodeled);
  auto changed = members;
  changed[0].parent.reset();
  candidate.loops = BuildLoopFlowIndex(changed, &cache);
  Check(candidate.loops != base.loops && base.loops == cache);
  Check(candidate.LoopPresence(outer, {0}, FlowScopePhase::kBefore) == FlowUnitPresence::kUnmodeled);
  for (auto parent : {absent, inner}) {
    changed[0].parent = parent;
    bool rejected = false;
    try { (void)BuildLoopFlowIndex(changed, &cache); }
    catch (TreeStructureError error) { rejected = error == TreeStructureError::kScope; }
    Check(rejected && cache == base.loops);
  }
  Check(BuildLoopFlowIndex(members, &cache) == base.loops);
  SharedLoopIndex single;
  const auto root = std::span<const FlowLoopMember>(members).last(1);
  const auto one = BuildLoopFlowIndex(root, &single);
  Check(one == BuildLoopFlowIndex(root, &single) && one->Paths().size() == 1);
  Check(one->Region(outer) && !one->Region(inner));
  Check(!BuildLoopFlowIndex({}, &single) && single == one);
  cache.reset();
  Check(base.LoopTransfer(outer, {0}, {1}) == FlowUnitTransfer::kPreserved);
}
void ScopeIndexOracle() {
  SparseLoopIndexReuse();
  unsigned cases=0;
  constexpr unsigned count=4,choices=count+1;
  for(unsigned encoded=0;encoded<choices*choices*choices*choices;++encoded) {
    FunctionTree tree{};tree.scopes.resize(count);std::array<std::optional<unsigned>,count> parents{};
    auto code=encoded;
    for(unsigned i=0;i<count;++i){const auto parent=code%choices;code/=choices;if(parent<count){parents[i]=parent;tree.scopes[i].parent=ScopeId{parent};}}
    bool cycle=false;
    for(unsigned i=0;i<count;++i) {
      std::array<bool,count> seen{};std::optional<unsigned> node=i;
      while(node){if(seen[*node]){cycle=true;break;}seen[*node]=true;node=parents[*node];}
    }
    if(cycle) {
      bool rejected=false;try{(void)BuildLexicalFlowIndex(tree);}catch(TreeStructureError error){rejected=error==TreeStructureError::kScope;}
      Check(rejected);
      std::array<FlowLoopMember,count> native;
      for(unsigned i=0;i<count;++i)native[i]=FlowLoopMember{StmtId{i},parents[i]?std::optional{StmtId{*parents[i]}}:std::nullopt};
      rejected=false;
      try{(void)BuildLoopFlowIndex(native);}catch(TreeStructureError error){rejected=error==TreeStructureError::kScope;}
      Check(rejected);continue;
    }
    FlowScopes index(BuildLexicalFlowIndex(tree));index.events.resize(1);
    for(unsigned unit=0;unit<count;++unit)for(unsigned active=0;active<count;++active) {
      bool contains=false;std::optional<unsigned> node=active;
      while(node){contains|=*node==unit;node=parents[*node];}
      index.events[0]={ScopeId{active},ScopeId{active}};
      Check(index.Presence({unit},{0},FlowScopePhase::kBefore)==(contains?FlowUnitPresence::kActive:FlowUnitPresence::kInactive));
      Check(index.Transfer({unit},{0},{0})==(contains?FlowUnitTransfer::kPreserved:FlowUnitTransfer::kEnded));
    }
    std::array<FlowLoopMember,count> native;
    for(unsigned i=0;i<count;++i)native[i]=FlowLoopMember{StmtId{i},parents[i]?std::optional{StmtId{*parents[i]}}:std::nullopt};
    FlowScopes native_index;
    native_index.loops = BuildLoopFlowIndex(native);native_index.loop_events.resize(2);
    for(unsigned unit=0;unit<count;++unit)for(unsigned active=0;active<count;++active) {
      bool contains=false;std::optional<unsigned> node=active;
      while(node){contains|=*node==unit;node=parents[*node];}
      native_index.loop_events[0]={StmtId{active},StmtId{active}};
      Check(native_index.LoopPresence({unit},{0},FlowScopePhase::kBefore)==(contains?FlowUnitPresence::kActive:FlowUnitPresence::kUnmodeled));
      Check(native_index.LoopTransfer({unit},{0},{0})==(contains?FlowUnitTransfer::kPreserved:FlowUnitTransfer::kUnmodeled));
      native_index.loop_events[1]={UnmodeledScope{},UnmodeledScope{}};
      Check(native_index.LoopTransfer({unit},{0},{1})==FlowUnitTransfer::kUnmodeled);
      native_index.loop_events[1]={IncomingScope{},IncomingScope{}};
      Check(native_index.LoopTransfer({unit},{0},{1})==FlowUnitTransfer::kEnded);
    }
    ++cases;
  }
  Check(cases==125);std::cout<<"independent scope forests "<<cases<<'\n';
  std::uint64_t previous=0;
  for(unsigned size:{200U,201U,400U,800U})for(bool reverse:{false,true}) {
    FunctionTree tree{};tree.scopes.resize(size);const auto id=[&](unsigned i){return reverse?size-1-i:i;};
    for(unsigned i=1;i<size;++i)tree.scopes[id(i)].parent=ScopeId{id(i-1)};
    FlowScopes index(BuildLexicalFlowIndex(tree));index.events={{{ScopeId{id(size-1)}},{ScopeId{id(size-1)}}}};
    for(unsigned i=0;i<size;++i)Check(index.Presence({id(i)},{0},FlowScopePhase::kBefore)==FlowUnitPresence::kActive);
    Check(BuildLexicalFlowIndex(tree)->regions.size()==size);
  }
}
void UnknownScopeTransfer() {
  for(bool unknown:{false,true}) {
    FunctionTree tree{};tree.scopes={{ScopeKind::kBlock,{}}};
    RecoveryFlow flow{};
    auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
    scopes.events.resize(3);
    scopes.events[0]={ScopeId{0},ScopeId{0}};scopes.events[2]={ScopeId{0},ScopeId{0}};
    scopes.events[1]=unknown?FlowScopeEvent{UnmodeledScope{},UnmodeledScope{}}:FlowScopeEvent{IncomingScope{},IncomingScope{}};
    flow.events.resize(3);
    flow.bindings={{BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate},{BindingKind::kParameter}};
    flow.bindings[0].lifetime=ScopeBindingLifetime{{0},{0},{2}};flow.bindings[1].stable_entry=true;
    flow.events[0].definition=FlowDefinitionId{0};flow.definitions={{{0},{0},FlowDefinitionKind::kAssignment,SymbolId{1}}};
    flow.events[2].read=SymbolId{0};flow.references={{{2},{0},FlowReferenceKind::kRead,ExprId{0}}};Link(flow,0,1);Link(flow,1,2);
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    Check(bool(live.live_definitions[0])==unknown);Check(!live.unavailable.empty());
    Check(bool(std::get<FlowDemand>(AnalyzeFlowDemand(flow)).definitions[0])==unknown);
    const auto definitions=std::get<FlowDefinitions>(AnalyzeFlowDefinitions(flow,live));
    Check(!definitions.reads.empty()==unknown);
    Check(!std::get<FlowReadCoverage>(AnalyzeFlowReadCoverage(flow,live)).definitions[0]);
    const std::array<FlowValueEquation,1> equations{FlowBindingValue{{0}}};const std::array<std::uint8_t,1> completed{1};
    const FlowValueEquations values{equations,{},{},completed};
    Check(std::get<FlowCopies>(AnalyzeFlowCopies(flow,live,values)).reads.empty());
    const std::array<TreeLiteral,1> primitives{BooleanLiteral{true}};
    const std::array<FlowDefinitionValue,1> written{FlowPrimitiveValue{BooleanLiteral{true},PrimitiveId{0}}};
    const auto constants=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,written,values,primitives,{}));
    Check(!constants.values[0]&&constants.reads.empty());
  }
  FlowInitializations retained;
  {
    FunctionTree tree{};tree.scopes={{ScopeKind::kBlock,{}}};
    RecoveryFlow flow{};
    auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
    scopes.events={{IncomingScope{},ScopeId{0}},{ScopeId{0},ScopeId{0}},{ScopeId{0},ScopeId{0}}};
    flow.events.resize(3);flow.bindings={{BindingKind::kLocal}};
    flow.bindings[0].lifetime=ScopeBindingLifetime{{0},{0},{2}};flow.bindings[0].declaration=StmtId{0};
    flow.events[0].kind=FlowEventKind::kEnterScope;flow.events[0].scope=ScopeId{0};flow.events[1].definition=FlowDefinitionId{0};
    flow.definitions={{{1},{0},FlowDefinitionKind::kUndefined,{},{},StmtId{0}}};Link(flow,0,1);Link(flow,1,2);
    const std::array<LiveBinding,1> queries{{{{2},{0}}}};
    retained=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow,queries));
  }
  Check(retained.Completed({0},{2}));
}
// Compare the batched subtree sweep with direct strict-dominance checks.
// The fourth binding reuses a unit with a different declaration interval.
void InitializationCommonEnd() {
  FunctionTree tree{};
  tree.scopes = {{ScopeKind::kBlock, {}}, {ScopeKind::kBlock, ScopeId{0}}};
  for (bool reverse : {false, true}) {
    const auto point = [reverse](unsigned i) { return FlowPoint{reverse ? 7U - i : i}; };
    RecoveryFlow flow;
    flow.events.resize(8);
    flow.entry = point(0);
    for (unsigned i = 0; i < 7; ++i) Link(flow, point(i).value, point(i + 1).value);
    Link(flow, point(4).value, point(5).value);
    flow.edges.back().completion = FlowCompletion::kThrow;
    auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
    scopes.events.resize(8, {ScopeId{1}, ScopeId{1}});
    const auto reset = [&](unsigned at, unsigned unit) {
      auto& event = flow.events[point(at).value];
      event.kind = FlowEventKind::kEnterScope;
      event.scope = ScopeId{unit};
    };
    reset(2, 0);
    reset(5, 0);
    reset(3, 1);
    const auto order = std::get<FlowDominance>(AnalyzeFlowDominance(flow));
    std::vector<std::optional<FlowPoint>> anchors;
    for (unsigned unit : {0U, 1U}) {
      for (unsigned at : {1U, 3U, 4U, 5U, 6U}) {
        auto& binding = flow.bindings.emplace_back();
        binding.kind = BindingKind::kLocal;
        binding.lifetime = ScopeBindingLifetime{ScopeId{unit}, point(0), point(7)};
        anchors.push_back(point(at));
        Check(order.Tree().nodes[point(at).value].end == order.Tree().nodes[flow.entry.value].end);
      }
      const auto proof = std::get<FlowInitializationCertificates>(
          FindFlowInitializationCertificates(flow, order, anchors, InitializationCensus::kReachableIncoming));
      Check(proof.incoming.size() == flow.events.size() && !proof.incoming[point(5).value].Only());
      for (std::size_t i = 0; i < anchors.size(); ++i) {
        // A reset at the declaration precedes that declaration's gen.
        const auto last = point(i < 5 ? 5 : 3);
        const auto revoked = *anchors[i] != last && order.Dominates(*anchors[i], last);
        Check(static_cast<bool>(proof.clear[i]) == !revoked);
      }
    }
  }
}
void SparseInitializationUnits() {
  constexpr unsigned last = 256;
  FunctionTree tree{};
  tree.scopes.resize(last + 1);
  for (unsigned i = 1; i <= last; ++i) tree.scopes[i].parent = ScopeId{i - 1};
  const auto lexical = BuildLexicalFlowIndex(tree);
  for (bool reverse : {false, true}) for (bool fork : {false, true}) {
    const auto point = [reverse](unsigned i) { return FlowPoint{reverse ? 5U - i : i}; };
    RecoveryFlow flow{};
    flow.entry = point(0);
    flow.events.resize(6);
    const auto link = [&](unsigned a, unsigned b) { Link(flow, point(a).value, point(b).value); };
    link(0, 1);
    link(1, 2);
    link(2, 3);
    link(fork ? 1 : 3, 4);
    link(4, 5);
    link(4, 5);
    flow.edges.back().completion = FlowCompletion::kThrow;
    auto& scopes = flow.scopes.emplace(lexical);
    const auto order = std::get<FlowDominance>(AnalyzeFlowDominance(flow));
    // Non-monotone unit order, repeated units and distinct subtree ends.
    constexpr std::array<unsigned, 7> units{last, 128, 0, 128, last, 0, 127};
    constexpr std::array<unsigned, 7> sites{1, 3, 1, 2, 4, 5, 1};
    std::vector<std::optional<FlowPoint>> anchors;
    for (std::size_t i = 0; i < units.size(); ++i) {
      auto& binding = flow.bindings.emplace_back();
      binding.kind = BindingKind::kLocal;
      binding.lifetime = ScopeBindingLifetime{ScopeId{units[i]}, point(0), point(5)};
      anchors.push_back(point(sites[i]));
    }
    for (unsigned mode = 0; mode < 5; ++mode) {
      scopes.events.assign(6, {ScopeId{last}, ScopeId{last}});
      // Project to zero, one or many relevant intervals. Mode 3 resets
      // all units. Mode 4 resets 128 and 256 at one event, adjacent only
      // after projection. The incoming edges leave 256 before re-entry.
      const std::array<unsigned, 4> resets{
          mode >= 2 ? 0U : 1U, mode ? 128U : 2U, mode >= 2 ? 127U : 3U,
          mode == 4 ? 128U : (mode >= 2 ? last : 4U)};
      for (unsigned i = 0; i < resets.size(); ++i) {
        auto& event = flow.events[point(i + 2).value];
        event.kind = FlowEventKind::kEnterScope;
        event.scope = ScopeId{resets[i]};
      }
      if (mode == 3) scopes.events[point(5).value].after = CompletionOnlyScope{};
      if (mode == 4) scopes.events[point(5).value].before = ScopeId{last - 1};
      const auto proof = std::get<FlowInitializationCertificates>(
          FindFlowInitializationCertificates(flow, order, anchors, InitializationCensus::kReachableIncoming));
      Check(proof.incoming.size() == 6 && !proof.incoming[point(5).value].Only());
      for (std::size_t i = 0; i < units.size(); ++i) {
        bool clear = true;
        for (unsigned j = 0; j < resets.size(); ++j) {
          const bool context_reset = j == 3 && (mode == 3 || (mode == 4 && units[i] == last));
          if (resets[j] != units[i] && !context_reset) continue;
          const auto at = point(j + 2);
          if (at != *anchors[i] && order.Dominates(*anchors[i], at)) clear = false;
        }
        Check(static_cast<bool>(proof.clear[i]) == clear);
      }
    }
  }
}
void InitializationResetIntervals() {
  FunctionTree tree{};
  tree.scopes = {{ScopeKind::kBlock, {}}, {ScopeKind::kBlock, ScopeId{0}},
                 {ScopeKind::kBlock, ScopeId{1}}};
  for (bool reverse : {false, true}) {
    const auto point = [reverse](unsigned i) { return FlowPoint{reverse ? 6U - i : i}; };
    for (unsigned reset = 0; reset < 7; ++reset) {
      for (bool all : {false, true}) {
        RecoveryFlow flow{};
        flow.entry = point(0);
        flow.events.resize(7);
        const auto link = [&](unsigned from, unsigned to) { Link(flow, point(from).value, point(to).value); };
        link(0, 1);
        link(1, 2);
        link(2, 3);
        link(1, 4);
        flow.edges.back().completion = FlowCompletion::kThrow;
        link(4, 5);
        auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
        scopes.events.resize(7, {ScopeId{2}, ScopeId{2}});
        // A completion-only transition at a leaf resets all three units.
        if (all) scopes.events[point(3).value].after = CompletionOnlyScope{};
        const auto unit = reset % 3;
        auto& event = flow.events[point(reset).value];
        event.kind = FlowEventKind::kEnterScope;
        event.scope = ScopeId{unit};
        const auto order = std::get<FlowDominance>(AnalyzeFlowDominance(flow));
        std::vector<std::optional<FlowPoint>> anchors;
        const std::array<unsigned, 4> declarations{1, 2, 4, 3};
        for (unsigned i = 0; i < declarations.size(); ++i) {
          flow.bindings.resize(i + 1);
          auto& binding = flow.bindings.back();
          binding.kind = BindingKind::kLocal;
          binding.lifetime = ScopeBindingLifetime{ScopeId{i % 3}, point(0), point(5)};
          anchors.push_back(point(declarations[i]));
          const auto cuts = std::get<FlowInitializationCertificates>(
              FindFlowInitializationCertificates(flow, order, anchors));
          for (unsigned j = 0; j <= i; ++j) {
            const auto inside = [&](unsigned at) {
              return at != 6 && at != declarations[j] && order.Dominates(*anchors[j], point(at));
            };
            const bool killed = (j % 3 == unit && inside(reset)) || (all && inside(3));
            Check(static_cast<bool>(cuts.clear[j]) == !killed);
          }
        }
      }
    }
  }
}
void InitializationUnitCapability() {
  // Completion must not depend on whether the declaration and read happen
  // to contract into one analysis block. Missing unit facts cannot be filled
  // in from that layout; a known current unit still needs successful init.
  unsigned cases=0;
  for(bool loop:{false,true})for(bool caught:{false,true})
  for(bool reverse:{false,true})for(bool split:{false,true})for(bool bypass:{false,true})for(unsigned form=0;form<5;++form) {
    RecoveryFlow flow{};flow.events.resize(5);flow.bindings.resize(1);
    const auto point=[&](unsigned i){return FlowPoint{reverse?4-i:i};};flow.entry=point(0);
    FunctionTree tree{};tree.scopes={{ScopeKind::kBlock,{}}};
    auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
    scopes.events.resize(5,{ScopeId{0},ScopeId{0}});
    const std::array<FlowLoopMember, 1> loops{{{StmtId{0}, {}}}};
    scopes.loops = BuildLoopFlowIndex(loops);
    scopes.loop_events.resize(5,{StmtId{0},StmtId{0}});
    auto& binding=flow.bindings[0];binding.kind=caught?BindingKind::kCatchParameter:BindingKind::kLocal;
    binding.declaration=StmtId{0};
    if(loop)binding.lifetime=LoopBindingLifetime{StmtId{0}};
    else binding.lifetime=ScopeBindingLifetime{{0},point(0),point(4)};
    flow.events[point(1).value].definition=FlowDefinitionId{0};
    flow.definitions={{point(1),{0},caught?FlowDefinitionKind::kCatch:FlowDefinitionKind::kUndefined,{},{},StmtId{0}}};
    flow.events[point(4).value].read=SymbolId{0};
    Link(flow,point(0).value,point(1).value);Link(flow,point(1).value,point(2).value);
    Link(flow,point(2).value,point(4).value);
    if(split){Link(flow,point(1).value,point(3).value);Link(flow,point(3).value,point(4).value);}
    if(bypass) {
      Link(flow,point(0).value,point(4).value);
      flow.edges.back().completion=FlowCompletion::kThrow;
    }
    if(form==1)flow.scopes.reset();
    if(form==2){if(loop)scopes.loop_events.clear();else scopes.events.clear();}
    if(form==3) {
      if(loop)scopes.loops.reset();
      else {
        auto missing=std::make_shared<LexicalFlowIndex>();
        missing->paths=scopes.lexical->paths;
        scopes.lexical=std::move(missing);
      }
    }
    if(form==4){if(loop)scopes.loop_events[point(4).value]={UnmodeledScope{},UnmodeledScope{}};
      else scopes.events[point(4).value]={UnmodeledScope{},UnmodeledScope{}};}
    const std::array<LiveBinding,1> queries{{{point(4),{0}}}};
    const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow,queries));
    Check(initialized.Completed({0},point(4))==(form==0&&!bypass));
    const std::array<std::optional<FlowPoint>,1> anchor{point(1)};
    const auto certificate=std::get<FlowInitializationCertificates>(FindFlowInitializationCertificates(flow,initialized.order,anchor));
    if(form>=1&&form<=3)Check(!certificate.clear[0]);
    Check(certificate.incoming.empty());
    if (form == 0) {
      // The disconnected predecessor must not compete with a reachable one.
      // Two parallel completions from the same source still count twice.
      if (!split) Link(flow, point(3).value, point(2).value);
      Link(flow, point(1).value, point(4).value);
      Link(flow, point(1).value, point(4).value);
      flow.edges.back().completion = FlowCompletion::kThrow;
      const auto order = std::get<FlowDominance>(AnalyzeFlowDominance(flow));
      const auto plain = std::get<FlowInitializationCertificates>(
          FindFlowInitializationCertificates(flow, order, anchor));
      const auto shared = std::get<FlowInitializationCertificates>(
          FindFlowInitializationCertificates(flow, order, anchor, InitializationCensus::kReachableIncoming));
      Check(plain.clear == shared.clear && shared.incoming.size() == flow.events.size());
      for (std::size_t node = 0; node < flow.events.size(); ++node) {
        std::vector<std::uint32_t> expected;
        for (std::uint32_t i = 0; i < flow.edges.size(); ++i) {
          const auto& edge = flow.edges[i];
          if (edge.active && edge.to.value == node && order.Tree().nodes[edge.from.value].begin)
            expected.push_back(i);
        }
        const auto only = shared.incoming[node].Only();
        Check(expected.size() == 1 ? only && *only == expected[0] : !only);
      }
    }
    ++cases;
  }
  std::cout<<"initialization unit capability cases "<<cases<<'\n';
}
void DemandWithoutUnits() {
  RecoveryFlow flow{};flow.events.resize(2);
  flow.events[0].definition=FlowDefinitionId{0};flow.events[1].read=SymbolId{0};
  flow.definitions={{{0},{0},FlowDefinitionKind::kAssignment}};Link(flow,0,1);
  // A completion/value-only input supports demand without a lexical unit
  // certificate. Missing optional lifetime metadata must not crash the query.
  const auto demand=std::get<FlowDemand>(AnalyzeFlowDemand(flow));Check(demand.definitions[0]);
}
void ScopeExitTrial(bool exceptional,bool reverse=false) {
  FunctionTree tree{};tree.callable=CallableKind::kFunction;tree.strictness=Strictness::kStrict;
  tree.parameter_scope={0};tree.body_scope={1};tree.body={0};tree.origins={OriginalSite{{0},{0}}};
  tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}},
      {ScopeKind::kBlock,ScopeId{1}},{ScopeKind::kCatch,ScopeId{1}}};
  tree.names={u"local",u"saved",u"error"};
  tree.symbols={{{2},{0},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kMetadata,{}},
      {{1},{1},BindingKind::kCompilerTemporary,DeclarationKind::kLet,NameEvidence::kSynthesized,TemporaryReason::kMultipleUses},
      {{3},{2},BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,NameEvidence::kMetadata,{}}};
  tree.expressions={{TreeLiteral{IntegerLiteral{7}},{0}},{SymbolExpr{{0}},{0}},
      {AssignmentExpr{SymbolTarget{{1}},{1}},{0}},{SymbolExpr{{1}},{0}},
      {TreeLiteral{NullLiteral{}},{0}}};
  tree.statements={{BlockStmt{{1},0,3},{0}},{DeclarationStmt{{1},{}},{0}},
      {LoopStmt{{3},{}},{0}},{BlockStmt{{2},3,3},{0}},
      {DeclarationStmt{{0},ExprId{0}},{0}},{ExpressionStmt{{2}},{0}},
      {ReturnStmt{ExprId{3}},{0}},{BreakStmt{{2},{}},{0}}};
  tree.children={{1},{2},{6},{4},{5},{7}};
  if(exceptional) {
    tree.statements[2].statement=TryStmt{{3},CatchClause{{2},{8}},{}};
    tree.statements[7].statement=ThrowStmt{{4}};tree.statements.push_back({BlockStmt{{3},6,0},{0}});
  } else {
    // No unused catch declaration in the ordinary loop fixture.
    tree.symbols.pop_back();tree.names.pop_back();tree.scopes.pop_back();tree.expressions.pop_back();
  }
  if(reverse) {
    const auto id=[&](ScopeId scope){return ScopeId{static_cast<unsigned>(tree.scopes.size()-1-scope.value)};};
    tree.parameter_scope=id(tree.parameter_scope);tree.body_scope=id(tree.body_scope);
    for(auto& scope:tree.scopes)if(scope.parent)scope.parent=id(*scope.parent);
    std::reverse(tree.scopes.begin(),tree.scopes.end());for(auto& symbol:tree.symbols)symbol.scope=id(symbol.scope);
    for(auto& statement:tree.statements)if(auto* block=std::get_if<BlockStmt>(&statement.statement))block->scope=id(block->scope);
  }
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  std::vector<std::optional<SymbolId>> aliases(tree.symbols.size()),storage(tree.symbols.size());
  std::vector<std::optional<PrimitiveId>> literals(tree.symbols.size());
  std::vector<std::optional<ExprId>> replacements(tree.expressions.size());
  std::vector<std::uint8_t> omitted(tree.statements.size()),stores(tree.expressions.size(),1);
  std::vector<ExpressionEvaluation> evaluations(tree.expressions.size(),ExpressionEvaluation::kRequired);
  // An adverse storage candidate, not a valid published lexical/cell plan.
  // Original syntax is legal; the shared trial must not borrow a departed unit.
  storage[1]=SymbolId{0};LegacyFlowProjection projection{aliases,literals,replacements,omitted,evaluations,stores};projection.storage=storage;
  const auto flow=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,projection));
  const auto point=flow.expressions[3];
  const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow));
  Check(!initialized.Completed({0},point));
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
  const auto definitions=std::get<FlowDefinitions>(AnalyzeFlowDefinitions(flow,live));
  Check(std::none_of(definitions.reads.begin(),definitions.reads.end(),[&](const auto& read){return read.point==point;}));
}
void ProjectedLifetime(bool projected,bool known=false,bool reverse=false) {
  FunctionTree tree{};tree.callable=CallableKind::kFunction;
  tree.parameter_scope={0};tree.body_scope={1};tree.body={0};
  tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}},
      {ScopeKind::kBlock,ScopeId{1}}};tree.origins={OriginalSite{{0},{0}}};tree.names={u"value"};
  tree.symbols={{{1},{0},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kMetadata,{}}};
  tree.expressions={{IntegerLiteral{7},{0}},
      {AssignmentExpr{SymbolTarget{{0}},ExprId{0}},{0}},
      {SymbolExpr{{0}},{0}},{SymbolExpr{{0}},{0}}};
  tree.statements={{BlockStmt{{1},0,3},{0}},{DeclarationStmt{{0},{}},{0}},
      {BlockStmt{{2},3,2},{0}},{ExpressionStmt{{1}},{0}},
      {ExpressionStmt{{2}},{0}},{ReturnStmt{ExprId{3}},{0}}};
  tree.children={{1},{2},{5},{3},{4}};
  if(reverse) {
    const auto id=[](ScopeId scope){return ScopeId{2-scope.value};};
    tree.parameter_scope=id(tree.parameter_scope);tree.body_scope=id(tree.body_scope);
    for(auto& scope:tree.scopes)if(scope.parent)scope.parent=id(*scope.parent);
    std::reverse(tree.scopes.begin(),tree.scopes.end());for(auto& symbol:tree.symbols)symbol.scope=id(symbol.scope);
    for(auto& statement:tree.statements)if(auto* block=std::get_if<BlockStmt>(&statement.statement))block->scope=id(block->scope);
  }
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  std::vector<std::optional<SymbolId>> aliases(1);std::vector<std::optional<PrimitiveId>> literals(1);
  std::vector<std::optional<ExprId>> replacements(4);std::vector<std::uint8_t> omitted(6),stores(4,1);
  std::vector<ExpressionEvaluation> evaluations(4,ExpressionEvaluation::kRequired);
  std::vector<std::optional<BindingInitializer>> initializers(6);
  std::vector<SourceRegion> regions(6);regions[0]={{0},{2}};regions[2]={{1},{2}};
  std::vector<std::optional<SourcePosition>> occurrences(6);
  occurrences[0]=SourcePosition{0};occurrences[1]=SourcePosition{0};occurrences[2]=SourcePosition{1};
  occurrences[3]=SourcePosition{1};occurrences[4]=SourcePosition{1};occurrences[5]=SourcePosition{0};
  std::vector<SourceBindingScope> bindings(1,OriginalBindingScope{SourceRegionId{0}});
  if(projected){omitted[1]=1;initializers[3]=BindingInitializer{{0},{1},DeclarationKind::kLet};bindings[0]=ProjectedBindingScope{{2}};}
  LegacyFlowProjection projection{aliases,literals,replacements,omitted,evaluations,stores};
  std::vector<SourceAllocation> allocations(6);allocations[2]=reverse?ScopeId{0}:ScopeId{2};
  if(reverse) {
    std::reverse(regions.begin(),regions.end());std::reverse(allocations.begin(),allocations.end());
    bindings[0]=projected?SourceBindingScope{ProjectedBindingScope{{3}}}:SourceBindingScope{OriginalBindingScope{SourceRegionId{5}}};
  }
  projection.initializers=initializers;projection.source_scopes={regions,occurrences,bindings};
  if(known)projection.source_scopes.allocations=allocations;
  const auto flow=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,projection));
  const std::array<LiveBinding,2> queries{{{flow.expressions[3],{0}},{flow.expressions[2],{0}}}};
  const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow,queries));
  // Missing current allocation correspondence is not the original outer unit.
  // The original valid program permits the outside read; the narrowed candidate
  // does not, even though its initializer dominates that read.
  Check(initialized.Completed({0},flow.expressions[3])==!projected);
  Check(initialized.Completed({0},flow.expressions[2])==(!projected||known));
  const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
  const auto definitions=std::get<FlowDefinitions>(AnalyzeFlowDefinitions(flow,live));
  const auto reaches=[&](ExprId expression) {
    const auto found=std::find_if(flow.references.begin(),flow.references.end(),[&](const auto& reference){return reference.kind==FlowReferenceKind::kRead&&reference.site==FlowReferenceSite{expression};});
    Check(found!=flow.references.end());
    return std::any_of(definitions.reads.begin(),definitions.reads.end(),[&](const auto& read){return read.point==found->point;});
  };
  Check(reaches({2}));Check(reaches({3})==(!projected||!known));
  if(projected&&known) {
    const auto coverage=std::get<FlowReadCoverage>(AnalyzeFlowReadCoverage(flow,live));
    Check(std::none_of(coverage.definitions.begin(),coverage.definitions.end(),[](auto covered){return covered!=0;}));
    // Explicit boundary maps are validated, never cast from region IDs.
    allocations[reverse?3:2]=ScopeId{static_cast<unsigned>(tree.scopes.size())};
    Check(std::get<TreeStructureError>(BuildRecoveryFlow(tree,projection))==TreeStructureError::kOwnership);
  }
}
void BindingActivationOracle() {
  std::uint64_t cases=0;
  for(unsigned extra=0;extra<512;++extra)for(bool reverse:{false,true})for(unsigned incoming:{0U,1U})
    for(auto boundary:{FlowEventKind::kEnterScope,FlowEventKind::kLeaveScope}) {
      const auto mask=extra|(1U<<1)|(1U<<3)|(1U<<5);
      const auto at=[&](unsigned i){return reverse?2-i:i;};
      RecoveryFlow flow{};flow.events.resize(3);flow.entry={at(incoming)};
      flow.bindings={{BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate},
          {BindingKind::kParameter}};
      FunctionTree tree{};tree.scopes={{ScopeKind::kBlock,{}}};
      auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
      scopes.events.resize(3,{ScopeId{0},ScopeId{0}});
      flow.bindings[0].lifetime=ScopeBindingLifetime{{0},{at(0)},{at(0)}};
      flow.bindings[1].stable_entry=true;
      flow.events[at(0)].kind=boundary;flow.events[at(0)].scope=ScopeId{0};
      flow.events[at(1)].definition=FlowDefinitionId{0};
      flow.definitions={{{at(1)},{0},FlowDefinitionKind::kAssignment,SymbolId{1}}};
      flow.events[at(2)].read=SymbolId{0};
      flow.references={{{at(2)},{0},FlowReferenceKind::kRead,ExprId{0}}};
      for(unsigned i=0;i<9;++i)if(mask&(1U<<i))Link(flow,at(i/3),at(i%3));
      // Independent finite execution states: an allocation/departure discards
      // the previous unit; a successful write supplies the current value.
      // No production liveness, reset query or lattice in this oracle.
      std::array<std::array<bool,2>,3> seen{};seen[incoming][0]=true;
      std::vector<std::pair<unsigned,unsigned>> pending{{incoming,0}};
      while(!pending.empty()) {
        const auto [point,input]=pending.back();pending.pop_back();
        const auto output=point==0?0U:point==1?1U:input;
        for(unsigned target=0;target<3;++target)
          if((mask&(1U<<(point*3+target)))&&!seen[target][output]) {
            seen[target][output]=true;pending.push_back({target,output});
          }
      }
      const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
      const auto definitions=std::get<FlowDefinitions>(AnalyzeFlowDefinitions(flow,live));
      Check(bool(live.live_definitions[0])==seen[2][1]);
      const std::vector<ReachingDefinition> expected=seen[2][1]
          ?std::vector<ReachingDefinition>{{{at(2)},{0}}}:std::vector<ReachingDefinition>{};
      Check(definitions.reads==expected);
      const auto coverage=std::get<FlowReadCoverage>(AnalyzeFlowReadCoverage(flow,live));
      Check(bool(coverage.definitions[0])==!seen[2][0]);
      const std::array<FlowValueEquation,1> equations{FlowBindingValue{{0}}};
      const std::array<std::uint8_t,1> completed{1};
      const FlowValueEquations values{equations,{},{},completed};
      const auto copies=std::get<FlowCopies>(AnalyzeFlowCopies(flow,live,values));
      const bool known=seen[2][1]&&!seen[2][0];
      Check(!copies.reads.empty()==known);
      if(known)Check(copies.reads[0].source==SymbolId{1});
      const std::array<TreeLiteral,1> primitives{BooleanLiteral{true}};
      const std::array<FlowDefinitionValue,1> written{FlowPrimitiveValue{BooleanLiteral{true},PrimitiveId{0}}};
      const auto constants=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,written,values,primitives,{}));
      Check((constants.values[0].has_value()||!constants.reads.empty())==known);
      if(!constants.reads.empty())Check(constants.reads[0].primitive==PrimitiveId{0});
      if(constants.values[0])Check(constants.values[0]->literal==PrimitiveId{0});
      if(extra==1&&!reverse&&boundary==FlowEventKind::kEnterScope) {
      }
      ++cases;
    }
  // Adverse proposal: a previously supplied value is followed by a fresh
  // activation/departure and a read with no successful new definition.
  for(auto boundary:{FlowEventKind::kEnterScope,FlowEventKind::kLeaveScope}) {
    RecoveryFlow flow{};flow.events.resize(3);flow.bindings={{BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate}};
    FunctionTree tree{};tree.scopes={{ScopeKind::kBlock,{}}};
    auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
    scopes.events.resize(3,{ScopeId{0},ScopeId{0}});
    flow.bindings[0].lifetime=ScopeBindingLifetime{{0},{1},{1}};
    flow.events[0].definition=FlowDefinitionId{0};flow.definitions={{{0},{0},FlowDefinitionKind::kAssignment}};
    flow.events[1].kind=boundary;flow.events[1].scope=ScopeId{0};flow.events[2].read=SymbolId{0};
    flow.references={{{2},{0},FlowReferenceKind::kRead,ExprId{0}}};Link(flow,0,1);Link(flow,1,2);
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    Check(!live.live_definitions[0]);
    Check(std::get<FlowDemand>(AnalyzeFlowDemand(flow)).definitions[0]==0);
    Check(std::get<FlowDefinitions>(AnalyzeFlowDefinitions(flow,live)).reads.empty());
    Check(!std::get<FlowReadCoverage>(AnalyzeFlowReadCoverage(flow,live)).definitions[0]);
    const std::array<FlowValueEquation,1> equations{FlowBindingValue{{0}}};
    const std::array<std::uint8_t,1> completed{1};const FlowValueEquations values{equations,{},{},completed};
    const std::array<TreeLiteral,1> primitives{BooleanLiteral{true}};
    const std::array<FlowDefinitionValue,1> written{FlowPrimitiveValue{BooleanLiteral{true},PrimitiveId{0}}};
    const auto constants=std::get<FlowConstants>(AnalyzeFlowConstants(flow,live,written,values,primitives,{}));
    Check(!constants.values[0]&&constants.reads.empty());
  }
  for(bool before:{false,true}) {
    RecoveryFlow flow{};flow.events.resize(4);flow.bindings={{BindingKind::kLocal}};
    flow.bindings[0].declaration=StmtId{0};
    FunctionTree tree{};tree.scopes={{ScopeKind::kBlock,{}}};
    auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
    scopes.events.resize(4,{ScopeId{0},ScopeId{0}});
    flow.bindings[0].lifetime=ScopeBindingLifetime{{0},{before?2U:1U},{3}};
    flow.events[before?2:1].kind=FlowEventKind::kEnterScope;flow.events[before?2:1].scope=ScopeId{0};
    flow.events[before?1:2].definition=FlowDefinitionId{0};
    flow.definitions={{{before?1U:2U},{0},FlowDefinitionKind::kUndefined,{},{},StmtId{0}}};
    Link(flow,0,1);Link(flow,1,2);Link(flow,2,3);
    const std::array<LiveBinding,1> queries{{{{3},{0}}}};
    const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow,queries));
    Check(initialized.Completed({0},{3})==!before);
  }
  std::cout<<"binding activation independent executions "<<cases<<'\n';
}
void BindingActivationScaling() {
  std::uint64_t previous=0;
  for(unsigned count:{200U,201U,400U,800U})for(bool reverse:{false,true}) {
    RecoveryFlow flow{};flow.events.resize(count*4);flow.bindings.resize(count);
    const auto point=[&](unsigned i){return reverse?count*4-1-i:i;};
    flow.entry={point(0)};std::vector<ReachingDefinition> expected;
    FunctionTree tree{};tree.scopes.resize(count,{ScopeKind::kBlock,{}});
    auto& scopes = flow.scopes.emplace(BuildLexicalFlowIndex(tree));
    scopes.events.resize(flow.events.size());
    for(unsigned i=0;i<count;++i) {
      const ScopeId scope{i};const FlowPoint enter{point(i*4)},leave{point(i*4+3)};
      flow.bindings[i].kind=BindingKind::kLocal;flow.bindings[i].declaration=StmtId{i};
      flow.bindings[i].lifetime=ScopeBindingLifetime{scope,enter,leave};
      scopes.events[enter.value]={IncomingScope{},scope};
      scopes.events[point(i*4+1)]={scope,scope};scopes.events[point(i*4+2)]={scope,scope};
      scopes.events[leave.value]={scope,IncomingScope{}};
      flow.events[enter.value].kind=FlowEventKind::kEnterScope;flow.events[enter.value].scope=scope;
      flow.events[leave.value].kind=FlowEventKind::kLeaveScope;flow.events[leave.value].scope=scope;
      flow.events[point(i*4+1)].definition=FlowDefinitionId{i};
      flow.definitions.push_back({{point(i*4+1)},{i},FlowDefinitionKind::kUndefined,{},{},StmtId{i}});
      flow.events[point(i*4+2)].read=SymbolId{i};expected.push_back({{point(i*4+2)},{i}});
    }
    for(unsigned i=1;i<count*4;++i)Link(flow,point(i-1),point(i));
    std::sort(expected.begin(),expected.end());
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    const auto definitions=std::get<FlowDefinitions>(AnalyzeFlowDefinitions(flow,live));
    const auto initializations=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow));
    Check(definitions.reads==expected);
    for(unsigned i=0;i<count;++i)Check(initializations.Completed({i},{point(i*4+2)}));
    if(!reverse) {
      const auto work=flow.events.size()+flow.edges.size();
      if(count>=400)Check(work<previous*3);previous=work;
      std::cout<<"binding activation size "<<count<<" events "<<flow.events.size()<<" edges "<<flow.edges.size()
          <<" facts "<<live.live_in.size()<<" completed "<<initializations.completed.size()<<'\n';
    }
  }
}
void CatchBeforeCleanup() {
  for(bool handler:{false,true})for(bool enclosing:{false,true}) {
    if(enclosing&&!handler)continue;
    FunctionTree tree{};tree.callable=CallableKind::kFunction;tree.strictness=Strictness::kStrict;
    tree.parameter_scope={0};tree.body_scope={1};tree.origins={OriginalSite{{0},{0}}};
    tree.scopes={{ScopeKind::kParameters,{}}};tree.names={u"input",u"error"};
    tree.symbols={{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kMetadata,{}}};tree.parameters={{{0},{},false}};
    const auto block=[&](ScopeId parent,ScopeKind kind=ScopeKind::kBlock){
      const ScopeId scope{static_cast<std::uint32_t>(tree.scopes.size())};tree.scopes.push_back({kind,parent});
      const StmtId id{static_cast<std::uint32_t>(tree.statements.size())};tree.statements.push_back({BlockStmt{scope,0,0},{0}});return id;
    };
    const auto children=[&](StmtId id,std::initializer_list<StmtId> list){auto& b=std::get<BlockStmt>(tree.statements[id.value].statement);b.first_child=tree.children.size();b.child_count=list.size();tree.children.insert(tree.children.end(),list);};
    const auto read=[&](){const ExprId e{static_cast<std::uint32_t>(tree.expressions.size())};tree.expressions.push_back({SymbolExpr{{0}},{0}});const StmtId id{static_cast<std::uint32_t>(tree.statements.size())};tree.statements.push_back({ExpressionStmt{e},{0}});return std::pair{id,e};};
    const auto scope=[&](StmtId id){return std::get<BlockStmt>(tree.statements[id.value].statement).scope;};
    tree.body=block({0},ScopeKind::kFunctionBody);tree.body_scope=scope(tree.body);
    const auto outer=block(tree.body_scope),cleanup=block(tree.body_scope);const auto parent=enclosing?scope(outer):tree.body_scope;
    const auto body=block(parent);const auto inside=read();children(body,{inside.first});
    std::optional<CatchClause> caught;std::optional<std::pair<StmtId,ExprId>> catch_read;
    if(handler){const auto catch_body=block(parent,ScopeKind::kCatch);const SymbolId error{static_cast<std::uint32_t>(tree.symbols.size())};tree.symbols.push_back({scope(catch_body),{1},BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,NameEvidence::kMetadata,{}});catch_read=read();children(catch_body,{catch_read->first});caught=CatchClause{error,catch_body};}
    const auto final_read=read();children(cleanup,{final_read.first});
    const StmtId inner{static_cast<std::uint32_t>(tree.statements.size())};tree.statements.push_back({TryStmt{body,caught,enclosing?std::nullopt:std::optional{cleanup}},{0}});
    if(enclosing){children(outer,{inner});const StmtId wrapper{static_cast<std::uint32_t>(tree.statements.size())};tree.statements.push_back({TryStmt{outer,{},cleanup},{0}});children(tree.body,{wrapper});}
    else {children(outer,{});children(tree.body,{outer,inner});}
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    std::vector<std::optional<SymbolId>> aliases(tree.symbols.size());std::vector<std::optional<PrimitiveId>> literals(tree.symbols.size());
    std::vector<std::optional<ExprId>> replacements(tree.expressions.size());std::vector<std::uint8_t> omitted(tree.statements.size()),stores(tree.expressions.size());
    std::vector<ExpressionEvaluation> evaluations(tree.expressions.size(),ExpressionEvaluation::kRequired);
    const auto built=BuildRecoveryFlow(tree,{aliases,literals,replacements,omitted,evaluations,stores});Check(std::holds_alternative<RecoveryFlow>(built));const auto& flow=std::get<RecoveryFlow>(built);
    const auto exceptions=[&](ExprId e){for(const auto& ref:flow.references)if(ref.site==FlowReferenceSite{e})return *ref.exceptions;std::abort();};
    const auto active=exceptions(inside.second);Check(bool(active.finalizer)==!handler);
    Check(active.thrown==flow.statements[(handler?caught->body:cleanup).value]);
    if(catch_read){const auto port=exceptions(catch_read->second);Check(port.finalizer==flow.statements[cleanup.value]&&port.thrown==flow.statements[cleanup.value]);}
    const auto outside=exceptions(final_read.second);Check(!outside.finalizer&&outside.thrown==flow.terminal);
  }
}
void LoopJumpsThroughCleanup() {
  for (const bool leaves : {false, true}) for (const bool repeats : {false, true}) {
    FunctionTree tree{};
    tree.callable = CallableKind::kFunction;
    tree.strictness = Strictness::kStrict;
    tree.parameter_scope = {0};
    tree.origins = {OriginalSite{{0}, {0}}};
    tree.scopes = {{ScopeKind::kParameters, {}}};
    const auto statement = [&](auto node) {
      const StmtId id{static_cast<std::uint32_t>(tree.statements.size())};
      tree.statements.push_back({node, {0}});
      return id;
    };
    const auto append_block = [&](ScopeId parent, ScopeKind kind = ScopeKind::kBlock) {
      const ScopeId scope{static_cast<std::uint32_t>(tree.scopes.size())};
      tree.scopes.push_back({kind, parent});
      return statement(BlockStmt{scope, 0, 0});
    };
    const auto block = [&](StmtId id) -> BlockStmt& {
      return std::get<BlockStmt>(tree.statements[id.value].statement);
    };
    const auto children = [&](StmtId id, std::initializer_list<StmtId> list) {
      block(id).first_child = tree.children.size();
      block(id).child_count = list.size();
      tree.children.insert(tree.children.end(), list);
    };
    tree.body = append_block({0}, ScopeKind::kFunctionBody);
    tree.body_scope = block(tree.body).scope;
    const auto container = append_block(tree.body_scope);
    const auto body = append_block(block(container).scope);
    const auto cleanup = append_block(leaves ? block(container).scope : tree.body_scope);
    const auto loop = statement(LoopStmt{leaves ? container : body, {}});
    const auto guard = statement(TryStmt{leaves ? body : container, {}, cleanup});
    const auto jump = repeats ? statement(ContinueStmt{loop, {}}) : statement(BreakStmt{loop, {}});
    const auto next = statement(DebuggerStmt{});
    children(body, {jump});
    children(cleanup, {statement(DebuggerStmt{})});
    if (leaves) {
      children(tree.body, {loop, next});
      children(container, {guard});
    } else {
      children(tree.body, {guard});
      children(container, {loop, next});
    }
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    const std::vector<std::uint8_t> omitted(tree.statements.size());
    const auto flow = std::get<RecoveryFlow>(BuildRecoveryFlow(tree, {{}, {}, {}, omitted, {}, {}}));
    const auto source = flow.statements[jump.value];
    const auto target = flow.statements[(repeats ? loop : next).value];
    const auto finalizer = flow.statements[cleanup.value];
    const auto has = [&](FlowPoint to, FlowCompletion completion) {
      for (auto at = flow.events[source.value].outgoing; at; at = flow.edges[*at].outgoing) {
        const auto& edge = flow.edges[*at];
        if (edge.active && edge.to == to && edge.completion == completion) return true;
      }
      return false;
    };
    Check(has(target, FlowCompletion::kJump));
    Check(has(finalizer, FlowCompletion::kConservativeCleanup) == leaves);
  }
}
void CatchActivationOrder() {
  FunctionTree tree{};tree.callable=CallableKind::kFunction;tree.parameter_scope={0};tree.body_scope={1};tree.body={0};
  tree.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}},
      {ScopeKind::kBlock,ScopeId{1}},{ScopeKind::kCatch,ScopeId{1}}};
  tree.origins={OriginalSite{{0},{0}}};tree.names={u"input",u"error",u"local"};
  tree.symbols={{{0},{0},BindingKind::kParameter,DeclarationKind::kParameter,NameEvidence::kMetadata,{}},
      {{3},{1},BindingKind::kCatchParameter,DeclarationKind::kCatchParameter,NameEvidence::kMetadata,{}},
      {{3},{2},BindingKind::kLocal,DeclarationKind::kLet,NameEvidence::kMetadata,{}}};
  tree.parameters={{{0},{},false}};
  tree.expressions={{SymbolExpr{{0}},{0}},{CallExpr{{0},{0,0},CallReference::kValue},{0}},
      {SymbolExpr{{1}},{0}},{SymbolExpr{{2}},{0}}};
  tree.statements={{BlockStmt{{1},0,1},{0}},
      {TryStmt{{2},CatchClause{{1},{3}},{}},{0}},
      {BlockStmt{{2},1,1},{0}},{BlockStmt{{3},2,3},{0}},
      {ExpressionStmt{{1}},{0}},{DeclarationStmt{{2},{}},{0}},
      {ExpressionStmt{{2}},{0}},{ReturnStmt{ExprId{3}},{0}}};
  tree.children={{1},{4},{5},{6},{7}};
  std::vector<std::optional<SymbolId>> aliases(3);std::vector<std::optional<PrimitiveId>> literals(3);
  std::vector<std::optional<ExprId>> replacements(4);std::vector<std::uint8_t> omitted(8),stores(4);
  std::vector<ExpressionEvaluation> evaluations(4,ExpressionEvaluation::kRequired);
  const auto flow=std::get<RecoveryFlow>(BuildRecoveryFlow(tree,{aliases,literals,replacements,omitted,evaluations,stores}));
  std::optional<FlowPoint> entry,catch_definition;
  for(unsigned i=0;i<flow.events.size();++i)if(flow.events[i].kind==FlowEventKind::kEnterScope&&flow.events[i].scope==ScopeId{3})entry=FlowPoint{i};
  for(const auto& definition:flow.definitions)if(definition.kind==FlowDefinitionKind::kCatch)catch_definition=definition.point;
  Check(entry&&catch_definition);
  const auto order=std::get<FlowDominance>(AnalyzeFlowDominance(flow));
  Check(order.Dominates(*entry,*catch_definition));
  const auto initialized=std::get<FlowInitializations>(AnalyzeFlowInitializations(flow));
  for(const auto& reference:flow.references)if(reference.kind==FlowReferenceKind::kRead&&reference.binding!=SymbolId{0})
    Check(initialized.Completed(reference.binding,reference.point));
}
void DefinitionQueries() {
  for (bool reverse : {false,true}) for (unsigned mask=0; mask<512; ++mask) {
    const unsigned edges=mask|6U;  // All nodes reachable; remaining edges vary.
    RecoveryFlow flow{}; flow.events.resize(3);
    flow.bindings={{BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate}};
    const auto point=[&](unsigned i){return FlowPoint{reverse?2-i:i};};
    flow.entry=point(0); flow.terminal=point(2);
    for (unsigned i=0;i<2;++i) {
      flow.events[point(i).value].definition=FlowDefinitionId{i};
      flow.definitions.push_back({point(i),{0},FlowDefinitionKind::kAssignment});
    }
    for(unsigned i=0;i<9;++i) if(edges&(1U<<i)) Link(flow,point(i/3).value,point(i%3).value);
    const std::array<LiveBinding,3> queries{{{point(1),{0}},{point(2),{0}},{point(2),{0}}}};
    // Independent finite execution states: the query observes incoming state;
    // a write becomes visible only on outgoing completion edges.
    std::array<std::array<bool,3>,3> seen{}; seen[0][2]=true;
    std::vector<std::pair<unsigned,unsigned>> pending{{0,2}};
    while(!pending.empty()) {
      const auto [at,state]=pending.back();pending.pop_back();const auto output=at<2?at:state;
      for(unsigned to=0;to<3;++to) if((edges&(1U<<(at*3+to)))&&!seen[to][output]) {
        seen[to][output]=true;pending.push_back({to,output});
      }
    }
    std::vector<ReachingDefinition> expected;
    for(unsigned at=1;at<3;++at)for(unsigned d=0;d<2;++d)if(seen[at][d])expected.push_back({point(at),{d}});
    std::sort(expected.begin(),expected.end());
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow,queries));
    const auto definitions=std::get<FlowDefinitions>(AnalyzeFlowDefinitions(flow,live,queries));
    Check(definitions.reads==expected);
    FlowDefinitionQueries lazy(flow, live, queries);
    for (auto query : queries) {
      const auto matches = std::ranges::equal_range(expected, query.point, {}, &ReachingDefinition::point);
      Check(std::ranges::equal(lazy.At(query), matches));
    }
    const FlowDefinitionIndex batches(flow);
    const auto indexed = std::get<FlowDefinitions>(AnalyzeFlowDefinitions(flow,live,batches,queries));
    Check(indexed.reads == expected);
    const auto plain=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow));
    Check(std::get<FlowDefinitions>(AnalyzeFlowDefinitions(flow,plain)).reads.empty());
    Check(std::get<TreeStructureError>(AnalyzeFlowDefinitions(flow,plain,queries))==TreeStructureError::kOwnership);
    const auto demand=std::get<FlowDemand>(AnalyzeFlowDemand(flow));
    Check(std::none_of(demand.definitions.begin(),demand.definitions.end(),[](auto x){return x!=0;}));
  }
  std::uint64_t previous=0;
  for(unsigned count:{200U,201U,400U,800U}) {
    RecoveryFlow flow{};flow.events.resize(count*2);flow.entry={0};flow.terminal={count*2-1};
    flow.bindings={{BindingKind::kCompilerTemporary,FlowBindingExposure::kPrivate}};
    std::vector<LiveBinding> queries;
    for(unsigned i=0;i<count;++i){flow.events[2*i].definition=FlowDefinitionId{i};flow.definitions.push_back({{2*i},{0},FlowDefinitionKind::kAssignment});queries.push_back({{2*i+1},{0}});}
    for(unsigned i=1;i<flow.events.size();++i)Link(flow,i-1,i);
    const auto live=std::get<FlowLiveness>(AnalyzeFlowLiveness(flow,queries));
    const auto defs=std::get<FlowDefinitions>(AnalyzeFlowDefinitions(flow,live,queries));
    Check(defs.reads.size()==count);for(unsigned i=0;i<count;++i)Check(defs.reads[i]==ReachingDefinition{{2*i+1},{i}});
    const auto work=flow.events.size()+flow.edges.size();if(previous)Check(work<3*previous);previous=work;
  }
}

static void BoundedFlowIds() {
  static_assert(sizeof(FlowLink) == sizeof(std::uint32_t));
  static_assert(sizeof(FlowOptionalId<ExprId>) == sizeof(ExprId));
  constexpr auto limit = std::numeric_limits<std::uint32_t>::max();
  FlowLink link;
  Check(!link);
  link = limit - 1;
  Check(link.has_value() && *link == limit - 1);
  link.reset();
  Check(!link);
  try {
    link = limit;
    Check(false);
  } catch (TreeStructureError error) {
    Check(error == TreeStructureError::kResourceLimit && !link);
  }
  FlowEvent event;
  Check(!event.expression);
  const std::optional<ExprId> largest = ExprId{limit - 1};
  event.expression = largest;
  std::optional<ExprId> published = event.expression;
  Check(event.expression == largest && published == largest);
  try {
    event.expression = ExprId{limit};
    Check(false);
  } catch (TreeStructureError error) {
    Check(error == TreeStructureError::kOwnership && event.expression == largest);
  }
  event.expression.reset();
  Check(!event.expression);
}

static void BindingWordRows() {
  constexpr std::size_t points = 257;
  constexpr std::array<std::optional<std::size_t>, 7> sizes{64, 65, 128, 129, 256, 257, std::nullopt};
  for (const auto bindings : sizes) {
    const auto last = static_cast<std::uint32_t>(bindings.value_or(257) - 1);
    const std::vector<LiveBinding> expected{{{0}, {0}}, {{0}, {last}}, {{200}, {63}}, {{256}, {last}}};
    for (const std::size_t bytes : {4096, 128 * 1024}) {
      LiveBindings facts(points, bindings);
      for (auto fact = expected.rbegin(); fact != expected.rend(); ++fact) {
        Check(facts.Insert(*fact));
        Check(!facts.Insert(*fact));
      }
      std::vector<LiveBinding> published;
      facts.Publish(published);
      Check(published == expected && facts.Size() == 0);
      Check(facts.Insert(expected.back()));
      facts.Clear();
      Check(facts.Insert(expected.front()));
      facts.Publish(published);
      Check(published == std::vector{expected.front()});
    }
  }
  // Traverse tile, column-mask and slab boundaries out of order. The
  // largest domain uses the sparse fallback even on a 32-bit host.
  for (const auto width : {4096U, 4097U, 8192U, 65537U}) {
    LiveBindings tiled(points, width);
    std::vector<LiveBinding> oracle;
    for (const auto point : {0U, 31U, 32U, 63U, 64U, 200U, 201U, 255U, 256U}) {
      for (const auto slot : {0U, 63U, 64U, 4095U, 4096U, 8191U, 65536U}) {
        if (slot < width) oracle.push_back({{point}, {slot}});
      }
    }
    for (auto it = oracle.rbegin(); it != oracle.rend(); ++it) {
      Check(tiled.Insert(*it));
      Check(!tiled.Insert(*it));
    }
    std::vector<LiveBinding> rows;
    tiled.Publish(rows);
    Check(rows == oracle && tiled.Size() == 0);
  }
  // Fill every word, including the final partial slab.
  constexpr std::size_t wide_bindings = 384;
  LiveBindings facts(points, wide_bindings);
  std::vector<LiveBinding> expected;
  for (std::uint32_t point = 0; point < points; ++point)
    for (std::uint32_t binding = 0; binding < wide_bindings; binding += 64)
      expected.push_back({{point}, {binding}});
  for (auto fact = expected.rbegin(); fact != expected.rend(); ++fact) {
    Check(facts.Insert(*fact));
    Check(!facts.Insert(*fact));
  }
  std::vector<LiveBinding> published;
  facts.Publish(published);
  Check(published == expected && facts.Size() == 0);
  Check(facts.Insert(expected.back()));
  facts.Publish(published);
  Check(published == std::vector{expected.back()});

  LiveBindings mixed(2 * points, wide_bindings);
  expected.resize(expected.size() - wide_bindings / 64);
  expected.push_back({{2 * points - 1}, {wide_bindings - 1}});
  for (auto fact = expected.rbegin(); fact != expected.rend(); ++fact)
    Check(mixed.Insert(*fact));
  LiveBindingFacts mixed_publication;
  mixed.Publish(mixed_publication);
  Check(std::equal(expected.begin(), expected.end(), mixed_publication.begin(), mixed_publication.end()));
  Check(mixed.Size() == 0);

  // Exercise sample and row boundaries, including a row that crosses several
  // samples and a gap with no live facts.
  expected.clear();
  constexpr std::size_t row_points = 48;
  for (std::uint32_t point = 0; point < row_points; ++point) {
    if (point < 3 || (point >= 14 && point < 21) || point >= row_points - 3) continue;
    for (std::uint32_t binding = 0; binding < point * 3 + 1; ++binding)
      expected.push_back({{point}, {binding}});
  }
  LiveBindings row_facts(row_points, wide_bindings);
  for (auto fact = expected.rbegin(); fact != expected.rend(); ++fact)
    Check(row_facts.Insert(*fact));
  LiveBindingFacts rows;
  row_facts.Publish(rows);
  Check(std::equal(expected.begin(), expected.end(), rows.begin(), rows.end()));
  Check(rows.StorageBytes() < rows.size() * sizeof(std::uint32_t));
  Check(rows.Contains(expected[127]) && rows.Contains(expected[128]));
  for (const auto gap : {0U, 2U, 14U, 20U, 45U, 47U, 48U})
    Check(!rows.Contains({{gap}, {0}}));
  const auto view = rows.View();
  for (std::size_t i = 0; i < expected.size(); ++i) {
    Check(rows[i] == expected[i]);
    Check(view.Find(expected[i], std::less<LiveBinding>{}) == i);
  }
  // At one fixed point the lookup cost is independent of all other rows.
  std::size_t comparisons = 0;
  Check(view.Find(expected.front(), [&](LiveBinding a, LiveBinding b) {
    ++comparisons;
    Check(a.point == b.point);
    return a < b;
  }) == 0);
  Check(comparisons > 0);
  rows.clear();
  Check(rows.begin() == rows.end() && !rows.Contains(expected.front()));

  constexpr std::size_t binding_count = 4096;
  for (const std::uint32_t point_count : {1U << 20U, (1U << 20U) + 1U}) {
    LiveBindingFacts relation;
    relation.Prepare(2, point_count, binding_count);
    const LiveBinding first{{0}, {1}};
    const LiveBinding last{{point_count - 1}, {binding_count - 1}};
    relation.push_back(first);
    relation.push_back(last);
    Check(relation[0] == first && relation[1] == last);
    Check(relation.Contains(first) && relation.Contains(last) && !relation.Contains({{1}, {0}}));
    const auto element_bytes = point_count == (1U << 20U) ? sizeof(std::uint32_t) : sizeof(LiveBinding);
    Check(relation.StorageBytes() == 2 * element_bytes);
  }
}

int main(int argc,char** argv){
  OrderedSnapshotOperands();
  BoundedFlowIds();
  BindingWordRows();
  DefinitionQueries();
  if(argc==2&&std::string_view(argv[1])=="--definition-queries")return 0;
  if (argc == 2 && std::string_view(argv[1]) == "--cleanup-jumps") {
    LoopJumpsThroughCleanup();
    return 0;
  }
  CatchBeforeCleanup();
  LoopJumpsThroughCleanup();
  if(argc==2&&std::string_view(argv[1])=="--prerequisites"){PassPrerequisites();StablePassAttempts();return 0;}
  InitializationCommonEnd();
  SparseInitializationUnits();
  InitializationResetIntervals();
  InitializationUnitCapability();
  if(argc==2&&std::string_view(argv[1])=="--initialization"){InitializationOracle();ScopedInitializationOracle();EnclosingCleanup();BindingActivationScaling();return 0;}
  if(argc==2&&std::string_view(argv[1])=="--captured-values"){CapturedValues();return 0;}
  for(bool reverse:{false,true})for(bool known:{false,true}){ProjectedLifetime(false,known,reverse);ProjectedLifetime(true,known,reverse);}
  if(argc==2&&std::string_view(argv[1])=="--projected-lifetime")return 0;
  if(argc==2&&std::string_view(argv[1])=="--scope-exits") {
    DemandWithoutUnits();ScopeIndexOracle();UnknownScopeTransfer();
    for(bool reverse:{false,true}){ScopeExitTrial(false,reverse);ScopeExitTrial(true,reverse);}return 0;
  }
  DemandWithoutUnits();ScopeIndexOracle();UnknownScopeTransfer();
  for(bool reverse:{false,true}){ScopeExitTrial(false,reverse);ScopeExitTrial(true,reverse);}
  if(argc==2&&std::string_view(argv[1])=="--scoped-copies"){ScopedCopyRoots();ScopedCopyOracle();return 0;}
  if(argc==2&&std::string_view(argv[1])=="--activation") {
    CapturedValues();BindingActivationScaling();BindingActivationOracle();CatchActivationOrder();return 0;
  }
  ScopedCopyRoots();ScopedCopyOracle();InitializationOracle();ScopedInitializationOracle();EnclosingCleanup();CapturedValues();BindingActivationScaling();BindingActivationOracle();CatchActivationOrder();InitializedRepresentatives();GroupRepresentatives();ReadConstants();StorageScopePreference();AvailableCopyOracle();TransitiveCopyOracle();CompletionCycles();LocalCompletionOracle();StatementObservationOracle();StatementEntryOracle();InitializationInvalidation();PassContracts();PassPrerequisites();StablePassAttempts();SnapshotCheckpoints();StableValues();ExpressionConstants();ConstantEquations();SourceScopeOracle();BindingNameOracle();SourceNameOracle();RetirementOracle();SpellingOracle();StorageNameOracle();StoragePrerequisitePreference();StorageInitializationSubsets();StorageNameHoles();InitialValueObligations();ProjectedBindingRetirement();DefinitionSites();DeclarationValues();GroupOracle();RefinedInitializations();ActualRecoveryChanges();DomainStableAttempts();ProgressWitnesses();DependencyWorklist();SemanticBackEdges();BindingMapNormalization();AllocationOrdering();UniversalObservations();CompletionDominance();RefinedPlacementOrder();CompletionActivityOracle();PreservedInitializations();SourceEvents();BindingPreferenceInputs();SmallGraphs();DemandGraphs();Scaling();}
