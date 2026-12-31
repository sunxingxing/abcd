// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/forward_layout.h"
#include "../../../src/source/control_region_interval.h"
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
    // Execute the proposed lexical tree, including implicit fallthrough
    // from structured arms. Never consult CFG targets to choose a join.
    struct Join { ControlId next; std::size_t depth; };
    std::vector<Join> joins;
    while(cursor || !active.empty() || !joins.empty()) {
      Check(++steps<=plan.nodes.size()*3);
      // A label inside a guard finishes before the guard itself.
      if (!cursor && !joins.empty() && joins.back().depth == active.size()) {
        cursor = joins.back().next;
        joins.pop_back();
      }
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
          if(std::holds_alternative<analysis::ValueReturn>(terminal) || std::holds_alternative<analysis::ValueThrow>(terminal)) {
            // Abrupt completion bypasses every enclosing guard follow.
            joins.clear();
            break;
          }
          cursor=node.next;continue;
        }
        const auto successor=choose(node.block.value,block.edge_count);
        actual_edges.push_back(block.first_edge.value+successor);
        auto arm=node.arms?(successor?node.arms->fallthrough:node.arms->taken):std::nullopt;
        if (node.decision && node.decision->evaluate_on_taken == (successor == 0)) {
          Check(!arm);
          arm = node.decision->evaluate;
        }
        if (arm && node.next && !std::holds_alternative<RegionTransfer>(plan.nodes[arm->value].synthetic))
          joins.push_back({*node.next,active.size()});
        cursor=arm?arm:node.next;
      }
    }
    Check(joins.empty());
    Check(actual_nodes==expected_nodes && actual_edges==expected_edges);
  }
}
void VerifyPlan(analysis::ValueProgram graph) {
  const auto plan=BuildForwardControl(graph);
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
  ExecutePlan(graph,plan);
  VerifyForwardControl(graph,plan);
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

    const auto plan = BuildForwardControlView(view, {&entry, 1});
    VerifyForwardControlView(view, {&entry, 1}, plan);
    ExecutePlan(graph, plan);
    const auto& order = plan.forward_regions->layout.order;
    const auto position = [&](unsigned id) { return std::ranges::find(order, ControlNodeId{id}); };
    for (const auto read : {4U, 5U, 6U}) Check((position(read) < position(2)) == store);
    Check(position(7) > position(2) && position(7) > position(6));
  }
}
void DeferredStoreJoin() {
  // Both arms can exit, but only one enters the declaration. Completing
  // the second predecessor of the exit must not close the read's scope.
  const ControlNodeId entry{0};
  for (bool split : {false, true}) for (bool reverse : {false, true}) {
    std::vector<Targets> targets{{4, 1}, {2, {}}, {4, 3}, {}, {}};
    if (reverse) std::swap(targets[2][0], targets[2][1]);
    if (split) {
      targets[1][0] = 5;
      targets.push_back({2, {}});
    }
    const auto graph = Graph(targets);
    const ControlGraphView original(graph);
    std::vector<ControlVertex> vertices;
    std::vector<ControlLink> arcs;
    for (std::uint32_t n = 0; n < graph.blocks.size(); ++n) vertices.push_back(original.Node({n}));
    for (std::uint32_t e = 0; e < graph.edges.size(); ++e) arcs.push_back(original.Arc({e}));
    vertices[1].lexical_store = true;
    const ControlGraphView view(ControlProjection{graph.revision, graph.cfg_revision, vertices, arcs});
    const auto plan = BuildForwardControlView(view, {&entry, 1});
    VerifyForwardControlView(view, {&entry, 1}, plan);
    ExecutePlan(graph, plan);
    const auto& layout = plan.forward_regions->layout;
    const auto position = [&](ControlNodeId id) { return std::ranges::find(layout.order, id) - layout.order.begin(); };
    Check(position({1}) < position({3}));
    for (const auto& scope : layout.scopes) {
      if (scope.first <= position({1}) && position({1}) < position(scope.target))
        Check(position({3}) < position(scope.target));
    }
  }
}
void CheckCaptureCoverage(const ForwardLayout& layout, unsigned declaration, unsigned capture) {
  std::vector<std::size_t> position(layout.order.size());
  for (std::size_t i = 0; i < layout.order.size(); ++i) position[layout.order[i].value] = i;
  Check(position[capture] < position[declaration]);
  for (const auto& region : layout.scopes)
    if (region.first <= position[declaration] && position[declaration] < position[region.target.value])
      Check(region.first <= position[capture]);
}
void UnlabelledDeclaration() {
  // In a straight sequence the intermediate binding at 1 must remain
  // visible at 3, even when the closure at 0 needs the declaration at 2.
  const std::array roots{ControlNodeId{0}};
  const analysis::WorkBlockId sites[]{{0}};
  const ForwardCaptureScopeDemand demand{{2}, sites};
  for (const bool skip : {false, true}) {
    const auto graph = skip ? Graph({{1,{}},{2,3},{3,{}},{}}) : Graph({{1,{}},{2,{}},{3,{}},{}});
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view, roots, {}, demand);
    VerifyForwardControlView(view, roots, plan);
    ExecutePlan(graph, plan);
    const auto& layout = plan.forward_regions->layout;
    Check(!layout.targets[2]);
    if (skip) {
      // A real transfer can skip the declaration. Its block still has to
      // enclose the closure, even without a separate declaration label.
      const auto landing = layout.targets[3];
      Check(landing && layout.scopes[landing->value].first == 0);
    } else Check(layout.scopes.empty());
  }
}
void CaptureScopeOrdering() {
  const auto graph = Graph({{1, 2}, {4, {}}, {3, {}}, {4, {}}, {}});
  const ControlGraphView view(graph);
  const ControlNodeId entry{0};
  const analysis::WorkBlockId captures[]{{3}, {2}};
  const ForwardCaptureScopeDemand demand{{1}, captures};

  const auto plan = BuildForwardControlView(view, {&entry, 1}, {}, demand);
  const auto& layout = plan.forward_regions->layout;
  const auto& order = layout.order;
  const auto declaration = std::ranges::find(order, ControlNodeId{1});
  Check(std::ranges::find(order, ControlNodeId{3}) < declaration);
  Check(std::ranges::find(order, ControlNodeId{2}) < declaration);
  Check(layout.targets[1].has_value());
  Check(layout.scopes[layout.targets[1]->value].first <= std::ranges::find(order, ControlNodeId{2}) - order.begin());
  Check(plan.edges.size() == graph.edges.size());
  VerifyForwardControlView(view, {&entry, 1}, plan);
  ExecutePlan(graph, plan);

  // An original path from declaration to capture must never be reversed.
  const analysis::WorkBlockId conflicting[]{{3}, {4}};

  Refuses([&] {
    (void)BuildForwardControlView(view, {&entry, 1}, {}, ForwardCaptureScopeDemand{{1}, conflicting});
  }, ControlError::kCycle);

  const auto arms = Graph({{1, 2}, {6, {}}, {3, 4}, {5, {}}, {5, {}}, {6, {}}, {}});
  const ControlGraphView arm_view(arms);
  const analysis::WorkBlockId sibling_captures[]{{2}, {3}, {4}};

  const auto sibling = BuildForwardControlView(arm_view, {&entry, 1}, {},
      ForwardCaptureScopeDemand{{1}, sibling_captures});
  const auto& sibling_order = sibling.forward_regions->layout.order;
  for (const auto capture : sibling_captures)
    Check(std::ranges::find(sibling_order, ControlNodeId{capture.value}) < std::ranges::find(sibling_order, ControlNodeId{1}));
  VerifyForwardControlView(arm_view, {&entry, 1}, sibling);
  ExecutePlan(arms, sibling);

  // The arm-local diamond maps 2 to its header and 5 to its exclusive
  // continuation. A capture inside a hidden block must force the flat
  // layout; a capture at either retained endpoint must not.
  const analysis::WorkBlockId retained[]{{2}, {5}};
  for (bool hidden : {false, true}) {
    const auto sites = hidden ? std::span<const analysis::WorkBlockId>{sibling_captures}
                              : std::span<const analysis::WorkBlockId>{retained};
    const auto scoped = BuildScopedForwardControl(arm_view, {&entry, 1}, {},
        {.capture = ForwardCaptureScopeDemand{{1}, sites}});
    VerifyScopedForwardControl(arm_view, {&entry, 1}, {}, scoped);
    ExecutePlan(arms, scoped);
    const auto regions = LocalForwardValueRegions(*scoped.forward_regions);
    Check(regions.size() == (hidden ? 0U : 1U));
    if (!hidden) {
      Check(regions.front().blocks.front() == ControlNodeId{2});
      Check(regions.front().blocks.back() == ControlNodeId{5});
    }
  }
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

  const auto layout=BuildForwardLayout(view,{0});
  Check(BuildForwardLayout(view,{0})==layout);
  VerifyForwardLayout(view,{0},layout);
  const auto reject=[&](const ForwardLayout& bad){Refuses([&]{VerifyForwardLayout(view,{0},bad);},ControlError::kInvalidGraph);};
  if(layout.order.size()>1){auto bad=layout;bad.order[1]=bad.order[0];reject(bad);}
  if(!layout.scopes.empty()) {
    auto bad=layout;bad.scopes[0].first=static_cast<std::uint32_t>(targets.size());reject(bad);
    bad=layout;bad.targets[bad.scopes[0].target.value].reset();reject(bad);
    bad=layout;bad.next_opening[0]=ForwardScopeId{0};reject(bad);
  }
  nlohmann::json output{{"order",nlohmann::json::array()},{"scopes",nlohmann::json::array()},
      {"targets",nlohmann::json::array()},{"openings",nlohmann::json::array()},
      {"edges",nlohmann::json::array()}};
  for(const auto id:layout.order)output["order"].push_back(id.value);
  for (const auto& guard : layout.guards) output["closedArms"].push_back({guard.first,guard.end});
  if (!layout.decisions.empty() || !layout.guards.empty()) {
    const std::array roots{ControlNodeId{0}};
    const auto direct = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,direct);
    Check(direct.forward_regions->layout == layout);
    std::vector<bool> local(layout.order.size());
    for (const auto& join : layout.local_joins) {
      local[join.first] = true;
      output["local"].push_back({layout.order[join.first].value,layout.order[join.end].value});
    }
    for (const auto& tree : layout.decisions) {
      output["trees"].push_back({tree.first,tree.end});
      if (tree.resumes) output["joins"].push_back({tree.first,layout.order[tree.end].value});
      for (auto i = tree.first; i < tree.end; ++i) {
        const auto id = layout.order[i].value;
        const auto& node = direct.nodes[id];
        if (!local[i] && (!tree.resumes || i != tree.first) && node.arms && node.next) output["guards"].push_back({id,node.next->value});
      }
    }
  }
  for(const auto& scope:layout.scopes)output["scopes"].push_back({scope.first,scope.target.value});
  for(const auto target:layout.targets)output["targets"].push_back(target?nlohmann::json(target->value):nlohmann::json{});
  for(const auto head:layout.openings){auto list=nlohmann::json::array();for(auto id=head;id;id=layout.next_opening[id->value])list.push_back(id->value);output["openings"].push_back(list);}
  for(const auto& block:graph.blocks){auto list=nlohmann::json::array();for(std::uint32_t i=0;i<block.edge_count;++i){const auto e=block.first_edge.value+i;list.push_back({e,graph.edges[e].target.value});}output["edges"].push_back(list);}
  std::cout<<output<<'\n';
  return layout.order.size();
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

  const auto forest=BuildForwardForestLayout(view,roots);
  VerifyForwardForestLayout(view,roots,forest);
  Check(forest.components.size()==count);
  for(std::uint32_t c=0;c<count;++c) {
    const auto& part=forest.components[c];Check(part.entry==roots[c] && part.first==c*width && part.count==width);
    for(std::uint32_t i=part.first;i<part.first+part.count;++i)
      Check(rename(forest.layout.order[i].value)/width==c);
  }
  Check(BuildForwardForestLayout(view,roots)==forest);
  VerifyForwardForestLayout(view,roots,forest);
  const auto reject=[&](const ForwardForestLayout& bad){Refuses([&]{VerifyForwardForestLayout(view,roots,bad);},ControlError::kInvalidGraph);};
  {auto bad=forest;++bad.transfer_count;reject(bad);}
  {auto bad=forest;--bad.components[0].count;reject(bad);}
  {auto bad=forest;bad.components[0].entry={rename(1)};reject(bad);}
  if(count>1) {
    auto bad=forest;std::swap(bad.layout.order[1],bad.layout.order[width+1]);reject(bad);
    bad=forest;++bad.components[0].count;++bad.components[1].first;--bad.components[1].count;reject(bad);
    bad=forest;const auto scope=bad.layout.openings[0];Check(scope.has_value());
    bad.layout.scopes[scope->value].target=roots[1];reject(bad);
  }

  const auto plan=BuildForwardControlView(view,roots);
  VerifyForwardControlView(view,roots,plan);
  Check(plan.forward_regions->entries.size()==roots.size());
  for(std::uint32_t c=0;c<count;++c)ExecutePlan(graph,plan,roots[c].value,plan.forward_regions->entries[c]);
  const auto reject_control=[&](const ControlPlan& bad){Refuses([&]{VerifyForwardControlView(view,roots,bad);},ControlError::kInvalidGraph);};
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
  return forest.layout.order.size();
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
  const auto graph=Graph(targets);
  ControlPlan plan;
  try{plan=BuildLoopForwardControl(graph);}catch(ControlError e){std::cerr<<"loop build "<<unsigned(e)<<'\n';throw;}
  try{VerifyLoopForwardControl(graph,plan);}catch(ControlError e){std::cerr<<"loop verify "<<unsigned(e)<<'\n';throw;}
  Check(plan.loops.size()==count && plan.forward_regions->entries.size()==count+1);
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
  const auto reject=[&](const ControlPlan& bad){Refuses([&]{VerifyLoopForwardControl(graph,bad);},ControlError::kInvalidGraph);};
  {auto bad=plan;bad.loops[0].body={bad.loops[0].header.value};reject(bad);}
  {auto bad=plan;bad.nodes[plan.loops[0].wrapper.value].block=analysis::WorkBlockId{static_cast<std::uint32_t>((plan.loops[0].header.value+1)%graph.blocks.size())};reject(bad);}
  {auto bad=plan;bad.edges[0].owner={1};reject(bad);}
  for(std::size_t i=0;i<plan.forward_regions->regions.size();++i)if(!plan.forward_regions->regions[i].prefix) {
    auto bad=plan;auto regions=std::make_shared<ForwardRegions>(*plan.forward_regions);
    regions->regions[i].prefix=plan.loops[0].header;bad.forward_regions=regions;reject(bad);break;
  }
  return graph.edges.size();
}

void NestedLoopForward() {
  const auto graph=Graph({{1,6},{2,4},{3,5},{2,{}},{5,{}},{0,{}},{}});
  const auto plan=BuildLoopForwardControl(graph);
  Check(plan.loops.size()==2 && std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
  bool mapped=false;
  for(std::uint32_t i=0;i<plan.nodes.size();++i)if(const auto* port=std::get_if<RegionTransfer>(&plan.nodes[i].synthetic))
    if(const auto* loop=std::get_if<LoopId>(&port->source)) {
      mapped=true;auto bad=plan;std::get<RegionTransfer>(bad.nodes[i].synthetic).source=LoopId{static_cast<std::uint32_t>(1-loop->value)};
      Refuses([&]{VerifyLoopForwardControl(graph,bad);},ControlError::kInvalidGraph);
    }
  Check(mapped);
  const auto forever=Graph({{1,{}},{0,{}}});
  const auto no_exit=BuildLoopForwardControl(forever);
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

    const auto plan = BuildLoopForwardControl(graph);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, plan)));
    Check(plan.loops.size() == count + 1);
    const auto current = std::ranges::find_if(plan.loops, [](const auto& loop) {
      return loop.header.value == outer;
    });
    Check(current != plan.loops.end() && current->exit == analysis::WorkBlockId{shared});
    if (count == 2) {
      auto changed = plan;
      changed.loops[current - plan.loops.begin()].exit = analysis::WorkBlockId{finished};

      Refuses([&] { VerifyLoopForwardControl(graph, changed); }, ControlError::kInvalidGraph);
    }
  }
}

void ForestFailures() {
  const auto shared=Graph({{2,{}},{2,{}},{}});const std::array<ControlNodeId,2> roots{{{0},{1}}};
  Refuses([&]{(void)BuildForwardForestLayout(ControlGraphView(shared),roots);},ControlError::kCrossEntry);
  const auto separate=Graph({{2,{}},{},{}});
  const auto isolated=BuildForwardForestLayout(ControlGraphView(separate),roots);
  Refuses([&]{VerifyForwardForestLayout(ControlGraphView(shared),roots,isolated);},ControlError::kInvalidGraph);
  const auto independent=Graph({{}, {}});
  const std::array<ControlNodeId,2> repeated{{{0},{0}}};
  Refuses([&]{(void)BuildForwardForestLayout(ControlGraphView(independent),repeated);},ControlError::kInvalidGraph);
  const auto cycle=Graph({{}, {2,{}},{1,{}}});
  Refuses([&]{(void)BuildForwardForestLayout(ControlGraphView(cycle),roots);},ControlError::kCycle);
}

