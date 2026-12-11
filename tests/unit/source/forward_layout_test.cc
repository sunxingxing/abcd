// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/forward_layout.h"
#include "../../../src/source/forward_control.h"
#include "../../../src/source/forward_value_regions.h"
#include <algorithm>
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
void ExecutePlan(const analysis::ValueProgram& graph,const ControlPlan& plan,
    std::uint32_t root=0,std::optional<ControlId> entry={}) {
  for(std::uint32_t seed=0;seed<64;++seed) {
    const auto choose=[&](std::uint32_t node,std::uint32_t count) {
      return count==2?((node*2654435761u+seed*2246822519u)>>(seed%31))%2:0u;
    };
    std::vector<std::uint32_t> expected_nodes,expected_edges,actual_nodes,actual_edges;
    std::uint32_t original=root;
    while(true) {
      Check(expected_nodes.size()<graph.blocks.size());expected_nodes.push_back(original);
      const auto& block=graph.blocks[original];if(!block.edge_count)break;
      const auto edge=block.first_edge.value+choose(original,block.edge_count);
      expected_edges.push_back(edge);original=graph.edges[edge].target.value;
    }
    std::vector<ForwardScopeId> active;std::optional<ControlId> cursor=entry.value_or(plan.entry);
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
void DeferredStoreOrdering() {
  // The sibling at 2 bypasses the store. The two reads at 4 and 5 and
  // their private join can stay inside the store's label. The shared
  // join at 7 cannot move ahead of the sibling.
  const auto graph = Graph({{1, 2}, {3, {}}, {7, {}}, {4, 5}, {6, {}}, {6, {}}, {7, {}}, {}});
  const ControlGraphView original(graph);
  std::vector<ControlVertex> vertices;
  std::vector<ControlLink> arcs;
  for (std::uint32_t n = 0; n < graph.blocks.size(); ++n) vertices.push_back(original.Node({n}));
  for (std::uint32_t e = 0; e < graph.edges.size(); ++e) arcs.push_back(original.Arc({e}));
  const ControlNodeId entry{0};
  for (const bool store : {false, true}) {
    vertices[1].lexical_store = store;
    const ControlGraphView view(ControlProjection{graph.revision, graph.cfg_revision, vertices, arcs});
    ControlQuota build({}), check({});
    const auto plan = BuildForwardControlView(view, {&entry, 1}, build);
    VerifyForwardControlView(view, {&entry, 1}, plan, check);
    ExecutePlan(graph, plan);
    const auto& order = plan.forward_regions->layout.order;
    const auto position = [&](unsigned id) { return std::ranges::find(order, ControlNodeId{id}); };
    for (const auto read : {4U, 5U, 6U}) Check((position(read) < position(2)) == store);
    Check(position(7) > position(2) && position(7) > position(6));
  }
}
void CaptureScopeOrdering() {
  const auto graph = Graph({{1, 2}, {4, {}}, {3, {}}, {4, {}}, {}});
  const ControlGraphView view(graph);
  const ControlNodeId entry{0};
  const analysis::WorkBlockId captures[]{{3}, {2}};
  const ForwardCaptureScopeDemand demand{{1}, captures};
  ControlQuota built({}), checked({});
  const auto plan = BuildForwardControlView(view, {&entry, 1}, built, {}, demand);
  const auto& layout = plan.forward_regions->layout;
  const auto& order = layout.order;
  const auto declaration = std::ranges::find(order, ControlNodeId{1});
  Check(std::ranges::find(order, ControlNodeId{3}) < declaration);
  Check(std::ranges::find(order, ControlNodeId{2}) < declaration);
  Check(layout.targets[1].has_value());
  Check(layout.scopes[layout.targets[1]->value].first <= std::ranges::find(order, ControlNodeId{2}) - order.begin());
  Check(plan.edges.size() == graph.edges.size());
  VerifyForwardControlView(view, {&entry, 1}, plan, checked);
  ExecutePlan(graph, plan);

  // An original path from declaration to capture must never be reversed.
  const analysis::WorkBlockId conflicting[]{{3}, {4}};
  ControlQuota cyclic({});
  Refuses([&] {
    (void)BuildForwardControlView(view, {&entry, 1}, cyclic, {}, ForwardCaptureScopeDemand{{1}, conflicting});
  }, ControlError::kCycle);

  const auto arms = Graph({{1, 2}, {6, {}}, {3, 4}, {5, {}}, {5, {}}, {6, {}}, {}});
  const ControlGraphView arm_view(arms);
  const analysis::WorkBlockId sibling_captures[]{{2}, {3}, {4}};
  ControlQuota sibling_build({}), sibling_check({});
  const auto sibling = BuildForwardControlView(arm_view, {&entry, 1}, sibling_build, {},
      ForwardCaptureScopeDemand{{1}, sibling_captures});
  const auto& sibling_order = sibling.forward_regions->layout.order;
  for (const auto capture : sibling_captures)
    Check(std::ranges::find(sibling_order, ControlNodeId{capture.value}) < std::ranges::find(sibling_order, ControlNodeId{1}));
  VerifyForwardControlView(arm_view, {&entry, 1}, sibling, sibling_check);
  ExecutePlan(arms, sibling);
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
  auto graph=Graph(targets);
  for(std::uint32_t c=0;c<count;++c) {
    auto& terminal=graph.ops[graph.blocks[rename(c*width+width-1)].first_op.value];
    if(c%3==0)terminal.operation=analysis::ValueNop{};
    if(c%3==1)terminal.operation=analysis::ValueThrow{};
  }
  const ControlGraphView original(graph);std::vector<ControlVertex> vertices;std::vector<ControlLink> arcs;
  for(std::uint32_t n=0;n<graph.blocks.size();++n)vertices.push_back(original.Node({n}));
  for(std::uint32_t e=0;e<graph.edges.size();++e)arcs.push_back(original.Arc({e}));
  const ControlGraphView view(ControlProjection{graph.revision,graph.cfg_revision,vertices,arcs});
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
  ControlQuota control_build(budget),control_check(budget);
  const auto plan=BuildForwardControlView(view,roots,control_build);
  VerifyForwardControlView(view,roots,plan,control_check);
  Check(plan.forward_regions->entries.size()==roots.size());
  for(std::uint32_t c=0;c<count;++c)ExecutePlan(graph,plan,roots[c].value,plan.forward_regions->entries[c]);
  auto control_exact=budget;control_exact.bytes-=control_build.Remaining().bytes;control_exact.work-=control_build.RemainingWork();
  ControlQuota control_precise(control_exact);(void)BuildForwardControlView(view,roots,control_precise);
  auto fewer=control_exact;--fewer.work;ControlQuota control_work(fewer);
  Refuses([&]{(void)BuildForwardControlView(view,roots,control_work);},ControlError::kWorkLimit);
  fewer=control_exact;--fewer.bytes;ControlQuota control_bytes(fewer);
  Refuses([&]{(void)BuildForwardControlView(view,roots,control_bytes);},ControlError::kResourceLimit);
  auto check_exact=budget;check_exact.bytes-=control_check.Remaining().bytes;check_exact.work-=control_check.RemainingWork();
  ControlQuota check_precise(check_exact);VerifyForwardControlView(view,roots,plan,check_precise);
  fewer=check_exact;--fewer.work;ControlQuota insufficient_work(fewer);
  Refuses([&]{VerifyForwardControlView(view,roots,plan,insufficient_work);},ControlError::kWorkLimit);
  fewer=check_exact;--fewer.bytes;ControlQuota insufficient_bytes(fewer);
  Refuses([&]{VerifyForwardControlView(view,roots,plan,insufficient_bytes);},ControlError::kResourceLimit);
  const auto reject_control=[&](const ControlPlan& bad){ControlQuota q(budget);Refuses([&]{VerifyForwardControlView(view,roots,bad,q);},ControlError::kInvalidGraph);};
  {auto bad=plan;bad.nodes[roots[0].value].block=analysis::WorkBlockId{rename(1)};reject_control(bad);}
  {auto bad=plan;bad.view=ControlViewKind::kNormal;reject_control(bad);}
  if(count>1) {
    auto bad=plan;auto regions=std::make_shared<ForwardRegions>(*plan.forward_regions);
    std::swap(regions->entries[0],regions->entries[1]);bad.forward_regions=regions;reject_control(bad);
    for(std::size_t i=0;i<plan.nodes.size();++i)if(const auto* transfer=std::get_if<RegionTransfer>(&plan.nodes[i].synthetic)) {
      bad=plan;std::get<RegionTransfer>(bad.nodes[i].synthetic).scope={static_cast<std::uint32_t>(forest.layout.scopes.size()+1)};
      reject_control(bad);break;
    }
  }
  return exact.work+verified.work+control_exact.work+check_exact.work;
}
std::uint64_t LoopForward(std::uint32_t count,bool reverse=false) {
  constexpr std::uint32_t width=6;
  std::vector<Targets> targets(count*width+1);
  for(std::uint32_t c=0;c<count;++c) {
    const auto b=c*width;targets[b]={b+1,b+6};targets[b+1]={b+4,b+2};
    targets[b+2]={b+3,b+5};targets[b+3]={b+4,{}};targets[b+4]={b,{}};targets[b+5]={b,{}};
  }
  if(reverse) {
    std::vector<Targets> renamed(targets.size());
    const auto map=[&](std::uint32_t n){return n?static_cast<std::uint32_t>(targets.size())-n:0u;};
    for(std::uint32_t n=0;n<targets.size();++n)for(std::uint32_t e=0;e<2;++e)
      if(targets[n][e])renamed[map(n)][e]=map(*targets[n][e]);
    targets=std::move(renamed);
  }
  const auto graph=Graph(targets);const analysis::SemanticBudget budget{};ControlQuota built(budget),checked(budget);
  ControlPlan plan;
  try{plan=BuildLoopForwardControl(graph,built);}catch(ControlError e){std::cerr<<"loop build "<<unsigned(e)<<'\n';throw;}
  try{VerifyLoopForwardControl(graph,plan,checked);}catch(ControlError e){std::cerr<<"loop verify "<<unsigned(e)<<'\n';throw;}
  Check(plan.loops.size()==count && plan.forward_regions->entries.size()==count+1);
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
  const auto reject=[&](const ControlPlan& bad){ControlQuota q(budget);Refuses([&]{VerifyLoopForwardControl(graph,bad,q);},ControlError::kInvalidGraph);};
  {auto bad=plan;bad.loops[0].body={bad.loops[0].header.value};reject(bad);}
  {auto bad=plan;bad.nodes[plan.loops[0].wrapper.value].block=analysis::WorkBlockId{static_cast<std::uint32_t>((plan.loops[0].header.value+1)%graph.blocks.size())};reject(bad);}
  {auto bad=plan;bad.edges[0].owner={1};reject(bad);}
  auto exact=budget;exact.bytes-=built.Remaining().bytes;exact.work-=built.RemainingWork();
  ControlQuota precise(exact);(void)BuildLoopForwardControl(graph,precise);
  auto fewer=exact;--fewer.work;ControlQuota work(fewer);
  Refuses([&]{(void)BuildLoopForwardControl(graph,work);},ControlError::kWorkLimit);
  fewer=exact;--fewer.bytes;ControlQuota bytes(fewer);
  Refuses([&]{(void)BuildLoopForwardControl(graph,bytes);},ControlError::kResourceLimit);
  auto verified=budget;verified.bytes-=checked.Remaining().bytes;verified.work-=checked.RemainingWork();
  ControlQuota precise_check(verified);VerifyLoopForwardControl(graph,plan,precise_check);
  fewer=verified;--fewer.work;ControlQuota check_work(fewer);
  Refuses([&]{VerifyLoopForwardControl(graph,plan,check_work);},ControlError::kWorkLimit);
  fewer=verified;--fewer.bytes;ControlQuota check_bytes(fewer);
  Refuses([&]{VerifyLoopForwardControl(graph,plan,check_bytes);},ControlError::kResourceLimit);
  for(std::size_t i=0;i<plan.forward_regions->regions.size();++i)if(!plan.forward_regions->regions[i].prefix) {
    auto bad=plan;auto regions=std::make_shared<ForwardRegions>(*plan.forward_regions);
    regions->regions[i].prefix=plan.loops[0].header;bad.forward_regions=regions;reject(bad);break;
  }
  return exact.work+verified.work;
}

void NestedLoopForward() {
  const auto graph=Graph({{1,6},{2,4},{3,5},{2,{}},{5,{}},{0,{}},{}});
  ControlQuota build({});const auto plan=BuildLoopForwardControl(graph,build);
  Check(plan.loops.size()==2 && std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
  bool mapped=false;
  for(std::uint32_t i=0;i<plan.nodes.size();++i)if(const auto* port=std::get_if<RegionTransfer>(&plan.nodes[i].synthetic))
    if(const auto* loop=std::get_if<LoopId>(&port->source)) {
      mapped=true;auto bad=plan;std::get<RegionTransfer>(bad.nodes[i].synthetic).source=LoopId{static_cast<std::uint32_t>(1-loop->value)};
      ControlQuota verify({});Refuses([&]{VerifyLoopForwardControl(graph,bad,verify);},ControlError::kInvalidGraph);
    }
  Check(mapped);
  const auto forever=Graph({{1,{}},{0,{}}});ControlQuota infinite({});
  const auto no_exit=BuildLoopForwardControl(forever,infinite);
  Check(no_exit.loops.size()==1 && !no_exit.loops[0].exit && std::holds_alternative<std::uint64_t>(VerifyControlPlan(forever,no_exit)));
}

void SharedLoopContinuation() {
  std::optional<std::uint64_t> work_400;
  for (const auto count : {2U, 3U, 200U, 201U, 400U, 800U}) {
    constexpr std::uint32_t outer = 0, first_child = 1;
    const auto outer_latch = first_child + 2 * count;
    const auto side_exit = outer_latch + 1;
    const auto shared = side_exit + 1;
    const auto finished = shared + 1;
    const auto early_return = finished + 1;
    std::vector<Targets> targets(early_return + 1);
    targets[outer] = {first_child, outer_latch};
    for (auto head = first_child; head < outer_latch; head += 2) {
      targets[head] = {head + 2, head + 1};
      targets[head + 1] = {head, shared};
    }
    targets[outer_latch] = {outer, side_exit};
    // The side exit can also return early. Queue order must not place the
    // shared continuation inside the outer loop when this arm is admitted.
    targets[side_exit] = {shared, early_return};
    targets[shared] = {finished, {}};
    const auto graph = Graph(targets);
    ControlQuota build({});
    const auto before = build.RemainingWork();
    const auto plan = BuildLoopForwardControl(graph, build);
    const auto work = before - build.RemainingWork();
    if (count == 400) work_400 = work;
    if (count == 800) Check(work_400 && work < 3 * *work_400);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, plan)));
    Check(plan.loops.size() == count + 1);
    const auto current = std::ranges::find_if(plan.loops, [](const auto& loop) {
      return loop.header.value == outer;
    });
    Check(current != plan.loops.end() && current->exit == analysis::WorkBlockId{shared});
    if (count == 2) {
      auto changed = plan;
      changed.loops[current - plan.loops.begin()].exit = analysis::WorkBlockId{finished};
      ControlQuota verify({});
      Refuses([&] { VerifyLoopForwardControl(graph, changed, verify); }, ControlError::kInvalidGraph);
    }
  }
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

void ReadyCorridors() {
  // Two arms become ready together. Interleaving them would put a forward
  // label between independent statements on one uninterrupted path.
  const auto graph = Graph({{1, 4}, {2, {}}, {3, {}}, {7, {}},
      {5, {}}, {6, {}}, {7, {}}, {}});
  ControlQuota build({});
  const auto layout = BuildForwardLayout(ControlGraphView(graph), {0}, build);
  for (std::uint32_t i = 0; i < layout.order.size(); ++i)
    Check(layout.order[i] == ControlNodeId{i});
  Check(!layout.targets[2] && !layout.targets[3] &&
      !layout.targets[5] && !layout.targets[6]);
  VerifyPlan(graph);
}

std::uint64_t NestedForwardExits(std::uint32_t count, bool reverse) {
  // The nested statement can finish at any member of an ordered suffix.
  // Its body and handler remain separate projection roots.
  const std::uint32_t wrapper = 1, first = 2, body = first + count, handler = body + 1;
  std::vector<Targets> targets(handler + 1);
  const auto rename = [&](std::uint32_t id) { return reverse ? handler - id : id; };
  targets[rename(0)] = {rename(wrapper), {}};
  if (count == 3) targets[rename(wrapper)] = {rename(first), {}};
  for (auto id = first; id + 1 < body; ++id) targets[rename(id)] = {rename(id + 1), {}};
  auto graph = Graph(targets);
  graph.ops[graph.blocks[rename(wrapper)].first_op.value].operation = analysis::ValueNop{};
  const ControlGraphView view(graph);
  const std::array<ControlNodeId, 3> roots{{{rename(0)}, {rename(body)}, {rename(handler)}}};
  std::vector<NestedForwardExit> exits;
  for (auto id = body; id > first; --id) exits.push_back({{rename(wrapper)}, {rename(id - 1)}});
  ControlQuota build({});
  const auto forest = BuildForwardForestLayout(view, roots, build, exits);
  const auto& layout = forest.layout;
  Check(forest.components[0].count == body && forest.components[1].entry == roots[1]);
  Check(forest.components[2].entry == roots[2] && layout.scopes.size() == count);
  for (std::uint32_t i = 0; i < layout.order.size(); ++i) {
    Check(layout.order[i] == ControlNodeId{rename(i)});
    if (i < first || i >= body) continue;
    const auto label = layout.targets[rename(i)];
    Check(label && layout.scopes[label->value] == ForwardScope{wrapper, {rename(i)}});
  }
  ControlQuota verify({});
  VerifyForwardForestLayout(view, roots, forest, verify, exits);
  if (count == 3) {
    const analysis::SemanticBudget budget{};
    auto tight_build = budget;
    tight_build.bytes -= build.Remaining().bytes + 1;
    ControlQuota build_bytes(tight_build);
    Refuses([&] { (void)BuildForwardForestLayout(view, roots, build_bytes, exits); }, ControlError::kResourceLimit);
    auto tight_verify = budget;
    tight_verify.work -= verify.RemainingWork() + 1;
    ControlQuota verify_work(tight_verify);
    Refuses([&] { VerifyForwardForestLayout(view, roots, forest, verify_work, exits); }, ControlError::kWorkLimit);
    auto changed = exits;
    changed.front().anchor = roots[1];
    ControlQuota checked({});
    Refuses([&] { VerifyForwardForestLayout(view, roots, forest, checked, changed); }, ControlError::kInvalidGraph);
    ControlQuota built({});
    Refuses([&] { (void)BuildForwardForestLayout(view, roots, built, changed); }, ControlError::kCrossEntry);
    changed = exits;
    changed.push_back({{rename(first)}, {rename(wrapper)}});
    ControlQuota cycle({});
    Refuses([&] { (void)BuildForwardForestLayout(view, roots, cycle, changed); }, ControlError::kCycle);
    // The first destination is adjacent to the wrapper. It still needs a
    // label because control leaves from inside the nested statement.
    auto missing_label = forest;
    missing_label.layout.scopes.erase(missing_label.layout.scopes.begin());
    missing_label.layout.next_opening.erase(missing_label.layout.next_opening.begin());
    for (auto& label : missing_label.layout.targets) {
      if (label && label->value == 0) label.reset();
      else if (label) --label->value;
    }
    for (auto& label : missing_label.layout.openings) if (label) --label->value;
    for (auto& label : missing_label.layout.next_opening) {
      if (label && label->value == 0) label.reset();
      else if (label) --label->value;
    }
    ControlQuota valid_without_first({});
    VerifyForwardForestLayout(view, roots, missing_label, valid_without_first,
        std::span(exits).first(exits.size() - 1));
    ControlQuota reject_missing_first({});
    Refuses([&] { VerifyForwardForestLayout(view, roots, missing_label, reject_missing_first, exits); },
        ControlError::kInvalidGraph);
    nlohmann::json row{{"nested", true}, {"anchor", rename(wrapper)},
        {"order", nlohmann::json::array()}, {"openings", nlohmann::json::array()},
        {"ends", nlohmann::json::array()},
        {"continuations", {rename(first), rename(first + 1), rename(first + 2)}}};
    for (std::uint32_t i = 0; i < forest.components[0].count; ++i) {
      const auto id = layout.order[i];
      row["order"].push_back(id.value);
      row["ends"].push_back(layout.targets[id.value].has_value());
      auto opened = nlohmann::json::array();
      for (auto label = layout.openings[i]; label; label = layout.next_opening[label->value])
        opened.push_back(layout.scopes[label->value].target.value);
      row["openings"].push_back(std::move(opened));
    }
    std::cout << row << '\n';
  }
  return analysis::SemanticBudget{}.work - build.RemainingWork();
}

enum class ValueLanding { kAfter, kHeader, kInterior };

std::uint64_t ScopedValueRegions(std::uint32_t count, bool reverse, bool split,
    ValueLanding landing = ValueLanding::kAfter) {
  // Three independent nested completions share the surrounding forward
  // suffix. Their sources must keep their own transfer identity.
  const std::uint32_t width = split ? 5 : 4;
  const std::uint32_t anchor = width * count + 1;
  const std::uint32_t last = anchor + 6;
  const auto node = [&](std::uint32_t original) {
    return ControlNodeId{reverse ? last - original : original};
  };
  std::vector<Targets> targets(last + 1);
  targets[node(0).value] = {node(1).value, {}};
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto head = i * width + 1;
    const auto join = head + width - 1;
    targets[node(head).value] = {node(head + 1).value, node(head + 2).value};
    targets[node(head + 1).value] = {node(split ? head + 3 : join).value, {}};
    targets[node(head + 2).value] = {node(join).value, {}};
    if (split) targets[node(head + 3).value] = {node(join).value, {}};
    targets[node(join).value] = {node(head + width).value, {}};
  }
  targets[node(anchor).value] = {node(anchor + 1).value, {}};
  targets[node(anchor + 1).value] = {node(anchor + 2).value, {}};
  targets[node(anchor + 2).value] = {node(anchor + 3).value, {}};
  const auto graph = Graph(targets);
  std::vector<ControlVertex> vertices;
  std::vector<ControlLink> links;
  for (const auto& block : graph.blocks)
    vertices.push_back({{block.first_edge.value}, block.edge_count, BlockTermination(graph, block)});
  for (const auto& edge : graph.edges)
    links.push_back({{edge.source.value}, {edge.target.value}, edge.kind, edge.successor});
  const auto owner = landing == ValueLanding::kAfter ? node(anchor) : node(0);
  vertices[owner.value].prefix = ControlPrefixPlacement::kRegion;
  const std::array roots{node(0), node(anchor + 4), node(anchor + 5), node(anchor + 6)};
  const auto target = [&] {
    switch (landing) {
      case ValueLanding::kAfter: return node(anchor + 1);
      case ValueLanding::kHeader: return node(1);
      case ValueLanding::kInterior: return node(2);
    }
    std::abort();
  }();
  const std::array transfers{
      NestedForwardTransfer{roots[1], {owner, target}},
      NestedForwardTransfer{roots[2], {owner, node(anchor + 2)}},
      NestedForwardTransfer{roots[3], {owner, node(anchor + 3)}}};
  for (const auto& transfer : transfers) vertices[transfer.source.value].termination = ControlTermination::kNormal;
  const ControlGraphView view(ControlProjection{graph.revision, graph.cfg_revision, vertices, links});
  const analysis::SemanticBudget budget{};
  ControlQuota build(budget);
  const auto plan = BuildScopedForwardControl(view, roots, transfers, build);
  Check(plan.forward_regions->entries.size() == roots.size());
  const auto bypass = landing == ValueLanding::kInterior ? 1U : 0U;
  Check(LocalForwardValueRegions(*plan.forward_regions).size() == count - bypass);
  for (std::uint32_t i = bypass; i < count; ++i) {
    const auto head = i * width + 1;
    const auto& branch = plan.nodes[node(head).value];
    Check(branch.arms && branch.arms->taken == ControlId{node(head + 1).value} &&
        branch.arms->fallthrough == ControlId{node(head + 2).value} && branch.next &&
        plan.nodes[branch.next->value].block.value == node(head + width - 1).value);
  }
  ControlQuota verify(budget);
  VerifyScopedForwardControl(view, roots, transfers, plan, verify);
  if (!bypass) {
    auto changed = transfers;
    changed.front().exit.target = node(2);
    ControlQuota check(budget);
    Refuses([&] { VerifyScopedForwardControl(view, roots, changed, plan, check); }, ControlError::kInvalidGraph);
    changed.front().exit.target = node(width);
    ControlQuota join_check(budget);
    Refuses([&] { VerifyScopedForwardControl(view, roots, changed, plan, join_check); }, ControlError::kInvalidGraph);
  }
  return 2 * budget.work - build.RemainingWork() - verify.RemainingWork();
}

