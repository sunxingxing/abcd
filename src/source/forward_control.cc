#include "forward_control.h"
#include <cstddef>
#include <limits>
namespace abcd::source {
namespace {
void Require(bool condition){if(!condition)throw ControlError::kInvalidGraph;}
template<class T> std::size_t Storage(const std::vector<T>& values){return values.capacity()*sizeof(T);}
}
ControlPlan BuildForwardControl(const analysis::ValueProgram& graph,ControlQuota& quota) {
  Require(graph.phases.empty());const ControlGraphView view(graph);
  ForwardRegions regions;regions.layout=BuildForwardLayout(view,{0},quota);
  const auto size=graph.blocks.size(),scopes=regions.layout.scopes.size();
  Require(size+scopes+1<=std::numeric_limits<std::uint32_t>::max());
  const auto capacity=size+scopes+1+graph.edges.size()+size;
  Require(capacity<=std::numeric_limits<std::uint32_t>::max());
  ControlPlan plan;plan.revision=graph.revision;plan.cfg_revision=graph.cfg_revision;
  quota.Size(plan.nodes,capacity);quota.Size(plan.edges,graph.edges.size());
  quota.Size(regions.regions,scopes+1);regions.outer={static_cast<std::uint32_t>(scopes)};
  std::vector<std::optional<ControlId>> tails;std::vector<ForwardScopeId> active;
  quota.Size(tails,scopes+1);quota.Size(active,scopes+1);
  for(std::uint32_t n=0;n<size;++n){quota.Work();plan.nodes[n].block={n};}
  for(std::uint32_t s=0;s<=scopes;++s) {
    quota.Work();const ControlId wrapper{static_cast<std::uint32_t>(size+s)};
    const auto first=s==scopes?0:regions.layout.scopes[s].first;
    regions.regions[s].wrapper=wrapper;
    if(s!=scopes)regions.regions[s].target=analysis::WorkBlockId{regions.layout.scopes[s].target.value};
    plan.nodes[wrapper.value].block={regions.layout.order[first].value};
    plan.nodes[wrapper.value].synthetic=RegionControl{{s}};
  }
  plan.entry=regions.regions[scopes].wrapper;
  std::size_t depth=1,count=size+scopes+1;active[0]=regions.outer;
  const auto append=[&](ControlId id) {
    const auto scope=active[depth-1].value;
    if(tails[scope])plan.nodes[tails[scope]->value].next=id;
    else regions.regions[scope].body=id;
    tails[scope]=id;
  };
  const auto transfer=[&](ForwardScopeId scope,RegionTransferSource source,analysis::WorkBlockId block) {
    Require(count<plan.nodes.size());const ControlId id{static_cast<std::uint32_t>(count++)};
    plan.nodes[id.value].block=block;plan.nodes[id.value].synthetic=RegionTransfer{scope,source};return id;
  };
  // Scope ends are forward branch destinations. Close before emitting the
  // target, so its operations remain owned once outside the labelled block.
  for(std::uint32_t at=0;at<size;++at) {
    quota.Work();const auto id=regions.layout.order[at];
    if(const auto closing=regions.layout.targets[id.value]){Require(depth>1&&active[depth-1]==*closing);--depth;}
    for(auto scope=regions.layout.openings[at];scope;scope=regions.layout.next_opening[scope->value]) {
      quota.Work();append(regions.regions[scope->value].wrapper);Require(depth<active.size());active[depth++]=*scope;
    }
    append({id.value});auto& node=plan.nodes[id.value];const auto original=view.Node(id);
    if(original.arc_count==analysis::kMaxNormalSuccessors)node.arms=ControlArms{};
    for(std::uint32_t e=0;e<original.arc_count;++e) {
      quota.Work();const analysis::EdgeId edge{original.first_arc.value+e};const auto target=graph.edges[edge.value].target;
      const bool adjacent=at+1<size && regions.layout.order[at+1].value==target.value;
      if(!adjacent) {
        const auto scope=regions.layout.targets[target.value];Require(scope.has_value());
        const auto port=transfer(*scope,edge,{id.value});
        if(node.arms)(e?node.arms->fallthrough:node.arms->taken)=port;
        else append(port);
      }
    }
    if(!original.arc_count && original.termination!=ControlTermination::kAbrupt)
      append(transfer(regions.outer,analysis::WorkBlockId{id.value},{id.value}));
  }
  Require(depth==1);plan.nodes.resize(count);
  for(std::uint32_t e=0;e<graph.edges.size();++e) {
    quota.Work();const auto& edge=graph.edges[e];const auto& owner=plan.nodes[edge.source.value];
    const auto placement=owner.arms?(edge.successor?EdgePlacement::kFallthrough:EdgePlacement::kTaken):
        owner.next?EdgePlacement::kNext:EdgePlacement::kJoin;
    plan.edges[e]={{e},{edge.source.value},placement};
  }
  const auto& layout=regions.layout;
  quota.Admit(1,sizeof(ForwardRegions)+sizeof(std::shared_ptr<const ForwardRegions>)+alignof(std::max_align_t));
  plan.allocated_bytes=Storage(plan.nodes)+Storage(plan.edges)+Storage(regions.regions)+
      Storage(layout.order)+Storage(layout.scopes)+Storage(layout.targets)+Storage(layout.openings)+Storage(layout.next_opening)+sizeof(ForwardRegions);
  plan.forward_regions=std::make_shared<ForwardRegions>(std::move(regions));return plan;
}
void VerifyForwardControl(const analysis::ValueProgram& graph,const ControlPlan& plan,ControlQuota& quota) {
  Require(graph.phases.empty() && plan.forward_regions && plan.view==ControlViewKind::kNormal &&
      plan.revision==graph.revision && plan.cfg_revision==graph.cfg_revision &&
      plan.loops.empty() && plan.forwarding.empty() && !plan.switches && plan.edges.size()==graph.edges.size());
  const ControlGraphView view(graph);const auto& regions=*plan.forward_regions;const auto& layout=regions.layout;
  VerifyForwardLayout(view,{0},layout,quota);
  const auto size=graph.blocks.size(),scopes=layout.scopes.size();
  Require(regions.regions.size()==scopes+1 && regions.outer.value==scopes &&
      plan.entry==regions.regions[scopes].wrapper && plan.nodes.size()>=size+scopes+1);
  std::vector<std::uint32_t> position;std::vector<std::uint8_t> seen,entered;
  quota.Size(position,size);quota.Size(seen,plan.nodes.size());quota.Size(entered,scopes+1);
  for(std::uint32_t i=0;i<size;++i){quota.Work();position[layout.order[i].value]=i;}
  struct Visit {std::optional<ControlId> cursor;std::optional<ForwardScopeId> leaving;};
  std::vector<Visit> pending;quota.Size(pending,plan.nodes.size()+scopes+1);
  std::size_t count=1,rank=0;pending[0]={plan.entry,{}};
  // A port owns only control transfer. Its exact original edge identity is
  // retained for subsequent phi-copy/source correspondence, never reconstructed
  // from equal operands or a shared destination.
  const auto port=[&](ControlId id,ForwardScopeId scope,RegionTransferSource source,analysis::WorkBlockId block) {
    Require(id.value>=size && id.value<plan.nodes.size() && !seen[id.value]);
    const auto& node=plan.nodes[id.value];const auto* transfer=std::get_if<RegionTransfer>(&node.synthetic);
    Require(transfer && *transfer==RegionTransfer{scope,source} && node.block==block && !node.arms && !node.next && !node.decision);
    seen[id.value]=1;
  };
  while(count) {
    quota.Work();const auto task=pending[--count];
    if(task.leaving) {
      const auto s=task.leaving->value;
      Require(rank==(s==scopes?size:position[layout.scopes[s].target.value]));continue;
    }
    auto cursor=task.cursor;
    while(cursor) {
      quota.Work();const auto id=*cursor;Require(id.value<plan.nodes.size() && !seen[id.value]);seen[id.value]=1;
      const auto& node=plan.nodes[id.value];
      if(const auto* wrapper=std::get_if<RegionControl>(&node.synthetic)) {
        const auto s=wrapper->scope.value;Require(s<=scopes && !entered[s]);entered[s]=1;
        const auto& region=regions.regions[s];
        Require(id.value>=size && region.wrapper==id && !node.arms && !node.decision &&
            rank<size && rank==(s==scopes?0:layout.scopes[s].first) &&
            node.block.value==layout.order[rank].value &&
            (s==scopes?!region.target:region.target==std::optional{analysis::WorkBlockId{layout.scopes[s].target.value}}));
        if(s==scopes)Require(!node.next);
        Require(count+3<=pending.size());pending[count++]={node.next,{}};
        pending[count++]={{},wrapper->scope};pending[count++]={region.body,{}};break;
      }
      Require(id.value<size && rank<size && layout.order[rank].value==id.value &&
          node.block.value==id.value && std::holds_alternative<std::monostate>(node.synthetic) && !node.decision);
      const auto original=view.Node({id.value});Require(node.arms.has_value()==(original.arc_count==analysis::kMaxNormalSuccessors));
      bool ends=false;
      for(std::uint32_t e=0;e<original.arc_count;++e) {
        quota.Work();const analysis::EdgeId edge{original.first_arc.value+e};const auto& arc=graph.edges[edge.value];
        const auto& placed=plan.edges[edge.value];
        Require(placed.edge==edge && placed.owner==id && placed.placement==(node.arms?
            (e?EdgePlacement::kFallthrough:EdgePlacement::kTaken):node.next?EdgePlacement::kNext:EdgePlacement::kJoin));
        const bool adjacent=position[arc.target.value]==rank+1;
        const auto arm=node.arms?(e?node.arms->fallthrough:node.arms->taken):node.next;
        if(!adjacent) {
          Require(arm.has_value() && layout.targets[arc.target.value].has_value());
          port(*arm,*layout.targets[arc.target.value],edge,{id.value});if(!node.arms)ends=true;
        }else if(node.arms)Require(!arm);
      }
      if(!original.arc_count) {
        if(original.termination==ControlTermination::kAbrupt)Require(!node.next);
        else {Require(node.next.has_value());port(*node.next,regions.outer,analysis::WorkBlockId{id.value},{id.value});ends=true;}
      }
      ++rank;cursor=ends?std::nullopt:node.next;
    }
  }
  Require(rank==size);
  for(const auto value:seen){quota.Work();Require(value);}
  for(const auto value:entered){quota.Work();Require(value);}
}
}