void PrivateCompletionPlacement() {
  // 0 branches to 1 and 2. Only 1 enters 3, whereas 4 is a shared join.
  // Normal ports must retain their order even with the same graph shape.
  auto graph = Graph({{1, 2}, {4, 3}, {4, {}}, {}, {}});
  auto& leaf = graph.ops[graph.blocks[3].first_op.value];
  leaf.operation = analysis::ValueNop{};
  const auto baseline = BuildForwardLayout(ControlGraphView(graph), {0});
  Check(baseline.order[2].value == 2 && baseline.targets[3]);
  VerifyForwardLayout(ControlGraphView(graph), {0}, baseline);
  for (bool throws : {false, true}) {
    leaf.operation = throws ? analysis::ValueOperation{analysis::ValueThrow{}} :
                              analysis::ValueOperation{analysis::ValueReturn{}};
    const ControlGraphView view(graph);
    const auto layout = BuildForwardLayout(view, {0});
    Check(layout.order[2].value == 3 && !layout.targets[3]);
    Check(layout.scopes.empty() && layout.decisions == std::vector<ForwardDecisionRegion>{{0,4,true}});
    Check(layout.order[4] == ControlNodeId{4});
    VerifyForwardLayout(view, {0}, layout);
    const ControlNodeId root{0};
    const auto plan = BuildForwardControlView(view, {&root, 1});
    VerifyForwardControlView(view, {&root, 1}, plan);
    ExecutePlan(graph, plan);
  }
}

void PrivateCompletionCorridors() {
  const auto check = [](const analysis::ValueProgram& graph, bool private_arm,
                        std::size_t after_test = 2) {
    const ControlGraphView view(graph);
    const ControlNodeId entry{0};
    const auto plan = BuildForwardControlView(view, {&entry, 1});
    VerifyForwardControlView(view, {&entry, 1}, plan);
    const auto& layout = plan.forward_regions->layout;
    if (private_arm) {
      Check(layout.order[2].value == 3 && layout.order[3].value == 5 && layout.order[4].value == 6);
      Check(!layout.targets[3] && !layout.targets[5] && !layout.targets[6]);
    } else {
      Check(layout.order[after_test].value == 2 && layout.targets[3]);
    }
    ExecutePlan(graph, plan);
  };
  check(Graph({{1, 2}, {4, 3}, {4, {}}, {5, {}}, {}, {6, {}}, {}}), true);
  // Neither corridor is private in isolation. The enclosing region
  // nevertheless owns all three entries to the common tail.
  const auto joined = Graph({{1, 2}, {4, 3}, {5, {}}, {5, {}}, {5, {}}, {}});
  const ControlGraphView view(joined);
  const std::array roots{ControlNodeId{0}};
  const auto plan = BuildForwardControlView(view,roots);
  VerifyForwardControlView(view,roots,plan);
  ExecutePlan(joined,plan);
  const auto& layout = plan.forward_regions->layout;
  Check(layout.scopes.empty() && layout.decisions == std::vector<ForwardDecisionRegion>{{0,5,true}});
  Check(plan.nodes[0].next == ControlId{5} && !plan.nodes[1].next);
  // Node 5 already saw the entry edge. Its one outstanding edge from 3
  // cannot make it a private completion. Node 2 waits behind node 1.
  check(Graph({{5, 6}, {4, 3}, {4, {}}, {5, {}}, {}, {}, {1, 2}}), false, 3);
}

void PrivateTerminalTrees() {
  // 2 waits while 1 selects a complete conditional subtree at 3.
  // Neither 4 nor its other predecessor 2 may move into that subtree.
  for (unsigned mask = 0; mask < 8; ++mask) {
    std::vector<Targets> edges{{1,2},{4,3},{4,{}},{5,6},{},{7,8},{},{},{}};
    for (unsigned i = 0; i < 3; ++i)
      if (mask & (1U << i)) std::swap(edges[2*i+1][0],edges[2*i+1][1]);
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const std::array roots{ControlNodeId{0}};
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.order[2].value == 3 && !layout.targets[3]);
    Check(layout.order[7].value == 2 && layout.order[8].value == 4);
    Check(layout.scopes.empty() && layout.decisions.size() == 1);
    Check(layout.decisions.front() == ForwardDecisionRegion{0,8,true});
    Check(plan.nodes[0].next == ControlId{4} && plan.nodes[2].next == std::nullopt);
    for (unsigned id : {3U,5U}) {
      const auto& row = plan.nodes[id];
      Check(row.arms && row.next == (id == 3 ? std::optional{ControlId{5}} : std::nullopt));
      Check((row.arms->taken ? row.arms->taken : row.next) == ControlId{*edges[id][0]} &&
            (row.arms->fallthrough ? row.arms->fallthrough : row.next) == ControlId{*edges[id][1]});
      auto bad = plan;
      std::swap(bad.nodes[id].arms->taken,bad.nodes[id].arms->fallthrough);
      Refuses([&]{VerifyForwardControlView(view,roots,bad);},ControlError::kInvalidGraph);
      bad = plan;
      bad.nodes[id].next = ControlId{2};
      Refuses([&]{VerifyForwardControlView(view,roots,bad);},ControlError::kInvalidGraph);
    }
    for (const auto invalid : {ForwardDecisionRegion{1,7},ForwardDecisionRegion{2,6},
                               ForwardDecisionRegion{2,8},ForwardDecisionRegion{2,10}}) {
      auto bad = layout;
      bad.decisions.front() = invalid;
      Refuses([&]{VerifyForwardLayout(view,{0},bad);},ControlError::kInvalidGraph);
    }
    std::vector<ControlVertex> nodes;
    std::vector<ControlLink> arcs;
    for (unsigned i = 0; i < view.NodeCount(); ++i) nodes.push_back(view.Node({i}));
    for (unsigned i = 0; i < view.ArcCount(); ++i) arcs.push_back(view.Arc({i}));
    for (unsigned barrier = 0; barrier < 8; ++barrier) {
      nodes[8] = view.Node({8});
      switch (barrier) {
        case 0: nodes[8].MarkAbrupt(AbruptKind::kThrow); break;
        case 1: nodes[8].MarkAbrupt(AbruptKind::kBreak); break;
        case 2: nodes[8].termination = ControlTermination::kNormal; break;
        case 3: nodes[8].completion = ControlCompletion::kPreserving; break;
        case 4: nodes[8].acquires_iterator = true; break;
        case 5: nodes[8].lexical_store = true; break;
        case 6: nodes[8].try_transfer = true; break;
        case 7: nodes[8].prefix = ControlPrefixPlacement::kExcluded; break;
      }
      const ControlGraphView projection(ControlProjection{graph.revision, graph.cfg_revision, nodes, arcs});
      const auto actual = BuildForwardForestLayout(projection, roots);
      VerifyForwardForestLayout(projection,roots,actual);
      Check(actual.layout.order[2].value == (barrier ? 2U : 3U));
      Check(actual.layout.targets[3].has_value() == bool(barrier));
    }
    // A physical entry through a different path invalidates the
    // enclosing proof even if the other arm is an ordinary return.
    edges[2] = {4,8};
    const auto shared = Graph(edges);
    const ControlGraphView shared_view(shared);
    const auto retained = BuildForwardControlView(shared_view,roots);
    VerifyForwardControlView(shared_view,roots,retained);
    ExecutePlan(shared,retained);
    Check(retained.forward_regions->layout.order[2].value == 2);
  }
}

void ProjectedCompletionPreference() {
  // A straight projected return is already a usable guard. Moving it
  // in front of the pending sibling would divide the sibling's suffix.
  const auto check = [](const analysis::ValueProgram& graph, const auto& roots, bool branches) {
    const ControlGraphView source(graph);
    std::vector<ControlVertex> nodes;
    std::vector<ControlLink> links;
    for (std::uint32_t i = 0; i < source.NodeCount(); ++i) nodes.push_back(source.Node({i}));
    for (std::uint32_t i = 0; i < source.ArcCount(); ++i) links.push_back(source.Arc({i}));
    const ControlGraphView projected(ControlProjection{graph.revision,graph.cfg_revision,nodes,links});
    const auto plan = BuildForwardControlView(projected,roots);
    VerifyForwardControlView(projected,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    if (roots.size() == 1) {
      Check(layout.order[2] == ControlNodeId{2} && layout.targets[3]);
      return;
    }
    if (branches) {
      Check(!layout.decisions.empty() && layout.decisions.front() == ForwardDecisionRegion{0,4,true});
    } else {
      Check(layout.decisions.empty() && layout.targets[4]);
      for (auto kind : {AbruptKind::kContinue,AbruptKind::kBreak,AbruptKind::kThrow}) {
        auto changed = nodes;
        changed[5].MarkAbrupt(kind);
        const ControlGraphView alternative(ControlProjection{graph.revision,graph.cfg_revision,changed,links});
        const auto other = BuildForwardControlView(alternative,roots);
        VerifyForwardControlView(alternative,roots,other);
        Check(other.forward_regions->layout.decisions.empty());
      }
    }
  };
  check(Graph({{1,2},{4,3},{4,{}},{},{}}),std::array{ControlNodeId{0}},false);
  // The extra root models a distinct handler or loop activation. A
  // straight tail to a transfer and a tail to another test differ only
  // at the end of the corridor.
  check(Graph({{1,4},{2,3},{4,{}},{4,{}},{5,{}},{},{}}),
        std::array{ControlNodeId{0},ControlNodeId{6}},false);
  check(Graph({{1,4},{2,3},{4,{}},{4,{}},{5,{}},{6,7},{},{},{}}),
        std::array{ControlNodeId{0},ControlNodeId{8}},true);
}

void ProjectedDecisionLanding() {
  // A private fork and a straight sibling converge before the next
  // decision. A different activation does not own any of these edges.
  for (unsigned mask = 0; mask < 8; ++mask) {
    std::vector<Targets> targets{{1,2},{3,4},{5,{}},{5,{}},{5,{}},{6,7},{},{},{}};
    if (mask & 1) std::swap(targets[0][0],targets[0][1]);
    if (mask & 2) std::swap(targets[1][0],targets[1][1]);
    const auto check = [&](bool protected_stop, bool outside) {
      const auto graph = Graph(targets);
      const ControlGraphView physical(graph);
      std::vector<ControlVertex> nodes;
      std::vector<ControlLink> links;
      for (unsigned i = 0; i < physical.NodeCount(); ++i) nodes.push_back(physical.Node({i}));
      for (unsigned i = 0; i < physical.ArcCount(); ++i) links.push_back(physical.Arc({i}));
      if (protected_stop) nodes[5].completion = ControlCompletion::kAfterClose;
      const ControlGraphView view(ControlProjection{graph.revision,graph.cfg_revision,nodes,links});
      std::array roots{ControlNodeId{outside ? 9U : 0U},ControlNodeId{8}};
      if (mask & 4) std::swap(roots[0],roots[1]);
      const auto plan = BuildForwardControlView(view,roots);
      VerifyForwardControlView(view,roots,plan);
      const auto& regions = *plan.forward_regions;
      for (unsigned i = 0; i < roots.size(); ++i)
        ExecutePlan(graph,plan,roots[i].value,regions.entries[i]);
      if (!protected_stop && !outside) {
        Check(regions.layout.scopes.empty());
        Check(plan.nodes[0].arms && plan.nodes[0].next == ControlId{5});
      } else {
        // The cut must not drain either arm ahead of its FIFO sibling.
        const auto base = regions.components[(mask & 4) ? 1 : 0].first;
        Check(regions.layout.order[base + (outside ? 3 : 2)].value == *targets[0][1]);
      }
    };
    check(false,false);
    check(true,false);
    targets.push_back({0,5});
    check(false,true);
  }
}

void ProjectedSharedCut() {
  for (unsigned mask = 0; mask < 32; ++mask) {
    // Both tests follow a private evaluation prefix. Each contributes
    // either two normal paths or one path and one abrupt completion.
    std::vector<Targets> edges{{1,2},{3,{}},{4,{}},{5,6},{7,8},
                               {9,{}},{9,{}},{9,{}},{9,{}},{}};
    if (mask & 1) std::swap(edges[0][0],edges[0][1]);
    if (mask & 2) std::swap(edges[3][0],edges[3][1]);
    if (mask & 4) std::swap(edges[4][0],edges[4][1]);
    if (mask & 8) edges[6] = {};
    if (mask & 16) edges[8] = {};
    const auto project = [&](const auto& graph, unsigned root, bool barrier) {
      const ControlGraphView source(graph);
      std::vector<ControlVertex> nodes;
      std::vector<ControlLink> links;
      for (unsigned i = 0; i < source.NodeCount(); ++i) nodes.push_back(source.Node({i}));
      for (unsigned i = 0; i < source.ArcCount(); ++i) links.push_back(source.Arc({i}));
      if (barrier) nodes[9].completion = ControlCompletion::kAfterClose;
      const ControlGraphView view(ControlProjection{graph.revision,graph.cfg_revision,nodes,links});
      const std::array roots{ControlNodeId{root}};
      const auto plan = BuildForwardControlView(view,roots);
      VerifyForwardControlView(view,roots,plan);
      ExecutePlan(graph,plan,root);
      const auto& layout = plan.forward_regions->layout;
      if (barrier || root) {
        // A prior arrival is still part of the original census.
        // Neither it nor a cleanup boundary may be consumed locally.
        Check(layout.order[root ? 4 : 3].value == *edges[0][1]);
      } else {
        Check(layout.scopes.empty() && layout.order[5].value == *edges[0][1]);
        Check(layout.decisions == std::vector<ForwardDecisionRegion>{{0,9,true}});
        Check(plan.nodes[0].next == ControlId{9});
      }
    };
    const auto graph = Graph(edges);
    project(graph,0,false);
    if (mask < 8) {
      project(graph,0,true);
      edges.push_back({0,9});
      project(Graph(edges),10,false);
    }
  }
}

void PrivateFanIn() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 8; ++mask) {
    // FIFO would visit both forks before either fork's leaves. There
    // are four original landing edges but only one continuation.
    std::vector<Targets> edges{{1,2},{3,4},{5,6},{7,{}},{7,{}},{7,{}},{7,{}},{}};
    for (unsigned i = 0; i < 3; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.scopes.empty() && layout.decisions == std::vector<ForwardDecisionRegion>{{0,7,true}});
    Check(layout.order[1].value == *edges[0][0] && layout.order[4].value == *edges[0][1]);
    Check(plan.nodes[0].next == ControlId{7});
    for (unsigned pin : {3U,7U}) {
      std::array<std::uint8_t,8> pinned{};
      pinned[pin] = 1;
      const auto constrained = BuildForwardControlView(view,roots,{},{},{},pinned);
      VerifyForwardControlView(view,roots,constrained);
      ExecutePlan(graph,constrained);
      Check(constrained.forward_regions->layout.order[2].value == *edges[0][1]);
    }

    // A second destination prevents grouping even when it is also
    // shared. The original physical edges must still be visited once.
    edges.push_back({});
    edges[4][0] = edges[6][0] = 8;
    const auto split = Graph(edges);
    const ControlGraphView other(split);
    const auto retained = BuildForwardControlView(other,roots);
    VerifyForwardControlView(other,roots,retained);
    ExecutePlan(split,retained);
    Check(retained.forward_regions->layout.order[2].value == *edges[0][1]);
  }
}

void NestedPrivateLandings() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 8; ++mask) {
    // Both prefixes lead to private diamonds, each with one direct
    // edge to its local continuation. Only 9 is shared across arms.
    std::vector<Targets> edges{{1,2},{3,{}},{4,{}},{5,6},{7,8},
                               {6,{}},{9,{}},{8,{}},{9,{}},{}};
    unsigned bit = 1;
    for (unsigned i : {0U,3U,4U}) {
      if (mask & bit) std::swap(edges[i][0],edges[i][1]);
      bit <<= 1;
    }
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.scopes.empty() && layout.decisions == std::vector<ForwardDecisionRegion>{{0,9,true}});
    Check(layout.local_joins == std::vector<ForwardLocalJoin>{{2,4},{6,8}});
    Check(layout.order[1].value == *edges[0][0] && layout.order[5].value == *edges[0][1]);

    // A pinned join cannot be absorbed through either prefix.
    std::array<std::uint8_t,10> pinned{};
    pinned[6] = 1;
    const auto blocked = BuildForwardControlView(view,roots,{},{},{},pinned);
    VerifyForwardControlView(view,roots,blocked);
    ExecutePlan(graph,blocked);
    Check(blocked.forward_regions->layout.order[3].value == *edges[0][1]);
  }
}

void DeferredPrivateLanding() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 32; ++mask) {
    // Both inputs to 6 can be ready while the abrupt leaf 7 is
    // pending. The private continuation must follow 7 in either arm.
    std::vector<Targets> edges{{1,2},{3,4},{8,9},{6,{}},{5,7},{6,{}},
                               {10,{}},{},{10,{}},{10,{}},{}};
    unsigned bit = 1;
    for (unsigned i : {0U,1U,2U,4U}) {
      if (mask & bit) std::swap(edges[i][0],edges[i][1]);
      bit <<= 1;
    }
    auto graph = Graph(edges);
    if (mask & 16) graph.ops[7].operation = analysis::ValueThrow{};
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    const unsigned fork = mask & 1 ? 4 : 1;
    Check(layout.scopes.empty() && layout.decisions == std::vector<ForwardDecisionRegion>{{0,10,true}});
    Check(layout.local_joins == std::vector<ForwardLocalJoin>{{fork,fork+5}});
    Check(layout.order[fork+5] == ControlNodeId{6} && !plan.nodes[7].next);

    // The other arm can enter 6 directly. The first fork then owns
    // only two of its three inputs and cannot reserve it locally.
    edges[8][0] = 6;
    const auto shared = Graph(edges);
    const ControlGraphView outside(shared);
    const auto retained = BuildForwardControlView(outside,roots);
    VerifyForwardControlView(outside,roots,retained);
    ExecutePlan(shared,retained);
    const auto& original = retained.forward_regions->layout;
    Check(original.order[2].value == *edges[0][1]);
  }
}

