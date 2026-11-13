#include "../../../src/source/forward_layout.h"
#include "../../../src/source/forward_control.h"
#include <array>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <nlohmann/json.hpp>
using namespace abcd;
using namespace abcd::source;
namespace {
using Targets=std::array<std::optional<std::uint32_t>,2>;
void Check(bool condition,std::source_location at=std::source_location::current()) {
  if(!condition){std::cerr<<at.line()<<'\n';std::abort();}
}
analysis::ValueProgram Graph(const std::vector<Targets>& targets) {
  analysis::ValueProgram result;
  for(std::uint32_t n=0;n<targets.size();++n) {
    analysis::WorkBlock block{{static_cast<std::uint32_t>(result.ops.size())},1,
        {static_cast<std::uint32_t>(result.edges.size())},0};
    for(std::uint8_t e=0;e<2;++e)if(targets[n][e])
      result.edges.push_back({{n},{*targets[n][e]},e?analysis::FlowEdgeKind::kFallthrough:analysis::FlowEdgeKind::kTaken,block.edge_count++});
    analysis::ValueOp op{};op.block={n};
    op.operation=block.edge_count?analysis::ValueOperation{analysis::ValueNop{}}:analysis::ValueOperation{analysis::ValueReturn{}};
    result.ops.push_back(op);result.blocks.push_back(block);
  }
  return result;
}
template<class F> void Refuses(F action,ControlError expected) {
  try{action();Check(false);}catch(ControlError actual){Check(actual==expected);}
}
// Compare actual plan traversal with the original CFG, including both original
// node and edge identities. Region exits must not replay or omit edge events.
void ExecutePlan(const analysis::ValueProgram& graph,const ControlPlan& plan) {
  for(std::uint32_t seed=0;seed<64;++seed) {
    const auto choose=[&](std::uint32_t node,std::uint32_t count) {
      return count==2?((node*2654435761u+seed*2246822519u)>>(seed%31))%2:0u;
    };
    std::vector<std::uint32_t> expected_nodes,expected_edges,actual_nodes,actual_edges;
    std::uint32_t original=0;
    while(true) {
      Check(expected_nodes.size()<graph.blocks.size());expected_nodes.push_back(original);
      const auto& block=graph.blocks[original];if(!block.edge_count)break;
      const auto edge=block.first_edge.value+choose(original,block.edge_count);
      expected_edges.push_back(edge);original=graph.edges[edge].target.value;
    }
    std::vector<ForwardScopeId> active;std::optional<ControlId> cursor=plan.entry;
    std::size_t steps=0;
    while(cursor || !active.empty()) {
      Check(++steps<=plan.nodes.size()*3);
      if(!cursor) {cursor=plan.nodes[plan.forward_regions->regions[active.back().value].wrapper.value].next;active.pop_back();continue;}
      const auto& node=plan.nodes[cursor->value];
      if(const auto* scope=std::get_if<RegionControl>(&node.synthetic)) {
        active.push_back(scope->scope);cursor=plan.forward_regions->regions[scope->scope.value].body;
      }else if(const auto* transfer=std::get_if<RegionTransfer>(&node.synthetic)) {
        while(!active.empty() && active.back()!=transfer->scope)active.pop_back();
        Check(!active.empty());active.pop_back();
        cursor=plan.nodes[plan.forward_regions->regions[transfer->scope.value].wrapper.value].next;
      }else {
        Check(std::holds_alternative<std::monostate>(node.synthetic));actual_nodes.push_back(node.block.value);
        const auto& block=graph.blocks[node.block.value];
        if(!block.edge_count) {
          const auto& terminal=graph.ops[block.first_op.value].operation;
          if(std::holds_alternative<analysis::ValueReturn>(terminal) || std::holds_alternative<analysis::ValueThrow>(terminal))break;
          cursor=node.next;continue;
        }
        const auto successor=choose(node.block.value,block.edge_count);
        actual_edges.push_back(block.first_edge.value+successor);
        const auto arm=node.arms?(successor?node.arms->fallthrough:node.arms->taken):std::nullopt;
        cursor=arm?arm:node.next;
      }
    }
    Check(actual_nodes==expected_nodes && actual_edges==expected_edges);
  }
}
void VerifyPlan(analysis::ValueProgram graph) {
  const analysis::SemanticBudget budget{};
  ControlQuota built(budget);const auto plan=BuildForwardControl(graph,built);
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
  ExecutePlan(graph,plan);
  auto exact=budget;exact.bytes-=built.Remaining().bytes;exact.work-=built.RemainingWork();
  ControlQuota precise(exact);(void)BuildForwardControl(graph,precise);
  auto short_bytes=exact;--short_bytes.bytes;ControlQuota bytes(short_bytes);
  Refuses([&]{(void)BuildForwardControl(graph,bytes);},ControlError::kResourceLimit);
  auto short_work=exact;--short_work.work;ControlQuota work(short_work);
  Refuses([&]{(void)BuildForwardControl(graph,work);},ControlError::kWorkLimit);
  ControlQuota checked(budget);VerifyForwardControl(graph,plan,checked);
  auto verified=budget;verified.bytes-=checked.Remaining().bytes;verified.work-=checked.RemainingWork();
  ControlQuota verify_exact(verified);VerifyForwardControl(graph,plan,verify_exact);
  auto verify_bytes=verified;--verify_bytes.bytes;ControlQuota insufficient_bytes(verify_bytes);
  Refuses([&]{VerifyForwardControl(graph,plan,insufficient_bytes);},ControlError::kResourceLimit);
  auto verify_work=verified;--verify_work.work;ControlQuota insufficient_work(verify_work);
  Refuses([&]{VerifyForwardControl(graph,plan,insufficient_work);},ControlError::kWorkLimit);
  const auto reject=[&](const ControlPlan& bad) {
    const auto result=VerifyControlPlan(graph,bad);
    Check(std::holds_alternative<ControlError>(result) && std::get<ControlError>(result)==ControlError::kInvalidGraph);
  };
  {auto bad=plan;bad.entry={0};reject(bad);}
  for(std::size_t i=0;i<plan.nodes.size();++i) {
    if(const auto* port=std::get_if<RegionTransfer>(&plan.nodes[i].synthetic)) {
      auto bad=plan;auto& changed=std::get<RegionTransfer>(bad.nodes[i].synthetic);
      changed.scope={static_cast<std::uint32_t>(plan.forward_regions->regions.size())};reject(bad);
      bad=plan;std::get<RegionTransfer>(bad.nodes[i].synthetic).source=
          std::holds_alternative<analysis::EdgeId>(port->source)?RegionTransferSource{analysis::WorkBlockId{0}}:RegionTransferSource{analysis::EdgeId{0}};
      reject(bad);bad=plan;bad.nodes[i].next=ControlId{0};reject(bad);break;
    }
  }
  if(!plan.edges.empty()){auto bad=plan;bad.edges[0].owner=plan.entry;reject(bad);}
}
std::uint64_t Verify(const std::vector<Targets>& targets) {
  const auto graph=Graph(targets);const ControlGraphView view(graph);
  VerifyPlan(graph);
  auto normal=graph;
  for(auto& op:normal.ops)if(std::holds_alternative<analysis::ValueReturn>(op.operation))op.operation=analysis::ValueNop{};
  VerifyPlan(std::move(normal));
  auto mixed=graph;std::uint32_t terminal=0;
  for(auto& op:mixed.ops)if(std::holds_alternative<analysis::ValueReturn>(op.operation)) {
    switch(terminal++%3) {
      case 0:op.operation=analysis::ValueNop{};break;
      case 1:op.operation=analysis::ValueThrow{};break;
      case 2:break;
    }
  }
  VerifyPlan(std::move(mixed));
  const analysis::SemanticBudget budget{};ControlQuota quota(budget);
  const auto layout=BuildForwardLayout(view,{0},quota);
  auto exact=budget;exact.bytes-=quota.Remaining().bytes;exact.work-=quota.RemainingWork();
  ControlQuota precisely(exact);Check(BuildForwardLayout(view,{0},precisely)==layout);
  auto short_bytes=exact;--short_bytes.bytes;ControlQuota bytes(short_bytes);
  Refuses([&]{(void)BuildForwardLayout(view,{0},bytes);},ControlError::kResourceLimit);
  auto short_work=exact;--short_work.work;ControlQuota work(short_work);
  Refuses([&]{(void)BuildForwardLayout(view,{0},work);},ControlError::kWorkLimit);
  ControlQuota checked(budget);VerifyForwardLayout(view,{0},layout,checked);
  auto verified=budget;verified.bytes-=checked.Remaining().bytes;verified.work-=checked.RemainingWork();
  ControlQuota verify_exact(verified);VerifyForwardLayout(view,{0},layout,verify_exact);
  auto verify_bytes=verified;--verify_bytes.bytes;ControlQuota insufficient_bytes(verify_bytes);
  Refuses([&]{VerifyForwardLayout(view,{0},layout,insufficient_bytes);},ControlError::kResourceLimit);
  auto verify_work=verified;--verify_work.work;ControlQuota insufficient_work(verify_work);
  Refuses([&]{VerifyForwardLayout(view,{0},layout,insufficient_work);},ControlError::kWorkLimit);
  const auto reject=[&](const ForwardLayout& bad){ControlQuota q(budget);Refuses([&]{VerifyForwardLayout(view,{0},bad,q);},ControlError::kInvalidGraph);};
  if(layout.order.size()>1){auto bad=layout;bad.order[1]=bad.order[0];reject(bad);}
  if(!layout.scopes.empty()) {
    auto bad=layout;bad.scopes[0].first=static_cast<std::uint32_t>(targets.size());reject(bad);
    bad=layout;bad.targets[bad.scopes[0].target.value].reset();reject(bad);
    bad=layout;bad.next_opening[0]=ForwardScopeId{0};reject(bad);
  }
  nlohmann::json output{{"order",nlohmann::json::array()},{"scopes",nlohmann::json::array()},
      {"targets",nlohmann::json::array()},{"openings",nlohmann::json::array()},
      {"edges",nlohmann::json::array()},{"work",exact.work},{"bytes",exact.bytes}};
  for(const auto id:layout.order)output["order"].push_back(id.value);
  for(const auto& scope:layout.scopes)output["scopes"].push_back({scope.first,scope.target.value});
  for(const auto target:layout.targets)output["targets"].push_back(target?nlohmann::json(target->value):nlohmann::json{});
  for(const auto head:layout.openings){auto list=nlohmann::json::array();for(auto id=head;id;id=layout.next_opening[id->value])list.push_back(id->value);output["openings"].push_back(list);}
  for(const auto& block:graph.blocks){auto list=nlohmann::json::array();for(std::uint32_t i=0;i<block.edge_count;++i){const auto e=block.first_edge.value+i;list.push_back({e,graph.edges[e].target.value});}output["edges"].push_back(list);}
  std::cout<<output<<'\n';
  return exact.work;
}
std::uint64_t Forest(std::uint32_t count,bool reverse) {
  // Independent diamonds have shared suffixes within each activation, but no
  // edge can borrow another activation's root, suffix or lexical label.
  constexpr std::uint32_t width=7;
  std::vector<Targets> targets(count*width);std::vector<ControlNodeId> roots;
  const auto rename=[&](std::uint32_t id){return reverse?count*width-1-id:id;};
  for(std::uint32_t c=0;c<count;++c) {
    const auto b=c*width;roots.push_back({rename(b)});
    const std::array<Targets,width> edges{{{b+3,b+1},{b+2,b+4},{b+3,{}},{b+5,{}},{b+5,{}},{b+6,{}},{}}};
    for(std::uint32_t n=0;n<width;++n)for(std::uint32_t e=0;e<2;++e)
      if(edges[n][e])targets[rename(b+n)][e]=rename(*edges[n][e]);
  }
  const auto graph=Graph(targets);const ControlGraphView view(graph);
  const analysis::SemanticBudget budget{};ControlQuota build(budget),check(budget);
  const auto forest=BuildForwardForestLayout(view,roots,build);
  VerifyForwardForestLayout(view,roots,forest,check);
  Check(forest.components.size()==count);
  for(std::uint32_t c=0;c<count;++c) {
    const auto& part=forest.components[c];Check(part.entry==roots[c] && part.first==c*width && part.count==width);
    for(std::uint32_t i=part.first;i<part.first+part.count;++i)
      Check(rename(forest.layout.order[i].value)/width==c);
  }
  auto exact=budget;exact.work-=build.RemainingWork();exact.bytes-=build.Remaining().bytes;
  ControlQuota precise(exact);Check(BuildForwardForestLayout(view,roots,precise)==forest);
  auto short_work=exact;--short_work.work;ControlQuota work(short_work);
  Refuses([&]{(void)BuildForwardForestLayout(view,roots,work);},ControlError::kWorkLimit);
  auto short_bytes=exact;--short_bytes.bytes;ControlQuota bytes(short_bytes);
  Refuses([&]{(void)BuildForwardForestLayout(view,roots,bytes);},ControlError::kResourceLimit);
  auto verified=budget;verified.work-=check.RemainingWork();verified.bytes-=check.Remaining().bytes;
  ControlQuota precise_check(verified);VerifyForwardForestLayout(view,roots,forest,precise_check);
  short_work=verified;--short_work.work;ControlQuota check_work(short_work);
  Refuses([&]{VerifyForwardForestLayout(view,roots,forest,check_work);},ControlError::kWorkLimit);
  short_bytes=verified;--short_bytes.bytes;ControlQuota check_bytes(short_bytes);
  Refuses([&]{VerifyForwardForestLayout(view,roots,forest,check_bytes);},ControlError::kResourceLimit);
  const auto reject=[&](const ForwardForestLayout& bad){ControlQuota q(budget);Refuses([&]{VerifyForwardForestLayout(view,roots,bad,q);},ControlError::kInvalidGraph);};
  {auto bad=forest;--bad.components[0].count;reject(bad);}
  {auto bad=forest;bad.components[0].entry={rename(1)};reject(bad);}
  if(count>1) {
    auto bad=forest;std::swap(bad.layout.order[1],bad.layout.order[width+1]);reject(bad);
    bad=forest;++bad.components[0].count;++bad.components[1].first;--bad.components[1].count;reject(bad);
    bad=forest;const auto scope=bad.layout.openings[0];Check(scope.has_value());
    bad.layout.scopes[scope->value].target=roots[1];reject(bad);
  }
  return exact.work+verified.work;
}
void ForestFailures() {
  const auto shared=Graph({{2,{}},{2,{}},{}});const std::array<ControlNodeId,2> roots{{{0},{1}}};
  ControlQuota q({});Refuses([&]{(void)BuildForwardForestLayout(ControlGraphView(shared),roots,q);},ControlError::kCrossEntry);
  const auto separate=Graph({{2,{}},{},{}});ControlQuota initial({}),fresh({});
  const auto isolated=BuildForwardForestLayout(ControlGraphView(separate),roots,initial);
  Refuses([&]{VerifyForwardForestLayout(ControlGraphView(shared),roots,isolated,fresh);},ControlError::kInvalidGraph);
  const auto independent=Graph({{}, {}});ControlQuota duplicate({});
  const std::array<ControlNodeId,2> repeated{{{0},{0}}};
  Refuses([&]{(void)BuildForwardForestLayout(ControlGraphView(independent),repeated,duplicate);},ControlError::kInvalidGraph);
  const auto cycle=Graph({{}, {2,{}},{1,{}}});ControlQuota cyclic({});
  Refuses([&]{(void)BuildForwardForestLayout(ControlGraphView(cycle),roots,cyclic);},ControlError::kCycle);
}

}
int main() {
  ForestFailures();
  std::uint64_t forest_previous=0;
  for(const auto count:{1u,200u,201u,400u,800u}) {
    const auto work=Forest(count,false);Check(Forest(count,true)==work);
    if(count==400||count==800)Check(work<3*forest_previous);forest_previous=work;
  }
  Verify({{7,1},{9,2},{4,3},{5,{}},{10,{}},{6,{}},{8,{}},{8,{}},{},{6,{}},{8,{}}});
  std::uint64_t previous=0;
  for(const auto count:{1u,200u,201u,400u,800u}) {
    std::vector<Targets> targets(3*count+1);
    for(std::uint32_t i=0;i<count;++i){const auto n=3*i;targets[n]={n+1,n+2};targets[n+1]={n+2,{}};targets[n+2]={n+3,{}};}
    const auto work=Verify(targets);if(count==400||count==800)Check(work<3*previous);previous=work;
    std::vector<Targets> renamed(targets.size());
    const auto rename=[&](std::uint32_t n){return n?static_cast<std::uint32_t>(targets.size())-n:0u;};
    for(std::uint32_t n=0;n<targets.size();++n)for(std::uint32_t e=0;e<2;++e)
      if(targets[n][e])renamed[rename(n)][e]=rename(*targets[n][e]);
    Verify(renamed);std::cout<<count<<' '<<work<<'\n';
  }
  for(std::uint32_t seed=0;seed<100;++seed) {
    constexpr std::uint32_t size=31;std::vector<Targets> targets(size);
    auto state=seed+1;
    for(std::uint32_t n=0;n+1<size;++n){state=state*1664525u+1013904223u;targets[n]={n+1,n+1+state%(size-n-1)};}
    Verify(targets);
  }
  const auto cyclic=Graph({{1,{}},{0,{}}});ControlQuota cycle({});
  Refuses([&]{(void)BuildForwardLayout(ControlGraphView(cyclic),{0},cycle);},ControlError::kCycle);
  const auto disconnected=Graph({{}, {}});ControlQuota entries({});
  Refuses([&]{(void)BuildForwardLayout(ControlGraphView(disconnected),{0},entries);},ControlError::kCrossEntry);
  const auto connected=Graph({{1,{}},{}});ControlQuota input({});
  const auto layout=BuildForwardLayout(ControlGraphView(connected),{0},input);ControlQuota verify({});
  Refuses([&]{VerifyForwardLayout(ControlGraphView(disconnected),{0},layout,verify);},ControlError::kInvalidGraph);
}