std::uint64_t ValueRegions(std::uint32_t count, bool reverse) {
  constexpr std::uint32_t width = 5;
  std::vector<Targets> targets(width * count + 1);
  const auto index = [&](std::uint32_t original) {
    return reverse && original ? static_cast<std::uint32_t>(targets.size()) - original : original;
  };
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto block = i * width;
    targets[index(block)] = {index(block + 1), index(block + 2)};
    targets[index(block + 1)] = {index(block + 3), {}};
    targets[index(block + 2)] = {index(block + 4), {}};
    targets[index(block + 3)] = {index(block + 4), {}};
    targets[index(block + 4)] = {index(block + width), {}};
  }
  auto graph = Graph(targets);
  for (std::uint32_t i = 0; i < count; ++i)
    graph.values.push_back({analysis::PhiDefinition{{index(i * width + 4)}}, {}, {}});
  const analysis::SemanticBudget budget{};
  ControlQuota built(budget);
  const auto plan = BuildForwardControl(graph, built);
  Check(plan.forward_regions && plan.forward_regions->value_regions);
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto block = i * width;
    const auto& branch = plan.nodes[index(block)];
    Check(branch.arms && branch.arms->taken == ControlId{index(block + 1)} &&
        branch.arms->fallthrough == ControlId{index(block + 2)} && branch.next &&
        plan.nodes[branch.next->value].block.value == index(block + 4));
  }
  const auto check = VerifyControlPlan(graph, plan);
  Check(std::holds_alternative<std::uint64_t>(check));
  auto moved = plan;
  moved.nodes.front().next = ControlId{index(2)};
  Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, moved)));
  auto changed = graph;
  changed.edges[changed.blocks[index(4)].first_edge.value].target = {index(1)};
  Check(std::holds_alternative<ControlError>(VerifyControlPlan(changed, plan)));
  return budget.work - built.RemainingWork() + std::get<std::uint64_t>(check);
}

}
int main() {
  DeferredStoreOrdering();
  CaptureScopeOrdering();
  ReadyCorridors();
  NestedLoopForward();
  SharedLoopContinuation();
  std::uint64_t loop_previous=0;
  for(const auto count:{1u,200u,201u,400u,800u}) {
    const auto work=LoopForward(count);if(count==400||count==800)Check(work<3*loop_previous);loop_previous=work;
  }
  (void)LoopForward(1,true);(void)LoopForward(201,true);
  ForestFailures();
  for (const bool reverse : {false, true}) {
    for (const bool split : {false, true}) {
      (void)ScopedValueRegions(2, reverse, split);
      (void)ScopedValueRegions(2, reverse, split, ValueLanding::kHeader);
      (void)ScopedValueRegions(2, reverse, split, ValueLanding::kInterior);
    }
  }
  std::uint64_t previous_scoped = 0;
  for (const auto count : {200U, 201U, 400U, 800U}) {
    const auto work = ScopedValueRegions(count, false, true, ValueLanding::kHeader);
    if (count >= 400) Check(work < 3 * previous_scoped);
    previous_scoped = work;
  }
  std::uint64_t previous_values = 0;
  for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
    const auto work = ValueRegions(count, false);
    (void)ValueRegions(count, true);
    if (count >= 400) Check(work < 3 * previous_values);
    previous_values = work;
  }
  std::uint64_t previous_nested = 0;
  for (const auto count : {1U, 3U, 200U, 201U, 400U, 800U}) {
    const auto work = NestedForwardExits(count, false);
    Check(NestedForwardExits(count, true) == work);
    if (count >= 400) Check(work < 3 * previous_nested);
    previous_nested = work;
  }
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