void SharedLandingWithEarlierEntry() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 32; ++mask) {
    // One earlier edge already reaches 8. The two forks at 2 and 3
    // own all remaining normal contributions, but never the first one.
    std::vector<Targets> edges{{1,8},{2,3},{4,5},{6,7},{8,{}},{8,{}},{8,{}},{8,{}},{}};
    for (unsigned i = 0; i < 4; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    if (mask & 16) edges[7] = {};
    auto graph = Graph(edges);
    if (mask & 16) graph.ops[7].operation = analysis::ValueThrow{};
    const ControlGraphView view(graph);
    for (bool pin : {false,true}) {
      std::array<std::uint8_t,9> pinned{};
      pinned[0] = pin;
      const auto plan = BuildForwardControlView(view,roots,{},{},{},pinned);
      VerifyForwardControlView(view,roots,plan);
      ExecutePlan(graph,plan);
      const auto& layout = plan.forward_regions->layout;
      Check(layout.decisions == std::vector<ForwardDecisionRegion>{{pin ? 1U : 0U,8,true}});
      Check(layout.order[2].value == *edges[1][0] && layout.order[5].value == *edges[1][1]);
      if (pin) {
        Check(layout.scopes == std::vector<ForwardScope>{{0,{8}}} && layout.targets[8]);
        Check(!plan.nodes[1].next);
        auto forged = plan;
        forged.nodes[1].next = ControlId{8};
        Refuses([&]{VerifyForwardControlView(view,roots,forged);},ControlError::kInvalidGraph);
      } else {
        Check(layout.scopes.empty() && plan.nodes[0].next == ControlId{8});
      }
    }
  }
}

void DirectOpenCut() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 32; ++mask) {
    // The direct edge from 1 may make 5 ready before either leaf.
    // A normal edge through 3 is another contribution to the same cut.
    std::vector<Targets> edges{{1,5},{2,5},{3,4},{},{},{}};
    if (mask & 8) edges[3] = {5,{}};
    for (unsigned i = 0; i < 3; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    auto graph = Graph(edges);
    if (mask & 16) graph.ops[4].operation = analysis::ValueThrow{};
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.order.back() == ControlNodeId{5} && layout.scopes.empty());
    Check(layout.decisions == std::vector<ForwardDecisionRegion>{{0,5,true}});
    Check(plan.nodes[0].next == ControlId{5} && !plan.nodes[4].next);

    // An outside entry to the opposite arm prevents local ownership.
    edges[0][mask & 1 ? 0 : 1] = 4;
    const auto shared = Graph(edges);
    const ControlGraphView changed(shared);
    const auto retained = BuildForwardControlView(changed,roots);
    VerifyForwardControlView(changed,roots,retained);
    ExecutePlan(shared,retained);
  }
}

void LocalJoinEntryOwnership() {
  // The sibling of fork 1 can remain pending across its private join.
  ForwardLayout layout;
  layout.order = {{0},{1},{3},{4},{5},{2}};
  layout.targets.resize(6);
  layout.openings.resize(6);
  layout.decisions = {{0,6,false}};
  layout.local_joins = {{1,4}};
  const auto valid = Graph({{1,2},{3,4},{},{5,{}},{5,{}},{}});
  VerifyForwardLayout(ControlGraphView(valid),{0},layout);

  // The sibling now bypasses fork 1 and enters its join via 2.
  // Every interior node still has one predecessor and 5 has two.
  // Treating 2 as a private arm would omit its continuation to 5.
  layout.order = {{0},{1},{2},{3},{4},{5}};
  layout.local_joins = {{1,5}};
  const auto crossed = Graph({{1,2},{3,4},{5,{}},{5,{}},{},{}});
  Refuses([&]{VerifyForwardLayout(ControlGraphView(crossed),{0},layout);},
          ControlError::kInvalidGraph);
}

void NestedOpenCuts() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 32; ++mask) {
    // 10 and 11 already have one incoming edge when 2 becomes ready.
    // Neither owns any part of the inner diamond or its landing at 9.
    std::vector<Targets> edges{{1,11},{2,10},{3,4},{5,6},{7,8},{9,{}},{9,{}},
                               {9,{}},{9,{}},{10,{}},{11,{}},{}};
    for (unsigned i = 0; i < 5; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.scopes.empty() && layout.decisions == std::vector<ForwardDecisionRegion>{{0,11,true}});
    Check(layout.local_joins == std::vector<ForwardLocalJoin>{{2,9},{1,10}});
    Check(layout.order[3].value == *edges[2][0] && layout.order[6].value == *edges[2][1]);
    for (unsigned i = 0; i < 3; ++i) Check(plan.nodes[i].next == ControlId{11-i});

    // Move an outer input inside one private arm. It is no longer
    // legal to absorb that arm on the strength of the remaining edges.
    edges[0][mask & 1 ? 0 : 1] = 5;
    const auto crossed = Graph(edges);
    const ControlGraphView physical(crossed);
    const auto retained = BuildForwardControlView(physical,roots);
    VerifyForwardControlView(physical,roots,retained);
    ExecutePlan(crossed,retained);
    const auto& changed = retained.forward_regions->layout;
    Check(changed.order[3].value == *edges[2][0] && changed.order[4].value == *edges[2][1]);
  }
}

void ClosedArmBeforeOpenCut() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 16; ++mask) {
    // 0 already contributes to 8. The arm through 2 rejoins at 6
    // before terminating. Only the opposite edge through 3 reaches 8.
    std::vector<Targets> edges{{1,8},{2,3},{4,5},{7,{}},{6,{}},{6,{}},{},{8,{}},{}};
    for (unsigned i = 0; i < 3; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    auto graph = Graph(edges);
    if (mask & 8) graph.ops[6].operation = analysis::ValueThrow{};
    const ControlGraphView view(graph);
    for (bool pin : {false,true}) {
      std::array<std::uint8_t,9> pinned{};
      pinned[0] = pin;
      const auto plan = BuildForwardControlView(view,roots,{},{},{},pinned);
      VerifyForwardControlView(view,roots,plan);
      ExecutePlan(graph,plan);
      const auto& layout = plan.forward_regions->layout;
      Check(layout.local_joins == std::vector<ForwardLocalJoin>{{2,5}});
      Check(layout.order[5] == ControlNodeId{6} && layout.order[6] == ControlNodeId{3});
      Check(!plan.nodes[6].next && plan.nodes[2].next == ControlId{6});
      if (pin) {
        Check(layout.decisions == std::vector<ForwardDecisionRegion>{{1,6,true}});
        Check(layout.scopes == std::vector<ForwardScope>{{0,{8}}} && plan.nodes[1].next == ControlId{3});
      } else {
        Check(layout.decisions == std::vector<ForwardDecisionRegion>{{0,8,true}});
        Check(layout.scopes.empty() && plan.nodes[0].next == ControlId{8});
      }
    }
  }
}

void ClosedDecisionArm() {
  const std::array roots{ControlNodeId{0}};
  // Neither child of 3 has a normal exit. A linear prefix separates
  // the closed decision tree from its owner. The opposite arm owns 12.
  for (unsigned mask = 0; mask < 16; ++mask) {
    std::vector<Targets> edges{{1,2},{3,{}},{10,11},{4,5},{6,7},{8,9},
                               {},{},{},{},{12,{}},{12,{}},{}};
    for (unsigned i = 0; i < 3; ++i)
      if (mask & (1U << i)) std::swap(edges[3+i][0],edges[3+i][1]);
    auto graph = Graph(edges);
    if (mask & 8) graph.ops[7].operation = analysis::ValueThrow{};
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.order[9] == ControlNodeId{2} && layout.scopes.empty());
    Check(layout.decisions == std::vector<ForwardDecisionRegion>{{0,9,true},{9,12,true}});
    for (unsigned i = 6; i <= 9; ++i) Check(!plan.nodes[i].next);

    // An outside entry turns a leaf into a shared completion.
    edges[10][0] = 7;
    const auto shared = Graph(edges);
    const ControlGraphView outside(shared);
    const auto retained = BuildForwardControlView(outside,roots);
    VerifyForwardControlView(outside,roots,retained);
    ExecutePlan(shared,retained);
    const auto& order = retained.forward_regions->layout.order;
    Check(std::ranges::find(order,ControlNodeId{2}) < std::ranges::find(order,ControlNodeId{7}));
  }
}

void SplitGuardEvaluationRegion() {
  // Conditions 0 and 4 share a skip to 10. Evaluation of 4 includes
  // a diamond and its edge operations, all still owned by the body.
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 8; ++mask) {
    std::vector<Targets> edges{{1,10},{2,3},{4,{}},{4,{}},{5,10},{6,7},
                               {8,9},{9,8},{},{},{}};
    if (mask & 1) std::swap(edges[0][0],edges[0][1]);
    if (mask & 2) std::swap(edges[1][0],edges[1][1]);
    if (mask & 4) std::swap(edges[4][0],edges[4][1]);
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.guards == std::vector<ForwardGuard>{{0,10},{4,10}});
    Check(!layout.targets[10] && !plan.nodes[4].next && plan.nodes[0].next == ControlId{10});
    Check(GuardBody(plan.nodes[0]) == ControlId{1} && plan.nodes[1].next == ControlId{4});
    Verify(edges);

    // A pinned evaluation keeps the earlier skip and the inner
    // guard. The protected statement cannot move into a new scope.
    std::array<std::uint8_t,11> pins{};
    pins[2] = 1;
    const auto pinned = BuildForwardControlView(view,roots,{},{},{},pins);
    VerifyForwardControlView(view,roots,pinned);
    ExecutePlan(graph,pinned);
    Check(pinned.forward_regions->layout.guards == std::vector<ForwardGuard>{{4,10}});
    Check(pinned.forward_regions->layout.targets[10].has_value());

    // An external arrival inside the diamond invalidates the prefix
    // even though both of its paths still meet at the same predicate.
    edges.push_back({0,2});
    const auto shared = Graph(edges);
    const ControlGraphView side(shared);
    const std::array outside{ControlNodeId{11}};
    const auto retained = BuildForwardControlView(side,outside);
    VerifyForwardControlView(side,outside,retained);
    ExecutePlan(shared,retained,11);
    const auto& result = retained.forward_regions->layout;
    Check(result.guards.size() == 1 && result.order[result.guards[0].first].value == 4);
    Check(result.targets[10].has_value());
  }
}

void SplitGuardChain() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 8; ++mask) {
    // Three physical evaluation sites skip the same crossing body.
    // The two inner misses resume through the first predicate.
    std::vector<Targets> edges{{1,8},{2,8},{3,8},{4,5},{6,7},{7,6},{},{},{}};
    for (unsigned i = 0; i < 3; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    Verify(edges);
    for (unsigned pin = 0; pin < 3; ++pin) {
      std::array<std::uint8_t,9> pinned{};
      if (pin) pinned[pin-1] = 1;
      const auto plan = BuildForwardControlView(view,roots,{},{},{},pinned);
      VerifyForwardControlView(view,roots,plan);
      ExecutePlan(graph,plan);
      const auto& layout = plan.forward_regions->layout;
      if (!pin) {
        Check(SupportsGuardChains(plan) && GuardBody(plan.nodes[0]) == ControlId{1});
        Check(GuardBody(plan.nodes[1]) == ControlId{2} && plan.nodes[0].next == ControlId{8});
      }
      Check(layout.guards.size() == 3-pin && layout.targets[8].has_value() == (pin != 0));
      for (unsigned i = pin; i < 3; ++i) {
        Check(layout.guards[i-pin] == ForwardGuard{i,8});
        const auto& row = plan.nodes[i];
        Check(row.arms && row.arms->fallthrough.has_value() == bool(mask & (1U << i)));
        Check(row.next.has_value() == (i == 0));
      }
      auto replay = plan;
      replay.nodes[2].next = ControlId{8};
      Refuses([&]{VerifyForwardControlView(view,roots,replay);},ControlError::kInvalidGraph);
    }
  }
}

void SplitBeforeSharedContinuation() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 16; ++mask) {
    // 0 has already supplied one of the three inputs to 9. Only 3
    // supplies the remaining two. The crossing arms of 2 are closed.
    std::vector<Targets> edges{{1,9},{2,3},{4,5},{8,9},{6,7},{7,6},{},{},{9,{}},{}};
    for (unsigned i = 0; i < 4; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.guards == std::vector<ForwardGuard>{{1,7}});
    Check(layout.targets[9] && !layout.targets[3] && layout.order[7].value == 3);
    const auto& head = plan.nodes[1];
    Check(head.next && plan.nodes[head.next->value].block.value == 3 && head.arms);
    Check(head.arms->taken.has_value() == !(mask & 2));
    Check(head.arms->fallthrough.has_value() == !!(mask & 2));
    auto inverted = plan;
    std::swap(inverted.nodes[1].arms->taken,inverted.nodes[1].arms->fallthrough);
    Refuses([&]{VerifyForwardControlView(view,roots,inverted);},ControlError::kInvalidGraph);
    if (mask < 4) Verify(edges);

    // Supply one outside edge to 6 without changing the other
    // arm's exact contribution to 9. Only the closure proof fails.
    edges.push_back({0,6});
    const auto shared = Graph(edges);
    const ControlGraphView side(shared);
    const std::array outer{ControlNodeId{10}};
    const auto retained = BuildForwardControlView(side,outer);
    VerifyForwardControlView(side,outer,retained);
    ExecutePlan(shared,retained,10);
    Check(retained.forward_regions->layout.guards.empty());
  }
}

void ScopedSplitRegions() {
  const auto graph = Graph({{1,{}},{2,{}},{3,4},{5,6},{7,8},{9,10},{10,9},
                            {11,12},{12,11},{},{},{},{}});
  const ControlGraphView view(graph);
  const std::array roots{ControlNodeId{0}};
  const auto check = [&](unsigned capture, unsigned declaration, bool isolated) {
    const analysis::WorkBlockId sites[]{{capture}};
    const auto plan = BuildForwardControlView(view,roots,{},ForwardCaptureScopeDemand{{declaration},sites});
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    const auto label = layout.targets[declaration];
    const auto site = std::ranges::find(layout.order,ControlNodeId{capture});
    Check(!label || layout.scopes[label->value].first <= site - layout.order.begin());
    CheckCaptureCoverage(layout, declaration, capture);
    if (isolated) {
      Check(layout.guards == std::vector<ForwardGuard>{{2,8}} && !layout.targets[4]);
    } else Check(layout.guards.empty());
  };
  // An already completed scope is independent of both terminal arms.
  check(0,1,true);
  // Neither the header nor either arm can bury a capture or its declaration.
  check(0,2,false);
  check(2,9,false);
  check(5,9,false);
  check(7,11,false);
}
void ProjectedSplitComponents() {
  // 0 owns two independent crossing arms. A separate activation
  // at 11 has a nested exit to 13, executed by the port at 14.
  auto graph = Graph({{1,2},{3,4},{5,6},{7,8},{8,7},{9,10},{10,9},
                      {},{},{},{},{12,{}},{13,{}},{},{}});
  graph.ops[14].operation = analysis::ValueNop{};
  const ControlGraphView physical(graph);
  std::vector<ControlVertex> nodes;
  std::vector<ControlLink> arcs;
  for (unsigned i = 0; i < physical.NodeCount(); ++i) nodes.push_back(physical.Node({i}));
  for (unsigned i = 0; i < physical.ArcCount(); ++i) arcs.push_back(physical.Arc({i}));
  const ControlGraphView view(ControlProjection{graph.revision,graph.cfg_revision,nodes,arcs});
  std::array roots{ControlNodeId{0},ControlNodeId{11},ControlNodeId{14}};
  for (unsigned pass = 0; pass < 3; ++pass) {
    const auto index = std::ranges::find(roots,ControlNodeId{0}) - roots.begin();
    for (bool replace : {false,true}) {
      const std::array exits{NestedForwardTransfer{{14},{{11},{13}},replace}};
      const auto plan = BuildForwardControlView(view,roots,exits);
      VerifyForwardControlView(view,roots,plan,exits);
      const auto& regions = *plan.forward_regions;
      ExecutePlan(graph,plan,0,regions.entries[index]);
      const auto rank = regions.components[index].first;
      Check(regions.layout.guards == std::vector<ForwardGuard>{{rank,rank+6}});
      Check(regions.layout.targets[13] && !regions.layout.targets[2]);
      const auto port = replace ? ControlId{14} : plan.nodes[14].next.value();
      const auto* transfer = std::get_if<RegionTransfer>(&plan.nodes[port.value].synthetic);
      Check(transfer && transfer->scope == *regions.layout.targets[13]);
      const auto& target = regions.regions[transfer->scope.value];
      Check(plan.nodes[target.wrapper.value].next == ControlId{13});
      // The order of the active protocols is part of the lexical
      // identity. An identical set in a different order is a barrier,
      // including on an interior edge or a shared terminal.
      for (const auto changed : {0U,1U,4U,8U,10U,12U}) {
        ForwardOrderGroupIndex groups;
        groups.count = 2;
        for (unsigned i = 0; i < nodes.size(); ++i) {
          groups.offsets.push_back(2*i);
          groups.groups.push_back({i == changed ? 1U : 0U});
          groups.groups.push_back({i == changed ? 0U : 1U});
        }
        groups.offsets.push_back(2*nodes.size());
        const auto grouped = BuildForwardControlView(view,roots,exits,{},groups.View());
        VerifyForwardControlView(view,roots,grouped,exits);
        ExecutePlan(graph,grouped,0,grouped.forward_regions->entries[index]);
        const auto& placed = grouped.forward_regions->layout;
        if (changed == 12) Check(placed.guards == regions.layout.guards);
        else Check(placed.guards.empty());
        Check(placed.targets[13].has_value());
      }

      const std::array forged{exits[0].exit,NestedForwardExit{{3},{7}}};
      Refuses([&]{VerifyForwardComponents(view,roots,regions.layout,regions.components,forged);},
              ControlError::kInvalidGraph);

      // Moving the anchor inside the arm invalidates isolation.
      const std::array inner{NestedForwardTransfer{{14},{{3},{7}},replace}};
      const auto retained = BuildForwardControlView(view,roots,inner);
      VerifyForwardControlView(view,roots,retained,inner);
      Check(retained.forward_regions->layout.guards.empty());
    }
    const auto independent = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,independent);
    Check(independent.forward_regions->layout.guards.size() == 1);
    for (bool close : {false,true}) {
      auto changed = nodes;
      if (close) changed[8].completion = ControlCompletion::kAfterClose;
      else changed[8].MarkAbrupt(AbruptKind::kContinue);
      const ControlGraphView protected_view(ControlProjection{graph.revision,graph.cfg_revision,changed,arcs});
      const auto retained = BuildForwardControlView(protected_view,roots);
      VerifyForwardControlView(protected_view,roots,retained);
      Check(retained.forward_regions->layout.guards.empty());
    }
    std::rotate(roots.begin(),roots.begin()+1,roots.end());
  }
}

void SplitWithOutsideArrivals() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 16; ++mask) {
    // Both arms have two distinct destinations. An earlier path
    // enters 10 in the suffix of 3, leaving 2 entirely independent.
    std::vector<Targets> edges{{1,10},{2,3},{4,5},{6,7},{8,9},{9,8},
                               {10,11},{11,10},{},{},{},{}};
    for (unsigned i = 0; i < 4; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.guards == std::vector<ForwardGuard>{{1,7}});
    Check(layout.order[2].value == 2 && layout.order[7].value == 3);
    Check(!layout.targets[3] && layout.targets[10] && plan.nodes[1].next);
    Check(plan.nodes[plan.nodes[1].next->value].block.value == 3);
    if (mask < 4) Verify(edges);

    // Exchange destinations between the two regions while retaining
    // every indegree. Neither direction is now a private guard body.
    std::swap(edges[4][0],edges[6][0]);
    const auto cross = Graph(edges);
    const ControlGraphView side(cross);
    const auto retained = BuildForwardControlView(side,roots);
    VerifyForwardControlView(side,roots,retained);
    ExecutePlan(cross,retained);
    Check(retained.forward_regions->layout.guards.empty());
  }
}

void SplitAcrossIndependentGuards() {
  // 0 and 7 skip to 13. Between them, 1 owns a different closed arm
  // and resumes at 7. Its internal crossings still need their labels.
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 8; ++mask) {
    std::vector<Targets> edges{{1,13},{2,7},{3,4},{5,6},{6,5},{},{},
                               {8,13},{9,10},{11,12},{12,11},{},{},{}};
    if (mask & 1) std::swap(edges[0][0],edges[0][1]);
    if (mask & 2) std::swap(edges[1][0],edges[1][1]);
    if (mask & 4) std::swap(edges[7][0],edges[7][1]);
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    Verify(edges);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.guards == std::vector<ForwardGuard>{{0,13},{1,7},{7,13}});
    Check(!layout.targets[7] && !layout.targets[13]);
    Check(plan.nodes[0].next == ControlId{13} && plan.nodes[1].next == ControlId{7});
    Check(!plan.nodes[7].next);
    auto wrong = plan;
    wrong.nodes[7].next = ControlId{13};
    Refuses([&]{VerifyForwardControlView(view,roots,wrong);},ControlError::kInvalidGraph);

    std::array<std::uint8_t,14> pins{};
    pins[0] = 1;
    const auto pinned = BuildForwardControlView(view,roots,{},{},{},pins);
    VerifyForwardControlView(view,roots,pinned);
    ExecutePlan(graph,pinned);
    const auto& retained = pinned.forward_regions->layout;
    Check(retained.guards == std::vector<ForwardGuard>{{1,7},{7,13}});
    Check(retained.targets[13] && !retained.targets[7]);

    // 14 enters the later guard without passing through 0 or 1.
    // The proof for 1 still has one input. Restoring the prefix for
    // 7 must recover the extra arrival and refuse the outer guard.
    edges.push_back({0,7});
    const auto shared = Graph(edges);
    const ControlGraphView side(shared);
    const std::array external{ControlNodeId{14}};
    const auto crossed = BuildForwardControlView(side,external);
    VerifyForwardControlView(side,external,crossed);
    ExecutePlan(shared,crossed,14);
    const auto& outside = crossed.forward_regions->layout;
    Check(outside.guards == std::vector<ForwardGuard>{{2,8},{8,14}});
    Check(outside.targets[7] && outside.targets[13]);
    auto forged = outside;
    forged.guards.insert(forged.guards.begin(),ForwardGuard{1,14});
    const ForwardComponent component{{14},0,15};
    Refuses([&]{VerifyForwardComponents(side,external,forged,{&component,1},{});},
            ControlError::kInvalidGraph);
  }
}

void SplitGuardDepth() {
  const std::array roots{ControlNodeId{0}};
  // Each leaf contains two destinations that cannot share a
  // single landing. Keep all independent guards at one level.
  for (const auto count : {2U,7U,257U}) for (unsigned mode = 0; mode < 3; ++mode) {
    std::vector<Targets> edges(count);
    for (unsigned i = 0; i <= count; ++i) {
      const auto leaf = count + 5*i;
      edges.push_back({leaf+1,leaf+2});
      edges.push_back({leaf+3,leaf+4});
      edges.push_back({leaf+4,leaf+3});
      edges.push_back({});
      edges.push_back({});
      if (i == count) break;
      edges[i] = {i+1 < count ? i+1 : leaf+5,leaf};
      if (mode == 1 || (mode == 2 && (i & 1))) std::swap(edges[i][0],edges[i][1]);
    }
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.guards.size() == count);
    for (unsigned i = 0; i < count; ++i) {
      const auto guard = layout.guards[i];
      Check(guard == ForwardGuard{6*i,6*i+6} && layout.order[guard.first].value == i);
      const auto& head = plan.nodes[i];
      Check(head.arms && head.next && !layout.targets[layout.order[guard.end].value]);
      if (i+1 < count) {
        Check(layout.order[guard.end].value == i+1);
        Check(head.arms->fallthrough.has_value() == (*edges[i][0] == i+1));
      } else {
        Check(head.arms->taken && !head.arms->fallthrough);
      }
    }
    if (count == 7) Verify(edges);
  }
}

void IndependentSplitRegions() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 16; ++mask) {
    // Each of four regions owns two crossing continuations. The
    // outer two levels must suspend siblings without mixing their
    // ready queues. The crossings themselves retain their labels.
    std::vector<Targets> edges{{1,2},{3,4},{5,6}};
    for (unsigned i = 0; i < 4; ++i) edges.push_back({7+4*i,8+4*i});
    for (unsigned i = 0; i < 4; ++i) {
      edges.push_back({9+4*i,10+4*i});
      edges.push_back({10+4*i,9+4*i});
      edges.push_back({});
      edges.push_back({});
    }
    for (unsigned i = 0; i < 4; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& order = plan.forward_regions->layout.order;
    const auto& layout = plan.forward_regions->layout;
    Check(layout.guards == std::vector<ForwardGuard>{{0,12},{1,7},{12,18}});
    for (const auto& guard : layout.guards) {
      const auto& head = plan.nodes[order[guard.first].value];
      Check(head.arms && head.arms->taken && !head.arms->fallthrough && head.next);
      Check(!layout.targets[order[guard.end].value]);
      Check(plan.nodes[head.next->value].block.value == order[guard.end].value);
    }
    auto wrong = layout;
    --wrong.guards[0].end;
    Refuses([&]{VerifyForwardLayout(view,{0},wrong);},ControlError::kInvalidGraph);
    wrong = layout;
    wrong.guards[1].end = wrong.guards[0].end;
    Refuses([&]{VerifyForwardLayout(view,{0},wrong);},ControlError::kInvalidGraph);
    auto swapped = plan;
    std::swap(swapped.nodes[0].arms->taken,swapped.nodes[0].next);
    Refuses([&]{VerifyForwardControlView(view,roots,swapped);},ControlError::kInvalidGraph);
    if (!mask) Verify(edges);
    for (unsigned side = 0; side < 2; ++side) {
      const auto arm = *edges[0][side];
      const auto base = 1 + 11*side;
      Check(order[base].value == arm);
      for (unsigned branch = 0; branch < 2; ++branch) {
        const auto region = *edges[arm][branch];
        const auto start = base + 1 + 5*branch;
        Check(order[start].value == region);
        for (unsigned offset = 1; offset <= 4; ++offset)
          Check((order[start+offset].value - 7)/4 == region-3);
      }
    }
    // A protected leaf disqualifies the entire enclosing interval.
    std::array<std::uint8_t,23> pins{};
    pins[9] = 1;
    const auto pinned = BuildForwardControlView(view,roots,{},{},{},pins);
    VerifyForwardControlView(view,roots,pinned);
    ExecutePlan(graph,pinned);
    Check(pinned.forward_regions->layout.order[2].value == *edges[0][1]);

    // Exchange one arc per side. All indegrees are unchanged but the
    // two arms now have both outgoing and incoming boundary crossings.
    std::swap(edges[7][0],edges[15][0]);
    const auto cross = Graph(edges);
    const ControlGraphView outside(cross);
    const auto fallback = BuildForwardControlView(outside,roots);
    VerifyForwardControlView(outside,roots,fallback);
    ExecutePlan(cross,fallback);
    Check(fallback.forward_regions->layout.order[2].value == *edges[0][1]);
  }
}

void SplitFrontierGuard() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 16; ++mask) {
    // 1 reaches two different shared destinations. The other arm
    // closes after its private join and can precede the whole split.
    std::vector<Targets> edges{{1,2},{3,4},{7,8},{5,6},{5,6},{},{},{9,{}},{9,{}},{}};
    for (unsigned i = 0; i < 3; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    auto graph = Graph(edges);
    if (mask & 8) graph.ops[9].operation = analysis::ValueThrow{};
    const ControlGraphView physical(graph);
    std::vector<ControlVertex> nodes;
    std::vector<ControlLink> arcs;
    for (unsigned i = 0; i < physical.NodeCount(); ++i) nodes.push_back(physical.Node({i}));
    for (unsigned i = 0; i < physical.ArcCount(); ++i) arcs.push_back(physical.Arc({i}));
    const ControlGraphView projected(ControlProjection{graph.revision,graph.cfg_revision,nodes,arcs});
    for (const auto view : {physical,projected}) {
      const auto plan = BuildForwardControlView(view,roots);
      VerifyForwardControlView(view,roots,plan);
      ExecutePlan(graph,plan);
      const auto& layout = plan.forward_regions->layout;
      Check(layout.order[1] == ControlNodeId{2} && layout.order[5] == ControlNodeId{1});
      Check(!layout.decisions.empty() && layout.decisions.front() == ForwardDecisionRegion{0,5,true});
      // The crossing arm opens its wrappers before executing block 1.
      // The private diamond still resumes directly at its own join.
      const auto opening = layout.openings[5];
      const auto resume = opening ? plan.forward_regions->regions[opening->value].wrapper : ControlId{1};
      Check(plan.nodes[0].next == resume && plan.nodes[2].next == ControlId{9});
      // A shared activation can contain a private diamond opposite
      // a crossing arm. A change at the private join blocks isolation.
      for (const bool barrier : {false,true}) {
        ForwardOrderGroupIndex groups;
        groups.count = 2;
        for (unsigned i = 0; i < 10; ++i) {
          groups.offsets.push_back(i);
          groups.groups.push_back({barrier && i == 9 ? 1U : 0U});
        }
        groups.offsets.push_back(10);
        const auto grouped = BuildForwardControlView(view,roots,{},{},groups.View());
        VerifyForwardControlView(view,roots,grouped);
        ExecutePlan(graph,grouped);
        const auto& placed = grouped.forward_regions->layout;
        if (barrier) Check(placed.guards.empty());
        else {
          Check(placed.guards == std::vector<ForwardGuard>{{0,5}});
          Check(!placed.targets[placed.order[5].value]);
        }
      }
      std::array<std::uint8_t,10> pinned{};
      pinned[9] = 1;
      const auto blocked = BuildForwardControlView(view,roots,{},{},{},pinned);
      VerifyForwardControlView(view,roots,blocked);
      Check(blocked.forward_regions->layout.order[2].value == *edges[0][1]);
    }
    nodes[9].completion = ControlCompletion::kAfterClose;
    const auto protected_plan = BuildForwardControlView(projected,roots);
    VerifyForwardControlView(projected,roots,protected_plan);
    Check(protected_plan.forward_regions->layout.order[2].value == *edges[0][1]);

    // A third incoming edge prevents the apparent terminal from
    // belonging exclusively to 2. Preserve the physical input from 4.
    edges[4][0] = 9;
    const auto external = Graph(edges);
    const ControlGraphView outside(external);
    const auto retained = BuildForwardControlView(outside,roots);
    VerifyForwardControlView(outside,roots,retained);
    ExecutePlan(external,retained);
    Check(retained.forward_regions->layout.order[2].value == *edges[0][1]);
  }
}

void ClosedArmWithPrivateJoin() {
  // The first arm has its own shared tail and an early abrupt exit.
  // Nothing in it can resume at the sibling or any of its descendants.
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 16; ++mask) {
    std::vector<Targets> edges{{1,2},{3,4},{8,9},{6,{}},{5,7},{6,{}},
                               {},{},{10,{}},{10,{}},{}};
    if (mask & 1) std::swap(edges[1][0],edges[1][1]);
    if (mask & 2) std::swap(edges[4][0],edges[4][1]);
    auto graph = Graph(edges);
    if (mask & 4) graph.ops[6].operation = analysis::ValueThrow{};
    if (mask & 8) graph.ops[7].operation = analysis::ValueThrow{};
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.scopes.empty() && layout.local_joins == std::vector<ForwardLocalJoin>{{1,6}});
    Check(layout.decisions == std::vector<ForwardDecisionRegion>{{0,7,true},{7,10,true}});
    Check(plan.nodes[0].next == ControlId{2} && plan.nodes[1].next == ControlId{6});
    Check(!plan.nodes[6].next && !plan.nodes[7].next);
    auto invalid = plan;
    invalid.nodes[6].next = ControlId{2};
    Refuses([&]{VerifyForwardControlView(view,roots,invalid);},ControlError::kInvalidGraph);

    // A pinned join prevents the arm from claiming the whole prefix.
    std::array<std::uint8_t,11> pinned{};
    pinned[6] = 1;
    const auto blocked = BuildForwardControlView(view,roots,{},{},{},pinned);
    VerifyForwardControlView(view,roots,blocked);
    ExecutePlan(graph,blocked);
    Check(blocked.forward_regions->layout.order[2] == ControlNodeId{2});
  }
}

void QueuedClosedRegions() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 8; ++mask) {
    // The pinned sibling waits in FIFO. Both children of 1 have
    // private joins. One of them can also throw before its join.
    std::vector<Targets> edges{{1,2},{3,4},{},{5,6},{7,8},{9,{}},{9,10},
                               {11,{}},{11,{}},{},{},{}};
    if (mask & 1) std::swap(edges[1][0],edges[1][1]);
    if (mask & 2) std::swap(edges[3][0],edges[3][1]);
    if (mask & 4) std::swap(edges[6][0],edges[6][1]);
    auto graph = Graph(edges);
    graph.ops[10].operation = analysis::ValueThrow{};
    const ControlGraphView view(graph);
    std::array<std::uint8_t,12> pinned{};
    pinned[2] = 1;
    const auto plan = BuildForwardControlView(view,roots,{},{},{},pinned);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& order = plan.forward_regions->layout.order;
    Check(order[2].value == *edges[1][0] && order.back() == ControlNodeId{2});
    Check(std::ranges::find(order,ControlNodeId{10}) < std::ranges::find(order,ControlNodeId{9}));

    // A projected fork owns the same two decisions. A cleanup
    // boundary in either suffix invalidates the whole placement.
    const auto projected = [&](const auto& source, const auto& program, bool cleanup) {
      std::vector<ControlVertex> nodes;
      std::vector<ControlLink> links;
      for (unsigned i = 0; i < source.NodeCount(); ++i) nodes.push_back(source.Node({i}));
      for (unsigned i = 0; i < source.ArcCount(); ++i) links.push_back(source.Arc({i}));
      if (cleanup) nodes[11].completion = ControlCompletion::kAfterClose;
      const ControlGraphView projection(ControlProjection{program.revision, program.cfg_revision, nodes, links});
      const auto candidate = BuildForwardControlView(projection,roots,{},{},{},pinned);
      VerifyForwardControlView(projection,roots,candidate);
      ExecutePlan(program,candidate);
      return candidate.forward_regions->layout.order;
    };
    Check(projected(view,graph,false) == order);
    Check(projected(view,graph,true)[2] == ControlNodeId{2});

    // A side entry invalidates only the arm that owns its target.
    // Keep that arm behind 2. Its sibling can still drain through a
    // private join, including a pending throw before the normal cut.
    for (bool left_open : {false,true}) {
      auto changed = edges;
      changed[2][0] = left_open ? 9U : 11U;
      auto shared = Graph(changed);
      shared.ops[10].operation = analysis::ValueThrow{};
      const ControlGraphView external(shared);
      const auto open = BuildForwardControlView(external,roots,{},{},{},pinned);
      VerifyForwardControlView(external,roots,open);
      ExecutePlan(shared,open);
      const auto& layout = open.forward_regions->layout;
      const auto& placed = layout.order;
      const auto closed = left_open ? 4U : 3U;
      const auto queued = left_open ? 3U : 4U;
      const auto boundary = left_open ? 6U : 7U;
      Check(placed[2].value == closed && !layout.targets[closed]);
      Check(placed[boundary-1].value == (left_open ? 11U : 9U));
      Check(placed[boundary].value == 2 && placed[boundary+1].value == queued);
      Check(layout.targets[queued].has_value());
      Check(projected(external,shared,false) == placed);
    }

    // Neither side has an exclusive suffix. No local drain may
    // displace the older queued source of both outside inputs.
    edges[2] = {9,11};
    const auto both = Graph(edges);
    const ControlGraphView outside(both);
    const auto retained = BuildForwardControlView(outside,roots,{},{},{},pinned);
    VerifyForwardControlView(outside,roots,retained);
    ExecutePlan(both,retained);
    Check(retained.forward_regions->layout.order[2].value == 2);
    Check(projected(outside,both,false)[2].value == 2);
  }
}

void QueuedSharedContinuation() {
  const std::array roots{ControlNodeId{0}};
  std::array<std::uint8_t,10> pinned{};
  pinned[2] = 1;
  for (unsigned mask = 0; mask < 8; ++mask) {
    // Neither arm closes separately. The first join must follow the
    // throw, and the second diamond must finish before the pinned path.
    std::vector<Targets> edges{{1,2},{3,4},{},{5,{}},{5,6},{7,8},{},{9,{}},{9,{}},{}};
    if (mask & 1) std::swap(edges[1][0],edges[1][1]);
    if (mask & 2) std::swap(edges[4][0],edges[4][1]);
    if (mask & 4) std::swap(edges[5][0],edges[5][1]);
    for (bool external : {false,true}) {
      if (external) edges[2][0] = 9;
      auto graph = Graph(edges);
      graph.ops[6].operation = analysis::ValueThrow{};
      const ControlGraphView view(graph);
      const auto plan = BuildForwardControlView(view,roots,{},{},{},pinned);
      VerifyForwardControlView(view,roots,plan);
      ExecutePlan(graph,plan);
      const auto& layout = plan.forward_regions->layout;
      if (external) {
        // The first join is still private, but its suffix is open.
        Check(layout.order[2] == ControlNodeId{2});
      } else {
        Check(layout.order[5] == ControlNodeId{5} && layout.order[8] == ControlNodeId{9});
        Check(layout.order.back() == ControlNodeId{2});
        Check(!layout.targets[5] && !layout.targets[9]);
      }
    }
  }
}

void MixedCorridorLanding() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 8; ++mask) {
    // Both arms contribute exactly one normal edge to 6. The private
    // test after 1 can instead execute 4 and terminate at 5.
    std::vector<Targets> edges{{1,2},{3,{}},{6,{}},{6,4},{5,{}},{},{}};
    if (mask & 1) std::swap(edges[0][0],edges[0][1]);
    if (mask & 2) std::swap(edges[3][0],edges[3][1]);
    auto graph = Graph(edges);
    if (mask & 4) graph.ops[5].operation = analysis::ValueThrow{};
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.scopes.empty() && layout.order[6] == ControlNodeId{6});
    Check(layout.decisions == std::vector<ForwardDecisionRegion>{{0,6,true}});
    Check(layout.order[1].value == *edges[0][0] && !plan.nodes[5].next);
    Check(plan.nodes[0].next == ControlId{6});

    // An excluded terminal breaks the proof even though the normal
    // frontier and both original indegrees are unchanged.
    std::array<std::uint8_t,7> pinned{};
    pinned[5] = 1;
    const auto blocked = BuildForwardControlView(view,roots,{},{},{},pinned);
    VerifyForwardControlView(view,roots,blocked);
    ExecutePlan(graph,blocked);
    for (auto region : blocked.forward_regions->layout.decisions)
      Check(region.first || region.end <= 2);
  }
}

void MixedPrivateLanding() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 32; ++mask) {
    // One edge goes straight to 6, across the sibling subtree. The
    // last incoming edge can be ready while 5 is still pending.
    std::vector<Targets> edges{{1,2},{3,6},{4,5},{6,{}},{6,{}},{},{}};
    if (mask & 8) edges[3] = {};
    for (unsigned i = 0; i < 3; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    auto graph = Graph(edges);
    if (mask & 16) graph.ops[5].operation = analysis::ValueThrow{};
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.order.back() == ControlNodeId{6} && layout.scopes.empty());
    Check(layout.decisions == std::vector<ForwardDecisionRegion>{{0,6,true}});
    Check(plan.nodes[0].next == ControlId{6} && !plan.nodes[5].next);
    auto invalid = plan;
    invalid.nodes[5].next = ControlId{6};
    Refuses([&]{VerifyForwardControlView(view,roots,invalid);},ControlError::kInvalidGraph);
  }

  // The first private fork is behind two linear evaluation sites.
  const auto graph = Graph({{1,2},{3,{}},{8,{}},{4,{}},{5,6},{8,{}},{7,{}},{8,{}},{}});
  const ControlGraphView view(graph);
  const auto plan = BuildForwardControlView(view,roots);
  VerifyForwardControlView(view,roots,plan);
  ExecutePlan(graph,plan);
  const auto& layout = plan.forward_regions->layout;
  Check(layout.order[7] == ControlNodeId{2} && layout.scopes.empty() &&
        layout.decisions == std::vector<ForwardDecisionRegion>{{0,8,true}});
}

void SiblingDecisionJoins() {
  const std::array roots{ControlNodeId{0}};
  for (bool reverse : {false,true}) {
    // The first arm supplies the outer landing. The second arm must
    // finish its private sequence before entering that same landing.
    std::vector<Targets> right{{1,2},{7,{}},{3,4},{4,{}},{5,6},{6,{}},{7,{}},{}};
    if (reverse) for (auto i : {2,4}) std::swap(right[i][0],right[i][1]);
    const auto graph = Graph(right);
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.scopes.empty() && layout.decisions == std::vector<ForwardDecisionRegion>{{0,7,true}});
    Check(layout.local_joins == std::vector<ForwardLocalJoin>{{2,4},{4,6}});
    Check(plan.nodes[0].next == ControlId{7} && plan.nodes[2].next == ControlId{4} &&
          plan.nodes[4].next == ControlId{6});
    Verify(right);

    // Lexical activation keeps the first arm contiguous. Both sides now
    // own local joins, with a prefix before the first predicate.
    // Store 1 remains outside the decision. Its private ready stack
    // takes the second successor of 2 first, regardless of node IDs.
    std::vector<Targets> both{{1,10},{2,{}},{6,3},{4,5},{5,{}},{9,{}},
                              {7,8},{8,{}},{9,{}},{},{}};
    if (reverse) for (auto i : {3,6}) std::swap(both[i][0],both[i][1]);
    const auto source = Graph(both);
    const ControlGraphView physical(source);
    std::vector<ControlVertex> vertices;
    std::vector<ControlLink> arcs;
    for (unsigned i = 0; i < physical.NodeCount(); ++i) vertices.push_back(physical.Node({i}));
    for (unsigned i = 0; i < physical.ArcCount(); ++i) arcs.push_back(physical.Arc({i}));
    vertices[1].lexical_store = true;
    const ControlGraphView projected(ControlProjection{source.revision,source.cfg_revision,vertices,arcs});
    const auto joined = BuildForwardControlView(projected,roots);
    VerifyForwardControlView(projected,roots,joined);
    ExecutePlan(source,joined);
    const auto& selected = joined.forward_regions->layout;
    Check(selected.scopes.size() == 1 && selected.targets[10]);
    Check(selected.decisions == std::vector<ForwardDecisionRegion>{{2,9,true}});
    Check(selected.local_joins == std::vector<ForwardLocalJoin>{{3,5},{6,8}});
    auto crossed = selected;
    crossed.local_joins.front().end = 7;
    Refuses([&] { VerifyForwardLayout(projected,{0},crossed); },ControlError::kInvalidGraph);

    // A blocked second landing must roll back the first arm as well.
    std::array<std::uint8_t,11> pinned{};
    pinned[8] = 1;
    const auto blocked = BuildForwardControlView(projected,roots,{},{},{},pinned);
    VerifyForwardControlView(projected,roots,blocked);
    ExecutePlan(source,blocked);
    Check(blocked.forward_regions->layout.local_joins.empty());
    Check(blocked.forward_regions->layout.targets[9].has_value());
  }
}

void SequentialDecisionJoins() {
  const std::array roots{ControlNodeId{0}};
  for (unsigned count : {2U,5U,32U}) for (bool reverse : {false,true}) {
    const auto end = 2*count+2;
    std::vector<Targets> edges(end+1);
    edges[0] = {1,end};
    for (unsigned i = 1; i < end-1; i += 2) {
      edges[i] = {i+1,i+2};
      if (reverse) std::swap(edges[i][0],edges[i][1]);
      edges[i+1] = {i+2,{}};
    }
    edges[end-1] = {end,{}};
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.scopes.empty() && layout.decisions.size() == 1 &&
          layout.decisions.front() == ForwardDecisionRegion{0,end,true} &&
          layout.local_joins.size() == count);
    for (unsigned i = 0; i < count; ++i) {
      Check(layout.local_joins[i] == ForwardLocalJoin{2*i+1,2*i+3});
      Check(plan.nodes[2*i+1].next == ControlId{2*i+3});
    }
    // A late barrier must not publish any speculative local join.
    std::vector<std::uint8_t> pinned(edges.size());
    pinned[end-1] = 1;
    const auto blocked = BuildForwardControlView(view,roots,{},{},{},pinned);
    VerifyForwardControlView(view,roots,blocked);
    ExecutePlan(graph,blocked);
    Check(blocked.forward_regions->layout.local_joins.empty() &&
          blocked.forward_regions->layout.targets[end].has_value());
    if (count <= 5) Verify(edges);
  }
  // One path returns before the first join. The others reach the
  // second test exactly once and then the outer continuation.
  const std::vector<Targets> mixed{{1,7},{2,4},{3,4},{},{5,6},{6,{}},{7,{}},{}};
  const auto graph = Graph(mixed);
  const ControlGraphView view(graph);
  const auto plan = BuildForwardControlView(view,roots);
  VerifyForwardControlView(view,roots,plan);
  ExecutePlan(graph,plan);
  Check(plan.forward_regions->layout.local_joins ==
        std::vector<ForwardLocalJoin>{{1,4},{4,6}});
  Verify(mixed);
  // A lexical store drains its private work before the queued sibling.
  // The join at 5 returns, so 6 is reached only by the miss at 2.
  const auto terminal = Graph({{1,7},{2,{}},{6,3},{4,5},{5,{}},{},{},{}});
  const ControlGraphView physical(terminal);
  std::vector<ControlVertex> vertices;
  std::vector<ControlLink> arcs;
  for (unsigned i = 0; i < physical.NodeCount(); ++i) vertices.push_back(physical.Node({i}));
  for (unsigned i = 0; i < physical.ArcCount(); ++i) arcs.push_back(physical.Arc({i}));
  vertices[1].lexical_store = true;
  const ControlGraphView projected(ControlProjection{terminal.revision,terminal.cfg_revision,vertices,arcs});
  const auto guarded = BuildForwardControlView(projected,roots);
  VerifyForwardControlView(projected,roots,guarded);
  ExecutePlan(terminal,guarded);
  Check(guarded.forward_regions->layout.local_joins == std::vector<ForwardLocalJoin>{{3,5}});
  Check(guarded.nodes[2].next == ControlId{6} && guarded.nodes[3].next == ControlId{5});
}

void NestedDecisionJoins() {
  // A linear prefix is evaluated only on entry into the outer arm.
  // Its final predicate owns the join, independent of block numbering.
  for (bool reverse : {false,true}) {
    const auto id = [&](unsigned i) { return reverse && i ? 7U-i : i; };
    std::vector<Targets> edges(7);
    edges[0] = {id(6),id(1)};
    edges[id(1)] = {id(2),{}};
    edges[id(2)] = {id(3),{}};
    edges[id(3)] = {id(4),id(5)};
    edges[id(4)] = {id(5),{}};
    edges[id(5)] = {id(6),{}};
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const std::array roots{ControlNodeId{0}};
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.local_joins.size() == 1 && layout.local_joins.front() == ForwardLocalJoin{3,5});
    Check(plan.nodes[id(3)].next == ControlId{id(5)} && plan.nodes[id(1)].next == ControlId{id(2)});
    // Pinning the landing forbids enclosing it, even if the fork is free.
    std::array<std::uint8_t,7> pins{};
    pins[id(5)] = 1;
    const auto pinned = BuildForwardControlView(view,roots,{}, {}, {},pins);
    VerifyForwardControlView(view,roots,pinned);
    ExecutePlan(graph,pinned);
    Check(pinned.forward_regions->layout.local_joins.empty());
    Verify(edges);
  }
  // Each skip rejoins one level earlier than its enclosing decision.
  for (unsigned forks : {2U,3U,7U}) for (unsigned mask = 0; mask < 8; ++mask) {
    std::vector<Targets> edges(2*forks+1);
    for (unsigned i = 0; i < forks; ++i) {
      edges[i] = {i+1,2*forks-i};
      if (mask & (1U << (i%3))) std::swap(edges[i][0],edges[i][1]);
    }
    for (unsigned i = forks; i < 2*forks; ++i) edges[i] = {i+1,{}};
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const std::array roots{ControlNodeId{0}};
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.scopes.empty() && layout.local_joins.size() == forks-1 &&
          layout.decisions.size() == 1 && layout.decisions[0] == ForwardDecisionRegion{0,2*forks,true});
    for (unsigned i = 1; i < forks; ++i) {
      Check(layout.local_joins[forks-1-i] == ForwardLocalJoin{i,2*forks-i});
      Check(plan.nodes[i].next == ControlId{2*forks-i});
    }
    auto wrong = plan;
    wrong.nodes[1].next = ControlId{2*forks};
    Refuses([&]{VerifyForwardControlView(view,roots,wrong);},ControlError::kInvalidGraph);
    auto missing = layout;
    missing.local_joins.pop_back();
    Refuses([&]{VerifyForwardLayout(view,{0},missing);},ControlError::kInvalidGraph);
    auto crossing = layout;
    crossing.local_joins.front().end = 2*forks;
    Refuses([&]{VerifyForwardLayout(view,{0},crossing);},ControlError::kInvalidGraph);
    if (!mask) Verify(edges);
  }
}

void NestedExitDecisionBoundaries() {
  // A nested body exits through the enclosing anchor at 0. Its label
  // must still close at 4, even when both arms at 1 fall through there.
  for (bool replace : {false,true}) {
    auto graph = Graph({{1,{}},{2,3},{4,{}},{4,{}},{5,{}},{},{}});
    graph.ops[graph.blocks[6].first_op.value].operation = analysis::ValueNop{};
    const ControlGraphView view(graph);
    const std::array roots{ControlNodeId{0},ControlNodeId{6}};
    const std::array exits{NestedForwardTransfer{{6},{{0},{4}},replace}};
    const auto plan = BuildForwardControlView(view,roots,exits);
    VerifyForwardControlView(view,roots,plan,exits);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.decisions.size() == 1 && layout.decisions[0] == ForwardDecisionRegion{1,4,true});
    Check(layout.scopes.size() == 1 && layout.scopes.front() == ForwardScope{0,{4}});
    Check(!plan.nodes[1].next && layout.targets[4]);
    const auto& wrapper = plan.forward_regions->regions[layout.targets[4]->value];
    Check(plan.nodes[wrapper.wrapper.value].next == ControlId{4});
    const auto port = replace ? ControlId{6} : plan.nodes[6].next.value();
    const auto* transfer = std::get_if<RegionTransfer>(&plan.nodes[port.value].synthetic);
    Check(transfer && transfer->scope == *layout.targets[4]);
    for (bool enter : {false,true}) {
      auto changed = exits;
      if (enter) changed[0].exit.target = {2};
      else changed[0].exit.anchor = {1};
      Refuses([&]{VerifyForwardControlView(view,roots,plan,changed);},ControlError::kInvalidGraph);
      const auto bounded = BuildForwardControlView(view,roots,changed);
      VerifyForwardControlView(view,roots,bounded,changed);
      Check(bounded.forward_regions->layout.decisions.empty());
      ExecutePlan(graph,bounded);
    }
  }
}

void IndependentValueBoundaries() {
  // Two consecutive diamonds. The middle vertex is both an exclusive
  // join and the next header. Hiding an endpoint must not invalidate
  // the independent proposal on the other side of that vertex.
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 4; ++mask) {
    auto graph = Graph({{1,2},{3,{}},{3,{}},{4,5},{6,{}},{6,{}},{7,{}},{}});
    for (const auto h : {0U,3U}) {
      if (!(mask & (h ? 2U : 1U))) continue;
      const auto e = graph.blocks[h].first_edge.value;
      std::swap(graph.edges[e].target,graph.edges[e+1].target);
    }
    const ControlGraphView view(graph);
    const auto check = [&](const ForwardRegionInput& input, bool first, bool second) {
      const auto plan = BuildScopedForwardControl(view,roots,{},input);
      VerifyScopedForwardControl(view,roots,{},plan);
      ExecutePlan(graph,plan);
      const auto local = LocalForwardValueRegions(*plan.forward_regions);
      Check(local.size() == unsigned(first) + unsigned(second));
      for (const auto& region : local) {
        const auto h = region.blocks.front().value;
        Check((first && h == 0) || (second && h == 3));
        Check(region.blocks.back().value == h + 3);
      }
    };
    for (const auto site : {1U,3U,4U}) {
      const analysis::WorkBlockId captures[]{{site}};
      check({.capture = ForwardCaptureScopeDemand{{7},captures}},site != 1,site != 4);
    }
    for (const auto change : {1U,3U,4U}) {
      ForwardOrderGroupIndex groups;
      groups.count = 2;
      for (unsigned i = 0; i < graph.blocks.size(); ++i) {
        groups.offsets.push_back(2*i);
        const bool swapped = change == 3 ? i >= 3 : i == change;
        groups.groups.push_back({swapped ? 1U : 0U});
        groups.groups.push_back({swapped ? 0U : 1U});
      }
      groups.offsets.push_back(2*graph.blocks.size());
      check({.groups = groups.View()},change != 1,change != 4);
    }
  }
}

void CaptureEndpointCuts() {
  // Decisions before, inside and after one deferred lexical scope.
  // The first join is also the earliest capture and opens the scope.
  const auto graph = Graph({{1,2},{3,{}},{3,{}},{4,{}},{5,6},{7,{}},{7,{}},
                            {8,{}},{9,{}},{10,11},{12,{}},{12,{}},{}});
  const ControlGraphView normal(graph);
  const std::array roots{ControlNodeId{0}};
  for (const auto declaration : {7U,8U}) {
    for (const auto site : {3U,5U,6U}) {
      const analysis::WorkBlockId captures[]{{site},{3}};
      // Exercise reversed capture order as well as an interior barrier.
      const std::span<const analysis::WorkBlockId> sites(captures,site == 3 ? 1 : 2);
      const auto plan = BuildForwardControlView(normal,roots,{},
          ForwardCaptureScopeDemand{{declaration},sites});
      VerifyForwardControlView(normal,roots,plan);
      ExecutePlan(graph,plan);
      const auto& layout = plan.forward_regions->layout;
      const auto label = layout.targets[declaration];
      Check(!label || layout.scopes[label->value].first <= 3);
      for (const auto endpoint : sites) CheckCaptureCoverage(layout, declaration, endpoint.value);
      Check(layout.order[3] == ControlNodeId{3} && !layout.targets[3]);
      const bool middle = declaration == 8 && site == 3;
      Check(layout.decisions.size() == (middle ? 3U : 2U));
      Check(layout.decisions.front() == ForwardDecisionRegion{0,3,true});
      Check(layout.decisions.back() == ForwardDecisionRegion{9,12,true});
      if (middle) Check(layout.decisions[1] == ForwardDecisionRegion{4,7,true});
      else Check(layout.targets[6].has_value());
    }
  }
}

void LocalActivationBoundaries() {
  // A deferred declaration must keep its enclosing scope. The other
  // component has no path to that declaration, in either root order.
  const auto forest = Graph({{1,2},{4,{}},{3,{}},{4,{}},{},{6,7},{8,{}},{8,{}},{}});
  const ControlGraphView view(forest);
  const analysis::WorkBlockId captures[]{{2},{3}};
  for (bool reverse : {false,true}) {
    std::array roots{ControlNodeId{0},ControlNodeId{5}};
    if (reverse) std::swap(roots[0],roots[1]);
    const auto plan = BuildForwardControlView(view,roots,{},ForwardCaptureScopeDemand{{1},captures});
    VerifyForwardControlView(view,roots,plan);
    const auto& regions = *plan.forward_regions;
    const auto& layout = regions.layout;
    Check(layout.targets[1] && !layout.targets[7] && !layout.targets[8]);
    Check(layout.decisions.size() == 1);
    const auto start = reverse ? 0U : 5U;
    Check(layout.decisions.front() == ForwardDecisionRegion{start,start + 3,true});
    for (unsigned i = 0; i < roots.size(); ++i)
      ExecutePlan(forest,plan,roots[i].value,regions.entries[i]);
  }

  // In a projected view each lexical endpoint must be checked before
  // the reverse census overwrites its slot with a completion fact.
  const auto phased = Graph({{1,2},{4,{}},{3,{}},{4,{}},{},{6,7},{8,{}},{8,{}},{9,10},{},{}});
  const ControlGraphView physical(phased);
  std::vector<ControlVertex> nodes;
  std::vector<ControlLink> links;
  for (unsigned i = 0; i < physical.NodeCount(); ++i) nodes.push_back(physical.Node({i}));
  for (unsigned i = 0; i < physical.ArcCount(); ++i) links.push_back(physical.Arc({i}));
  const ControlGraphView projected(ControlProjection{phased.revision,phased.cfg_revision,nodes,links});
  const std::array entries{ControlNodeId{5},ControlNodeId{0}};
  const auto mixed = BuildForwardControlView(projected,entries,{},ForwardCaptureScopeDemand{{1},captures});
  VerifyForwardControlView(projected,entries,mixed);
  const auto& recovered = mixed.forward_regions->layout;
  Check(recovered.targets[1] && recovered.decisions.size() == 2);
  Check(recovered.decisions[0] == ForwardDecisionRegion{0,3,true});
  Check(recovered.decisions[1] == ForwardDecisionRegion{3,6,false});
  for (unsigned i = 0; i < entries.size(); ++i)
    ExecutePlan(phased,mixed,entries[i].value,mixed.forward_regions->entries[i]);

  // Equal membership sets in a different priority order do not prove
  // identical activations. Check both an interior and the landing.
  const auto diamond = Graph({{1,2},{3,{}},{3,{}},{}});
  const ControlGraphView normal(diamond);
  const std::array root{ControlNodeId{0}};
  for (auto changed : {1U,3U,4U}) {
    ForwardOrderGroupIndex groups;
    groups.count = 2;
    groups.offsets = {0,2,4,6,8};
    groups.groups = {{0},{1},{0},{1},{0},{1},{0},{1}};
    if (changed < 4) std::swap(groups.groups[changed*2],groups.groups[changed*2+1]);
    const auto plan = BuildForwardControlView(normal,root,{},{},groups.View());
    VerifyForwardControlView(normal,root,plan);
    ExecutePlan(diamond,plan);
    const auto& layout = plan.forward_regions->layout;
    if (changed == 4) {
      Check(layout.scopes.empty() && layout.decisions.size() == 1);
      Check(layout.decisions.front() == ForwardDecisionRegion{0,3,true});
    } else {
      Check(layout.decisions.empty() && layout.targets[2]);
    }
  }
}

void GuardBeforeLinearPrefix() {
  // Keep the prefix after the early return, outside the decision arms.
  const auto graph = Graph({{1,2},{},{3,{}},{4,5},{6,{}},{6,{}},{}});
  const ControlGraphView view(graph);
  const std::array roots{ControlNodeId{0}};
  const auto plan = BuildForwardControlView(view,roots);
  VerifyForwardControlView(view,roots,plan);
  ExecutePlan(graph,plan);
  const auto& layout = plan.forward_regions->layout;
  Check(layout.scopes.empty() && layout.decisions.size() == 2);
  Check(layout.decisions[0] == ForwardDecisionRegion{0,2,true});
  Check(layout.decisions[1] == ForwardDecisionRegion{3,6,true});
  Check(plan.nodes[0].next == ControlId{2} && plan.nodes[2].next == ControlId{3});
}

void SequentialGuardCuts() {
  const std::array roots{ControlNodeId{0}};
  // Each guard has a private effect and an abrupt completion. The
  // final test has a real join. All three decisions stay siblings.
  for (unsigned mask = 0; mask < 8; ++mask) {
    std::vector<Targets> edges{{1,3},{2,{}},{},{4,5},{},{6,7},{7,{}},{}};
    if (mask & 1) std::swap(edges[5][0],edges[5][1]);
    auto graph = Graph(edges);
    if (mask & 2) graph.ops[2].operation = analysis::ValueThrow{};
    if (mask & 4) graph.ops[4].operation = analysis::ValueThrow{};
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.scopes.empty() && layout.decisions.size() == 3);
    Check(layout.decisions[0] == ForwardDecisionRegion{0,3,true});
    Check(layout.decisions[1] == ForwardDecisionRegion{3,5,true});
    Check(layout.decisions[2] == ForwardDecisionRegion{5,7,true});
    Check(plan.nodes[0].next == ControlId{3} && plan.nodes[3].next == ControlId{5} &&
          plan.nodes[5].next == ControlId{7});
    auto bad = plan;
    bad.nodes[0].next = ControlId{5};
    Refuses([&]{VerifyForwardControlView(view,roots,bad);},ControlError::kInvalidGraph);

    // Pinning the final landing forbids the diamond, not the two
    // independent guards. Each split must preserve that landing's owner.
    std::array<std::uint8_t,8> pinned{};
    pinned[7] = 1;
    const auto partial = BuildForwardControlView(view,roots,{},{},{},pinned);
    VerifyForwardControlView(view,roots,partial);
    ExecutePlan(graph,partial);
    const auto& kept = partial.forward_regions->layout;
    Check(kept.order == layout.order && kept.decisions.size() == 2);
    Check(kept.decisions[0] == layout.decisions[0] && kept.decisions[1] == layout.decisions[1]);
    Check(!kept.targets[3] && !kept.targets[5] && kept.targets[7]);
    pinned[3] = 1;
    const auto bounded = BuildForwardControlView(view,roots,{},{},{},pinned);
    VerifyForwardControlView(view,roots,bounded);
    ExecutePlan(graph,bounded);
    const auto& outside = bounded.forward_regions->layout;
    // Site 3 is both the first landing and the second guard's header.
    // A pinned header cannot be folded into a decision either.
    Check(outside.targets[3] && outside.targets[5] && outside.targets[7]);
    Check(outside.decisions.empty());
  }
}

void OpenSiblingGuard() {
  // Predicates 3 and 4 both enter 5 and 6. Neither arm at 2 can
  // absorb the other, but the preceding private return is independent.
  const std::array roots{ControlNodeId{0}};
  for (unsigned mask = 0; mask < 16; ++mask) {
    std::vector<Targets> edges{{1,2},{},{3,4},{5,6},{5,6},{},{}};
    for (unsigned i = 0; i < 3; ++i)
      if (mask & (1U << i)) std::swap(edges[i+2][0],edges[i+2][1]);
    auto graph = Graph(edges);
    if (mask & 8) graph.ops[1].operation = analysis::ValueThrow{};
    const ControlGraphView view(graph);
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(!layout.decisions.empty() && layout.decisions.front() == ForwardDecisionRegion{0,2,true});
    Check(layout.order[2] == ControlNodeId{2} && !layout.targets[2]);
    Check(plan.nodes[0].arms && plan.nodes[0].arms->taken == ControlId{1} &&
          !plan.nodes[0].arms->fallthrough);
    // Do not retire the edge if the continuation is a pinned boundary.
    std::array<std::uint8_t,7> pinned{};
    pinned[2] = 1;
    const auto constrained = BuildForwardControlView(view,roots,{},{},{},pinned);
    VerifyForwardControlView(view,roots,constrained);
    ExecutePlan(graph,constrained);
    Check(constrained.forward_regions->layout.targets[2].has_value());
    // Redirecting the abrupt arm into the open sibling is not a
    // terminal completion. It would skip its decision at 2.
    edges[1] = {5,{}};
    const auto open = Graph(edges);
    const ControlGraphView changed(open);
    const auto retained = BuildForwardControlView(changed,roots);
    VerifyForwardControlView(changed,roots,retained);
    ExecutePlan(open,retained);
    Check(retained.forward_regions->layout.targets[2].has_value());
  }
}

void MixedDecisionBoundaries() {
  for (unsigned mask = 0; mask < 8; ++mask) {
    std::vector<Targets> edges{{1,4},{2,3},{},{4,{}},{}};
    for (unsigned i = 0; i < 2; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    auto graph = Graph(edges);
    if (mask & 4) graph.ops[graph.blocks[2].first_op.value].operation = analysis::ValueThrow{};
    const ControlGraphView view(graph);
    const std::array roots{ControlNodeId{0}};
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.decisions.size() == 1 && layout.decisions[0] == ForwardDecisionRegion{0,4,true});
    Check(layout.scopes.empty() && plan.nodes[0].next == ControlId{4});
    Check(plan.nodes[1].arms && !plan.nodes[1].next);
    // All physical targets still match, but the normal path would
    // execute the opposite return/throw before the common continuation.
    auto bad = plan;
    auto& branch = bad.nodes[1];
    branch.next = ControlId{2};
    (edges[1][0] == 2 ? branch.arms->taken : branch.arms->fallthrough).reset();
    Refuses([&]{VerifyForwardControlView(view,roots,bad);},ControlError::kInvalidGraph);
    bad = plan;
    bad.nodes[2].next = ControlId{4};
    Refuses([&]{VerifyForwardControlView(view,roots,bad);},ControlError::kInvalidGraph);
  }
}

void SharedDecisionBoundaries() {
  // Both predicates skip to the same physical join. The ordinary guard
  // planner must see real operands, not synthetic transfer ports.
  for (unsigned mask = 0; mask < 4; ++mask) {
    std::vector<Targets> edges{{1,3},{2,3},{3,{}},{}};
    for (unsigned i = 0; i < 2; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const std::array roots{ControlNodeId{0}};
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    Check(SupportsGuardChains(plan) && GuardBody(plan.nodes[0]) == ControlId{1});
    Check(GuardBody(plan.nodes[1]) == ControlId{2} && !plan.nodes[1].next);
    Check(plan.nodes[0].next == ControlId{3} && plan.forward_regions->layout.scopes.empty());
  }
  // Both arms of 1 reach 4. A skip from 0 can share the same follow,
  // unless 0 owns a protected transfer and must stay outside.
  for (unsigned mask = 0; mask < 4; ++mask) {
    std::vector<Targets> edges{{1,4},{2,3},{4,{}},{4,{}},{5,{}},{}};
    for (unsigned i = 0; i < 2; ++i)
      if (mask & (1U << i)) std::swap(edges[i][0],edges[i][1]);
    const auto graph = Graph(edges);
    const ControlGraphView view(graph);
    const std::array roots{ControlNodeId{0}};
    const auto plan = BuildForwardControlView(view,roots);
    VerifyForwardControlView(view,roots,plan);
    ExecutePlan(graph,plan);
    const auto& layout = plan.forward_regions->layout;
    Check(layout.decisions.size() == 1 && layout.decisions[0] == ForwardDecisionRegion{0,4,true});
    Check(layout.scopes.empty() && plan.nodes[0].next == ControlId{4});
    for (auto id : {2U,3U}) {
      Check(!plan.nodes[id].next);
      const auto edge = graph.blocks[id].first_edge.value;
      Check(plan.edges[edge].placement == EdgePlacement::kJoin);
      auto bad = plan;
      bad.nodes[id].next = ControlId{4};
      Refuses([&]{VerifyForwardControlView(view,roots,bad);},ControlError::kInvalidGraph);
      bad = plan;
      bad.edges[edge].placement = EdgePlacement::kNext;
      Refuses([&]{VerifyForwardControlView(view,roots,bad);},ControlError::kInvalidGraph);
    }
    for (unsigned site : {1U,2U,4U}) {
      std::array<std::uint8_t,6> pinned{};
      pinned[site] = 1;
      const auto constrained = BuildForwardControlView(view,roots,{},{},{},pinned);
      VerifyForwardControlView(view,roots,constrained);
      ExecutePlan(graph,constrained);
      Check(constrained.forward_regions->layout.decisions.empty());
    }
    auto bad = layout;
    bad.decisions.front().resumes = false;
    Refuses([&]{VerifyForwardLayout(view,{0},bad);},ControlError::kInvalidGraph);
    std::vector<ControlVertex> nodes;
    std::vector<ControlLink> arcs;
    for (unsigned i = 0; i < view.NodeCount(); ++i) nodes.push_back(view.Node({i}));
    for (unsigned i = 0; i < view.ArcCount(); ++i) arcs.push_back(view.Arc({i}));
    nodes[0].try_transfer = true;
    const ControlGraphView projected(ControlProjection{graph.revision, graph.cfg_revision, nodes, arcs});
    const auto bounded = BuildForwardControlView(projected,roots);
    VerifyForwardControlView(projected,roots,bounded);
    ExecutePlan(graph,bounded);
    const auto& outside = bounded.forward_regions->layout;
    Check(outside.decisions.size() == 1 && outside.decisions[0] == ForwardDecisionRegion{1,4,true});
    Check(outside.scopes.size() == 1 && outside.targets[4] && !bounded.nodes[1].next);
    auto forged = outside;
    forged.decisions.front().first = 0;
    Refuses([&]{VerifyForwardLayout(projected,{0},forged);},ControlError::kInvalidGraph);
  }
}

void ReadyCorridors() {
  // Two arms become ready together. Interleaving them would put a forward
  // label between independent statements on one uninterrupted path.
  const auto graph = Graph({{1, 4}, {2, {}}, {3, {}}, {7, {}},
      {5, {}}, {6, {}}, {7, {}}, {}});

  const auto layout = BuildForwardLayout(ControlGraphView(graph), {0});
  for (std::uint32_t i = 0; i < layout.order.size(); ++i)
    Check(layout.order[i] == ControlNodeId{i});
  Check(!layout.targets[2] && !layout.targets[3] &&
      !layout.targets[5] && !layout.targets[6]);
  VerifyPlan(graph);
}

void ActivationReadyOrder(std::uint32_t count, bool reverse, bool external_predecessor) {
  constexpr std::uint32_t entry = 0, activation = 1, outside = 2, sibling = 3, first = 4;
  const auto size = first + count;
  const auto id = [&](std::uint32_t n) { return reverse ? size - 1 - n : n; };
  std::vector<Targets> targets(size);
  targets[id(entry)] = {id(activation), id(outside)};
  targets[id(activation)] = {id(sibling), id(first)};
  if (external_predecessor) targets[id(outside)] = {id(first), {}};
  for (auto n = first; n + 1 < size; ++n) targets[id(n)] = {id(n + 1), {}};
  const auto graph = Graph(targets);
  const ControlGraphView view(graph);
  const ControlNodeId roots[]{{id(entry)}};
  ForwardOrderGroupIndex groups;
  groups.count = 2;
  for (std::uint32_t n = 0; n < size; ++n) {
    groups.offsets.push_back(static_cast<std::uint32_t>(groups.groups.size()));
    const auto original = id(n);
    if (original == activation || original >= first) groups.groups.push_back({1});
    if (original != entry && original != outside) groups.groups.push_back({0});
  }
  groups.offsets.push_back(static_cast<std::uint32_t>(groups.groups.size()));

  const auto baseline = BuildForwardForestLayout(view, roots);
  const auto grouped = BuildForwardForestLayout(view, roots, {}, {}, groups.View());
  VerifyForwardForestLayout(view, roots, grouped);
  const auto& order = grouped.layout.order;
  Check(order[0] == roots[0] && order[1].value == id(activation));
  // The unconstrained normal layout can put the private return directly
  // after its test. Explicit activation groups retain their own precedence.
  Check(baseline.layout.order[2].value == id(sibling));
  // An independent activation drains its private continuation. A
  // shared continuation waits for its outstanding outside predecessor.
  Check(baseline.layout.order[3].value == id(external_predecessor ? outside : first));
  if (!external_predecessor) Check(baseline.layout.order.back().value == id(outside));
  Check(!baseline.layout.targets[id(sibling)]);
  VerifyForwardForestLayout(view, roots, baseline);
  if (external_predecessor) {
    // An outside input can keep an internal candidate disabled. The ready
    // preference cannot move it ahead of this physical predecessor.
    Check(std::ranges::find(order, ControlNodeId{id(outside)}) <
        std::ranges::find(order, ControlNodeId{id(first)}));
    Check(order[2].value == id(sibling));
  } else {
    for (std::uint32_t i = 0; i < count; ++i) Check(order[2 + i].value == id(first + i));
    Check(order[2 + count].value == id(sibling));
    Check(order[3 + count].value == id(outside));
  }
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

  const auto forest = BuildForwardForestLayout(view, roots, exits);
  const auto& layout = forest.layout;
  Check(forest.components[0].count == body && forest.components[1].entry == roots[1]);
  Check(forest.components[2].entry == roots[2] && layout.scopes.size() == count);
  for (std::uint32_t i = 0; i < layout.order.size(); ++i) {
    Check(layout.order[i] == ControlNodeId{rename(i)});
    if (i < first || i >= body) continue;
    const auto label = layout.targets[rename(i)];
    Check(label && layout.scopes[label->value] == ForwardScope{wrapper, {rename(i)}});
  }

  VerifyForwardForestLayout(view, roots, forest, exits);
  if (count == 3) {
    auto changed = exits;
    changed.front().anchor = roots[1];

    Refuses([&] { VerifyForwardForestLayout(view, roots, forest, changed); }, ControlError::kInvalidGraph);

    Refuses([&] { (void)BuildForwardForestLayout(view, roots, changed); }, ControlError::kCrossEntry);
    changed = exits;
    changed.push_back({{rename(first)}, {rename(wrapper)}});

    Refuses([&] { (void)BuildForwardForestLayout(view, roots, changed); }, ControlError::kCycle);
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

    VerifyForwardForestLayout(view, roots, missing_label,
        std::span(exits).first(exits.size() - 1));

    Refuses([&] { VerifyForwardForestLayout(view, roots, missing_label, exits); },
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
  return forest.layout.order.size();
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

  const auto plan = BuildScopedForwardControl(view, roots, transfers);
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

  VerifyScopedForwardControl(view, roots, transfers, plan);
  if (!bypass) {
    auto changed = transfers;
    changed.front().exit.target = node(2);

    Refuses([&] { VerifyScopedForwardControl(view, roots, changed, plan); }, ControlError::kInvalidGraph);
    changed.front().exit.target = node(width);

    Refuses([&] { VerifyScopedForwardControl(view, roots, changed, plan); }, ControlError::kInvalidGraph);
  }
  return graph.edges.size();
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

  const auto plan = BuildForwardControl(graph);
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
  return graph.edges.size();
}

// Normal forward recovery must not depend on the presence of a Phi.
// The first diamond owns a nested test, the second starts at its join.
// An inner live value has priority over a statement-only parent.
void ProjectedStatementForests() {
  // The first activation has a fork inside a guard. Neither its two
  // joins nor the independent diamond in the other activation has a Phi.
  auto graph = Graph({{1,5},{2,3},{4,{}},{4,{}},{5,{}},{},{7,8},{9,{}},{9,{}},{}});
  const ControlGraphView physical(graph);
  std::vector<ControlVertex> nodes;
  std::vector<ControlLink> links;
  for (unsigned i = 0; i < physical.NodeCount(); ++i) nodes.push_back(physical.Node({i}));
  for (unsigned i = 0; i < physical.ArcCount(); ++i) links.push_back(physical.Arc({i}));
  const ControlGraphView projected(ControlProjection{graph.revision,graph.cfg_revision,nodes,links});
  const auto check = [&](bool complete) {
    auto expected = graph;
    for (unsigned i = 0; i < links.size(); ++i)
      expected.edges[i].target = {links[i].target.value};
    std::array roots{ControlNodeId{0},ControlNodeId{6}};
    for (unsigned pass = 0; pass < 2; ++pass) {
      const auto plan = BuildScopedForwardControl(projected,roots,{}, {.normal_program = &graph});
      VerifyScopedForwardControl(projected,roots,{},plan);
      const auto& regions = *plan.forward_regions;
      bool first = false, second = false;
      for (const auto& local : LocalForwardValueRegions(regions)) {
        if (local.blocks.front().value == 0) {
          Check(local.blocks.size() == 6 && local.blocks.back().value == 5);
          first = true;
        }
        if (local.blocks.front().value == 6) {
          Check(local.blocks.size() == 4 && local.blocks.back().value == 9);
          second = true;
        }
      }
      Check(first == complete && second);
      for (unsigned i = 0; i < roots.size(); ++i)
        ExecutePlan(expected,plan,roots[i].value,regions.entries[i]);
      std::swap(roots[0],roots[1]);
    }
  };
  check(true);
  nodes[2].completion = ControlCompletion::kAfterClose;
  check(false);
  nodes[2].completion = ControlCompletion::kOrdinary;
  // A use beyond the exclusive join cuts just the first envelope.
  graph.values.push_back({analysis::OpResult{{0}, {}}, {}, analysis::UseId{0}});
  graph.uses.emplace_back(analysis::OpId{5}, analysis::OperandRole::kInput,
      analysis::ReadPurpose::kOperand, analysis::ValueId{0});
  check(false);
  graph.uses.front().life = analysis::ValueLife::kRemoved;
  check(true);

  // The inner selection writes at 4. Its result then travels along
  // 4 -> 5 into the outer selection, with no read after the join.
  graph.values.push_back({analysis::PhiDefinition{{4}}, {}, {}});
  graph.values.push_back({analysis::PhiDefinition{{5}}, {}, {}});
  const auto input = [&](unsigned phi, unsigned edge, analysis::ValueOperand operand) {
    graph.uses.emplace_back(analysis::ValueId{phi}, analysis::OperandRole::kPhiInput,
        analysis::ReadPurpose::kOperand, operand, analysis::IncomingKey{analysis::EdgeId{edge}});
  };
  input(1,4,analysis::IntegerLiteral{1});
  input(1,5,analysis::IntegerLiteral{2});
  input(2,1,analysis::IntegerLiteral{3});
  input(2,6,analysis::ValueId{1});
  check(true);
  // The same endpoint pair reached on a different projection edge
  // does not authorize the transport. Keep the independent component.
  std::swap(links[0].target,links[1].target);
  check(false);
  std::swap(links[0].target,links[1].target);
  graph.uses.front().life = analysis::ValueLife::kLive;
  check(false);
}

void StatementRegions() {
  // Join 3 can be bypassed from its immediate dominator 0. Its
  // unowned value must not disable the independent diamond at 4.
  auto crossing = Graph({{1,2}, {3,4}, {3,{}}, {4,{}}, {5,6}, {7,{}}, {7,{}}, {}});
  crossing.values.push_back({analysis::PhiDefinition{{3}}, {}, {}});
  for (unsigned edge : {2U, 4U})
    crossing.uses.emplace_back(analysis::ValueId{0}, analysis::OperandRole::kPhiInput,
        analysis::ReadPurpose::kOperand, analysis::IntegerLiteral{1},
        analysis::IncomingKey{analysis::EdgeId{edge}});
  const auto check_diamond = [&](bool independent) {
    const auto plan = BuildForwardControl(crossing);
    VerifyForwardControl(crossing, plan);
    ExecutePlan(crossing, plan);
    const auto regions = LocalForwardValueRegions(*plan.forward_regions);
    Check(regions.size() == (independent ? 1U : 0U));
    if (independent) {
      Check(regions.front().blocks.front().value == 4);
      Check(regions.front().blocks.back().value == 7);
    }
  };
  check_diamond(true);
  crossing.values.push_back({analysis::OpResult{{4}, {}}, {}, analysis::UseId{2}});
  crossing.uses.emplace_back(analysis::OpId{5}, analysis::OperandRole::kInput,
      analysis::ReadPurpose::kOperand, analysis::ValueId{1});
  check_diamond(true);
  // The exclusive continuation is outside the declaration's region.
  crossing.uses.back().owner = analysis::OpId{7};
  check_diamond(false);
  crossing.uses.back().owner = analysis::OpId{5};
  auto& result = std::get<analysis::OpResult>(crossing.values.back().origin);
  result.commit = analysis::WorkBlockId{7};
  check_diamond(false);
  result.commit.reset();
  result.op = analysis::OpId{0};
  check_diamond(false);
  crossing.uses.back().life = analysis::ValueLife::kRemoved;
  check_diamond(true);
  const ControlNodeId root{0};
  const auto other = crossing;
  Refuses([&] {
    (void)BuildScopedForwardControl(ControlGraphView(crossing), {&root, 1}, {},
        {.normal_program = &other});
  }, ControlError::kInvalidGraph);
  crossing.uses.clear();
  crossing.values.clear();
  const auto statements = BuildForwardControl(crossing);
  VerifyForwardControl(crossing, statements);
  ExecutePlan(crossing, statements);
  Check(!LocalForwardValueRegions(*statements.forward_regions).empty());

  // A live selection at 2 must not force a preceding guard
  // into a separate atom. Its direct edge shares the continuation.
  for (bool invert : {false, true}) {
    auto guard = Graph({{1,2}, {2,{}}, {3,4}, {5,{}}, {5,{}}, {}});
    if (invert) std::swap(guard.edges[0].target, guard.edges[1].target);
    guard.values.push_back({analysis::PhiDefinition{{5}}, {}, {}});
    const auto guarded = BuildForwardControl(guard);
    VerifyForwardControl(guard, guarded);
    ExecutePlan(guard, guarded);
    const auto kept = LocalForwardValueRegions(*guarded.forward_regions);
    Check(kept.size() == 1 && kept.front().blocks.front().value == 2);
  }

  // A declaration crossing a nonterminal follow invalidates just the
  // preceding diamond. The later live selection is still independent.
  auto adjacent = Graph({{1,2}, {3,{}}, {3,{}}, {4,5}, {6,{}}, {6,{}}, {}});
  adjacent.values.push_back({analysis::PhiDefinition{{6}}, {}, {}});
  adjacent.values.push_back({analysis::OpResult{{0}, {}}, {}, analysis::UseId{0}});
  adjacent.uses.emplace_back(analysis::OpId{1}, analysis::OperandRole::kInput,
      analysis::ReadPurpose::kOperand, analysis::ValueId{1});
  for (unsigned use : {1U, 3U, 6U}) {
    adjacent.uses.front().owner = analysis::OpId{use};
    const auto layout = BuildForwardControl(adjacent);
    VerifyForwardControl(adjacent, layout);
    ExecutePlan(adjacent, layout);
    const auto regions = LocalForwardValueRegions(*layout.forward_regions);
    Check(regions.size() == (use == 1 ? 2U : 1U));
    if (use != 1) Check(regions.front().blocks.front().value == 3);
  }

  for (unsigned mask = 0; mask < 8; ++mask) {
    auto graph = Graph({{1, 5}, {2, 3}, {4, {}}, {4, {}}, {6, {}},
                        {6, {}}, {7, 8}, {9, {}}, {9, {}}, {}});
    unsigned bit = 1;
    for (const auto& block : graph.blocks) {
      if (block.edge_count != 2) continue;
      if (mask & bit) std::swap(graph.edges[block.first_edge.value].target,
                                graph.edges[block.first_edge.value + 1].target);
      bit <<= 1;
    }
    // The capture at 2 blocks both containing regions. The declaration
    // at 9 is the exclusive continuation of the independent second one.
    for (const auto demand : {ControlScopeDemand{{9},{2}}, ControlScopeDemand{{2},{9}}}) {
      const auto scoped = BuildForwardControl(graph, {&demand, 1});
      VerifyForwardControl(graph, scoped);
      ExecutePlan(graph, scoped);
      const auto kept = LocalForwardValueRegions(*scoped.forward_regions);
      Check(kept.size() == 1 && kept.front().blocks.front().value == 6);
      Check(kept.front().blocks.back().value == 9);
    }
    for (const auto value : {false, true}) {
      if (value) graph.values.push_back({analysis::PhiDefinition{{4}}, {}, {}});
      const auto plan = BuildForwardControl(graph);
      VerifyForwardControl(graph, plan);
      ExecutePlan(graph, plan);
      const auto local = LocalForwardValueRegions(*plan.forward_regions);
      Check(local.size() == 2);
      const auto first = local[0].blocks.front().value == 6 ? 1U : 0U;
      Check(local[first].blocks.front().value == (value ? 1U : 0U));
      Check(local[first].blocks.back().value == (value ? 4U : 6U));
      const auto& second = local[1 - first].blocks;
      Check(second.front().value == 6 && second.back().value == 9);
      auto broken = plan;
      const auto reject = [&] {
        Refuses([&] { VerifyForwardControl(graph, broken); }, ControlError::kInvalidGraph);
        broken = plan;
      };
      broken.nodes[1].next = ControlId{9};
      reject();
      if (!mask) {
        // Exercise every mapped row, including both sides of the
        // continuation shared by adjacent regions and synthetic wrappers.
        for (std::size_t i = 0; i < plan.nodes.size(); ++i) {
          broken.nodes[i].block.value ^= 1U;
          reject();
        }
        for (std::size_t i = 0; i < plan.edges.size(); ++i) {
          broken.edges[i].owner.value ^= 1U;
          reject();
        }
        broken.nodes.pop_back();
        reject();
        broken.edges.pop_back();
        reject();
        auto metadata = std::make_shared<ForwardRegions>(*plan.forward_regions);
        metadata->components.front().entry.value ^= 1U;
        broken.forward_regions = metadata;
        reject();
        metadata = std::make_shared<ForwardRegions>(*plan.forward_regions);
        metadata->regions.front().body.value ^= 1U;
        broken.forward_regions = metadata;
        reject();
      }
    }
  }
}

void ExclusiveIntervals() {
  // Preorder may place the excluded child before, between or after
  // its siblings. Use parent walks as an independent membership oracle.
  const auto graph = Graph({{1,2},{3,{}},{3,{}},{4,5},{6,{}},{6,{}},{7,{}},{}});
  const auto tree = std::get<analysis::DominatorTree>(analysis::BuildValueDominators(graph));
  const auto& nodes = tree.nodes;
  std::vector<unsigned> order(nodes.size()+1), prefix(nodes.size()+2);
  for (unsigned i = 0; i < nodes.size(); ++i) order[nodes[i].begin] = i;
  for (unsigned pos = 1; pos < order.size(); ++pos)
    prefix[pos+1] = prefix[pos] + graph.blocks[order[pos]].edge_count;
  for (unsigned stop = 1; stop < nodes.size(); ++stop) {
    const auto header = nodes[stop].parent->value;
    const ControlRegionInterval area(nodes[header],nodes[stop]);
    std::vector<unsigned> expected;
    unsigned edges = 0;
    for (unsigned pos = 1; pos < order.size(); ++pos) {
      auto at = order[pos];
      while (at != header && at != stop && nodes[at].parent) at = nodes[at].parent->value;
      Check(area.Contains(pos) == (at == header));
      if (at != header) continue;
      expected.push_back(order[pos]);
      edges += graph.blocks[order[pos]].edge_count;
    }
    Check(area.Size() == expected.size() && area.Count(prefix) == edges);
    std::vector<unsigned> copied(area.Size());
    area.Copy(order.begin(),copied.begin());
    Check(copied == expected);
  }
}

void AbruptSelections() {
  // Both arms enter 4, with and without a live value. The test at 1
  // can instead complete abruptly, so 4 does not postdominate 0.
  for (unsigned mask = 0; mask < 16; ++mask) {
    auto graph = Graph({{1,2},{3,4},{4,{}},{},{5,{}},{}});
    for (unsigned i = 0; i < 2; ++i) {
      if (!(mask & (1U << i))) continue;
      const auto edge = graph.blocks[i].first_edge.value;
      std::swap(graph.edges[edge].target,graph.edges[edge+1].target);
    }
    if (mask & 4) graph.ops[3].operation = analysis::ValueThrow{};
    if (mask & 8) graph.values.push_back({analysis::PhiDefinition{{4}}, {}, {}});
    const auto plan = BuildForwardControl(graph);
    VerifyForwardControl(graph,plan);
    ExecutePlan(graph,plan);
    const auto parts = LocalForwardValueRegions(*plan.forward_regions);
    Check(parts.size() == 1 && parts.front().blocks.front().value == 0 &&
          parts.front().blocks.back().value == 4);
    auto stale = plan;
    stale.nodes[3].next = ControlId{4};
    Refuses([&] { VerifyForwardControl(graph,stale); },ControlError::kInvalidGraph);

    const ControlScopeDemand scope{{2},{5}};
    const auto scoped = BuildForwardControl(graph,{&scope,1});
    VerifyForwardControl(graph,scoped);
    ExecutePlan(graph,scoped);
    Check(LocalForwardValueRegions(*scoped.forward_regions).empty());
    // Both scope endpoints stay in the continuation. Its declaration
    // does not move into either conditional arm.
    const ControlScopeDemand outside{{4},{5}};
    const auto retained = BuildForwardControl(graph,{&outside,1});
    VerifyForwardControl(graph,retained);
    ExecutePlan(graph,retained);
    const auto kept = LocalForwardValueRegions(*retained.forward_regions);
    Check(kept.size() == 1 && kept.front().blocks.back().value == 4);
  }
  // Adjacent statement regions keep separate completion boundaries.
  // A use beyond the first region must invalidate only that proposal.
  auto chain = Graph({{1,2},{3,4},{4,{}},{},{5,6},{7,8},{8,{}},{},{9,{}},{}});
  chain.ops[7].operation = analysis::ValueThrow{};
  const auto check_chain = [&](bool crossing) {
    const auto plan = BuildForwardControl(chain);
    VerifyForwardControl(chain,plan);
    ExecutePlan(chain,plan);
    const auto parts = LocalForwardValueRegions(*plan.forward_regions);
    Check(parts.size() == (crossing ? 1U : 2U));
    Check(parts.back().blocks.front().value == 4 && parts.back().blocks.back().value == 8);
    if (!crossing)
      Check(parts.front().blocks.front().value == 0 && parts.front().blocks.back().value == 4);
  };
  check_chain(false);
  chain.values.push_back({analysis::OpResult{{0},{}},{},analysis::UseId{0}});
  chain.uses.emplace_back(analysis::OpId{9},analysis::OperandRole::kInput,
      analysis::ReadPurpose::kOperand,analysis::ValueId{0});
  check_chain(true);
  // Two joins with the same immediate dominator. One private join
  // branches to the other or returns. Only the latter join can be
  // excluded without reentering the region. Reverse their numbering.
  for (bool reverse : {false,true}) for (bool crossed : {false,true}) {
    const unsigned inner = reverse ? 4 : 3, outer = reverse ? 3 : 4;
    std::vector<Targets> edges{{1,2},{3,4},{4,3},{},{},{},{}};
    if (!crossed) edges[2] = {inner,{}};
    edges[inner] = {outer,5};
    edges[outer] = {6,{}};
    const auto graph = Graph(edges);
    const auto control = BuildForwardControl(graph);
    VerifyForwardControl(graph,control);
    ExecutePlan(graph,control);
    const auto parts = LocalForwardValueRegions(*control.forward_regions);
    // Both graphs have an overlapping join, even with a single
    // successor at 2. Reaching inner from 2 and 1 while 1 also enters
    // outer would need two different follows at 0. The local skeleton
    // must refuse that ownership, leaving the verified forward layout.
    Check(parts.empty());
  }
  // Neither candidate has priority. Do not select by block ID.
  auto competing = Graph({{1,2},{3,4},{4,3},{5,{}},{6,{}},{},{}});
  const auto unresolved = BuildForwardControl(competing);
  VerifyForwardControl(competing,unresolved);
  ExecutePlan(competing,unresolved);
  Check(LocalForwardValueRegions(*unresolved.forward_regions).empty());
  // Only the subtree containing both scope endpoints can be excluded.
  // The independent skeleton proof can still reject a crossed predicate.
  const std::array<ControlScopeDemand,2> scopes{{{{3},{5}},{{4},{6}}}};
  for (const auto& demand : scopes) {
    const auto scoped = BuildForwardControl(competing,{&demand,1});
    VerifyForwardControl(competing,scoped);
    ExecutePlan(competing,scoped);
    for (const auto& part : LocalForwardValueRegions(*scoped.forward_regions))
      Check(part.blocks.back().value == demand.declaration.value);
  }
  const auto split = BuildForwardControl(competing,scopes);
  VerifyForwardControl(competing,split);
  ExecutePlan(competing,split);
  Check(LocalForwardValueRegions(*split.forward_regions).empty());
  // The continuation itself can enter the apparent early return.
  // The return remains dominated by 0, but is no longer private.
  auto shared = Graph({{1,2},{3,4},{4,{}},{},{3,5},{}});
  shared.values.push_back({analysis::PhiDefinition{{4}}, {}, {}});
  const auto plan = BuildForwardControl(shared);
  VerifyForwardControl(shared,plan);
  ExecutePlan(shared,plan);
  Check(LocalForwardValueRegions(*plan.forward_regions).empty());
}

// The crossing at 7/8 rejects the outer skeleton. It is outside the
// complete 1 -> 7 child (including 2 -> 5), even though 7 can be
// encountered first in dominator preorder. The 11 -> 14 sibling is
// already committed before any child recovery.
void NestedSiblingRecovery() {
  for (unsigned mask = 0; mask < 8; ++mask) {
    std::vector<Targets> edges{{1,8}, {2,6}, {3,4}, {5,{}}, {5,{}}, {7,{}}, {7,{}},
        {9,10}, {10,9}, {11,{}}, {11,{}}, {12,13}, {14,{}}, {14,{}}, {}};
    for (unsigned h = 0; h < 3; ++h)
      if (mask & (1U << h)) std::swap(edges[h][0], edges[h][1]);
    auto graph = Graph(edges);
    for (const auto join : {5U, 7U, 11U, 14U})
      graph.values.push_back({analysis::PhiDefinition{{join}}, {}, {}});
    const ControlGraphView view(graph);
    const std::array roots{ControlNodeId{0}};
    const auto check = [&](const ControlPlan& plan, bool split) {
      VerifyScopedForwardControl(view, roots, {}, plan);
      ExecutePlan(graph, plan);
      const auto regions = LocalForwardValueRegions(*plan.forward_regions);
      Check(regions.size() == 2);
      const auto sibling = regions.front().blocks.front().value == 11 ? 0U : 1U;
      Check(regions[sibling].blocks.front().value == 11 && regions[sibling].blocks.back().value == 14);
      const auto& recovered = regions[1 - sibling].blocks;
      Check(recovered.front().value == (split ? 2U : 1U));
      Check(recovered.back().value == (split ? 5U : 7U));
    };
    check(BuildForwardControl(graph), false);
    // Membership at 6 splits the middle candidate but not its child.
    // Rejecting that second proposal must not lose either valid sibling.
    ForwardOrderGroupIndex groups;
    groups.count = 1;
    for (unsigned n = 0; n < edges.size(); ++n) {
      groups.offsets.push_back(static_cast<std::uint32_t>(groups.groups.size()));
      if (n == 6) groups.groups.push_back({0});
    }
    groups.offsets.push_back(static_cast<std::uint32_t>(groups.groups.size()));
    check(BuildScopedForwardControl(view, roots, {},
        {.phased_values = graph.values, .groups = groups.View()}), true);
  }
}

enum class NestedBranch { kCrossing, kStructured, kBarrier };

void NestedValueRegions(std::uint32_t count, bool reverse, NestedBranch kind) {
  // Each outer decision either skips the inner diamond or enters its test.
  // A shared suffix also reachable from the inner continuation needs a label.
  constexpr std::uint32_t width = 4;
  const auto suffix = 1 + width * count;
  const auto join = suffix + 3;
  const auto id = [&](std::uint32_t n) { return reverse ? join - n : n; };
  std::vector<Targets> targets(join + 1);
  targets[id(0)] = {id(1), id(suffix)};
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto h = 1 + width * i;
    targets[id(h)] = {id(h + 1), id(h + 2)};
    targets[id(h + 1)] = {id(h + 3), {}};
    targets[id(h + 2)] = {id(h + 3), {}};
    targets[id(h + 3)] = {id(h + width), {}};
  }
  targets[id(suffix - 1)] = {id(suffix + 1), {}};
  targets[id(suffix)] = {id(suffix + 2), {}};
  if (kind != NestedBranch::kStructured) {
    targets[id(suffix - 1)][1] = id(suffix + 2);
    targets[id(suffix)][1] = id(suffix + 1);
  }
  targets[id(suffix + 1)] = {id(join), {}};
  targets[id(suffix + 2)] = {id(join), {}};
  auto graph = Graph(targets);
  graph.values.push_back({analysis::PhiDefinition{{id(join)}}, {}, {}});
  std::vector<ControlVertex> vertices;
  std::vector<ControlLink> links;
  for (const auto& block : graph.blocks)
    vertices.push_back({{block.first_edge.value}, block.edge_count, BlockTermination(graph, block)});
  for (const auto& edge : graph.edges)
    links.push_back({{edge.source.value}, {edge.target.value}, edge.kind, edge.successor});
  if (kind == NestedBranch::kBarrier) vertices[id(2)].prefix = ControlPrefixPlacement::kRegion;
  const ControlGraphView view(ControlProjection{graph.revision, graph.cfg_revision, vertices, links});
  const std::array roots{ControlNodeId{id(0)}};
  const auto plan = BuildScopedForwardControl(view, roots, {}, {.phased_values = graph.values});
  VerifyScopedForwardControl(view, roots, {}, plan);
  const auto regions = LocalForwardValueRegions(*plan.forward_regions);
  // A normal join with live inner values uses the same envelope proof.
  // Force the outer candidate to fail on crossing branches. Its members
  // must be available to every surviving child under the compact IDs.
  if (kind != NestedBranch::kBarrier) {
    for (unsigned i = 0; i < count; ++i)
      graph.values.push_back({analysis::PhiDefinition{{id(1 + width * i + 3)}}, {}, {}});
    for (bool cfg : {false, true}) {
      auto projection = ControlProjection{graph.revision, graph.cfg_revision, vertices, links};
      if (cfg) ++projection.cfg_revision.value;
      else ++projection.revision.value;
      Refuses([&] {
        (void)BuildScopedForwardControl(ControlGraphView(projection), roots, {}, {.normal_program = &graph});
      }, ControlError::kInvalidGraph);
    }
    const auto ordinary = BuildScopedForwardControl(view, roots, {}, {.normal_program = &graph});
    VerifyScopedForwardControl(view, roots, {}, ordinary);
    const auto selected = LocalForwardValueRegions(*ordinary.forward_regions);
    Check(selected.size() == regions.size());
    for (std::size_t i = 0; i < selected.size(); ++i) {
      Check(selected[i].blocks == regions[i].blocks);
      Check(selected[i].control.edges == regions[i].control.edges);
      Check(selected[i].control.nodes == regions[i].control.nodes);
    }
    if (kind == NestedBranch::kStructured) {
      // A projected close is in the outer arm but outside each diamond.
      // It blocks only the envelope. Moving the boundary to the exclusive
      // join must leave the entire conditional available again.
      for (const auto site : {suffix, join}) {
        auto changed_vertices = vertices;
        changed_vertices[id(site)].completion = ControlCompletion::kAfterClose;
        const ControlGraphView changed_view(ControlProjection{graph.revision, graph.cfg_revision,
            changed_vertices, links});
        const auto protected_plan = BuildScopedForwardControl(changed_view, roots, {}, {.normal_program = &graph});
        VerifyScopedForwardControl(changed_view, roots, {}, protected_plan);
        const auto parts = LocalForwardValueRegions(*protected_plan.forward_regions);
        Check(parts.size() == (site == suffix ? count : 1U));
        Check((parts.front().blocks.front().value == id(0)) == (site == join));
      }
    }
    if (!reverse) {
      const auto normal = BuildForwardControl(graph);
      VerifyForwardControl(graph, normal);
      Check(LocalForwardValueRegions(*normal.forward_regions).size() == selected.size());
      auto changed = normal;
      changed.nodes[1].next = ControlId{join};
      Refuses([&] { VerifyForwardControl(graph, changed); }, ControlError::kInvalidGraph);
    }
  }
  if (kind == NestedBranch::kStructured) {
    Check(regions.size() == 1 && regions.front().blocks.front().value == id(0));
    return;
  }
  const auto skipped = kind == NestedBranch::kBarrier ? 1U : 0U;
  Check(regions.size() == count - skipped);
  for (std::uint32_t i = skipped; i < count; ++i) {
    const auto h = 1 + width * i;
    const auto& branch = plan.nodes[id(h)];
    Check(branch.arms && branch.next && plan.nodes[branch.next->value].block.value == id(h + 3));
  }
}

}
int main() {
  ProjectedStatementForests();
  StatementRegions();
  ExclusiveIntervals();
  AbruptSelections();
  NestedSiblingRecovery();
  DeferredStoreJoin();
  for (const bool reverse : {false, true}) {
    NestedValueRegions(1, reverse, NestedBranch::kCrossing);
    NestedValueRegions(2, reverse, NestedBranch::kStructured);
    NestedValueRegions(2, reverse, NestedBranch::kBarrier);
  }
  for (const auto count : {200U, 201U, 400U, 800U})
    NestedValueRegions(count, false, NestedBranch::kCrossing);
  DeferredStoreOrdering();
  UnlabelledDeclaration();
  CaptureScopeOrdering();
  PrivateCompletionPlacement();
  PrivateCompletionCorridors();
  PrivateTerminalTrees();
  SharedDecisionBoundaries();
  ProjectedCompletionPreference();
  ProjectedDecisionLanding();
  ProjectedSharedCut();
  PrivateFanIn();
  NestedPrivateLandings();
  DeferredPrivateLanding();
  SharedLandingWithEarlierEntry();
  DirectOpenCut();
  LocalJoinEntryOwnership();
  NestedOpenCuts();
  ClosedArmBeforeOpenCut();
  ClosedDecisionArm();
  SplitGuardEvaluationRegion();
  SplitGuardChain();
  SplitBeforeSharedContinuation();
  ScopedSplitRegions();
  ProjectedSplitComponents();
  SplitWithOutsideArrivals();
  SplitAcrossIndependentGuards();
  SplitGuardDepth();
  IndependentSplitRegions();
  SplitFrontierGuard();
  ClosedArmWithPrivateJoin();
  QueuedClosedRegions();
  QueuedSharedContinuation();
  MixedCorridorLanding();
  MixedPrivateLanding();
  SiblingDecisionJoins();
  SequentialDecisionJoins();
  NestedDecisionJoins();
  NestedExitDecisionBoundaries();
  IndependentValueBoundaries();
  CaptureEndpointCuts();
  LocalActivationBoundaries();
  GuardBeforeLinearPrefix();
  SequentialGuardCuts();
  OpenSiblingGuard();
  MixedDecisionBoundaries();
  Verify({{1,7},{2,3},{},{4,5},{7,{}},{6,{}},{7,{}},{}});
  Verify({{4,1},{3,2},{},{4,{}},{}});
  Verify({{1,4},{2,3},{4,{}},{4,{}},{5,{}},{}});
  Verify({{4,1},{3,2},{4,{}},{4,{}},{5,{}},{}});
  Verify({{1,2},{4,3},{4,{}},{5,6},{},{7,8},{},{},{}});
  Verify({{1,2},{3,{}},{},{4,5},{},{}});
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
    for (bool reverse : {false, true}) {
      ActivationReadyOrder(count, reverse, false);
      ActivationReadyOrder(count, reverse, true);
    }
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
  const auto cyclic=Graph({{1,{}},{0,{}}});
  Refuses([&]{(void)BuildForwardLayout(ControlGraphView(cyclic),{0});},ControlError::kCycle);
  const auto disconnected=Graph({{}, {}});
  Refuses([&]{(void)BuildForwardLayout(ControlGraphView(disconnected),{0});},ControlError::kCrossEntry);
  const auto connected=Graph({{1,{}},{}});
  const auto layout=BuildForwardLayout(ControlGraphView(connected),{0});
  Refuses([&]{VerifyForwardLayout(ControlGraphView(disconnected),{0},layout);},ControlError::kInvalidGraph);
}
