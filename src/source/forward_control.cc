// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "forward_control.h"
#include "forward_value_regions.h"
#include <cstddef>
#include <limits>
namespace abcd::source {
namespace {
void Require(bool condition){if(!condition)throw ControlError::kInvalidGraph;}
template<class T> std::size_t Storage(const std::vector<T>& values){return values.capacity()*sizeof(T);}
// The lexical anchor orders its enclosing component. The source terminal,
// in a separate component, is where the explicit break actually executes.
class ForwardTransfers {
 public:
  ForwardTransfers(ControlGraphView view, std::span<const NestedForwardTransfer> transfers,
      ControlQuota& quota) {
    if (transfers.empty()) return;
    quota.Size(targets_, view.NodeCount());
    quota.Size(exits, transfers.size());
    for (std::size_t i = 0; i < transfers.size(); ++i) {
      quota.Work();
      const auto& transfer = transfers[i];
      Require(transfer.source.value < targets_.size() && transfer.source != transfer.exit.anchor &&
          transfer.source != transfer.exit.target && !targets_[transfer.source.value]);
      const auto node = view.Node(transfer.source);
      Require(!node.arc_count && node.termination == ControlTermination::kNormal);
      targets_[transfer.source.value] = &transfer;
      exits[i] = transfer.exit;
    }
  }

  ForwardScopeId Scope(ControlNodeId source, const ForwardLayout& layout, ForwardScopeId outer) const {
    if (targets_.empty() || !targets_[source.value]) return outer;
    const auto target = targets_[source.value]->exit.target;
    Require(target.value < layout.targets.size() && layout.targets[target.value].has_value());
    return *layout.targets[target.value];
  }
  bool ReplacesPort(ControlNodeId source) const {
    return !targets_.empty() && targets_[source.value] && targets_[source.value]->replaces_port;
  }

  std::vector<NestedForwardExit> exits;

 private:
  std::vector<const NestedForwardTransfer*> targets_;
};
}
ControlPlan BuildForwardControlView(ControlGraphView view,std::span<const ControlNodeId> entries,
    ControlQuota& quota, std::span<const NestedForwardTransfer> transfers,
    std::optional<ForwardCaptureScopeDemand> scope) {
  const ForwardTransfers nested(view, transfers, quota);
  ForwardRegions regions;auto forest=BuildForwardForestLayout(view,entries,quota,nested.exits,scope);
  regions.layout=std::move(forest.layout);regions.components=std::move(forest.components);
  const auto size=view.NodeCount(),scopes=regions.layout.scopes.size(),roots=entries.size();
  Require(size+scopes+roots<=std::numeric_limits<std::uint32_t>::max());
  const auto capacity=size+scopes+roots+view.ArcCount()+size;
  Require(capacity<=std::numeric_limits<std::uint32_t>::max());
  ControlPlan plan;plan.view=view.Kind();plan.revision=view.Revision();plan.cfg_revision=view.CfgRevision();
  quota.Size(plan.nodes,capacity);quota.Size(plan.edges,view.ArcCount());
  quota.Size(regions.regions,scopes+roots);quota.Size(regions.entries,roots);regions.outer={static_cast<std::uint32_t>(scopes)};
  std::vector<std::optional<ControlId>> tails;std::vector<ForwardScopeId> active;
  quota.Size(tails,scopes+roots);quota.Size(active,scopes+roots);
  for(std::uint32_t n=0;n<size;++n){quota.Work();plan.nodes[n].block={n};}
  for(std::uint32_t s=0;s<scopes+roots;++s) {
    quota.Work();const ControlId wrapper{static_cast<std::uint32_t>(size+s)};
    const auto first=s>=scopes?regions.components[s-scopes].first:regions.layout.scopes[s].first;
    regions.regions[s].wrapper=wrapper;
    if(s<scopes)regions.regions[s].target=analysis::WorkBlockId{regions.layout.scopes[s].target.value};
    plan.nodes[wrapper.value].block={regions.layout.order[first].value};
    regions.regions[s].prefix=plan.nodes[wrapper.value].block;
    plan.nodes[wrapper.value].synthetic=RegionControl{{s}};
  }
  for(std::uint32_t c=0;c<roots;++c){quota.Work();regions.entries[c]=regions.regions[scopes+c].wrapper;}
  plan.entry=regions.entries.front();
  std::size_t depth=1,count=size+scopes+roots;active[0]=regions.outer;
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
  std::size_t component=0;
  for(std::uint32_t at=0;at<size;++at) {
    quota.Work();
    if(at==regions.components[component].first+regions.components[component].count) {
      Require(depth==1);++component;Require(component<roots);active[0]={static_cast<std::uint32_t>(scopes+component)};
    }const auto id=regions.layout.order[at];
    if(const auto closing=regions.layout.targets[id.value]){Require(depth>1&&active[depth-1]==*closing);--depth;}
    for(auto scope=regions.layout.openings[at];scope;scope=regions.layout.next_opening[scope->value]) {
      quota.Work();append(regions.regions[scope->value].wrapper);Require(depth<active.size());active[depth++]=*scope;
    }
    append({id.value});auto& node=plan.nodes[id.value];const auto original=view.Node(id);
    if(original.arc_count==analysis::kMaxNormalSuccessors)node.arms=ControlArms{};
    for(std::uint32_t e=0;e<original.arc_count;++e) {
      quota.Work();const analysis::EdgeId edge{original.first_arc.value+e};const auto target=view.Arc({edge.value}).target;
      const bool adjacent=at+1<size && regions.layout.order[at+1].value==target.value;
      if(!adjacent) {
        const auto scope=regions.layout.targets[target.value];Require(scope.has_value());
        const auto port=transfer(*scope,edge,{id.value});
        if(node.arms)(e?node.arms->fallthrough:node.arms->taken)=port;
        else append(port);
      }
    }
    if(!original.arc_count && original.termination==ControlTermination::kNormal) {
      const auto scope = nested.Scope(id, regions.layout, active[0]);
      if (nested.ReplacesPort(id)) node.synthetic = RegionTransfer{scope, analysis::WorkBlockId{id.value}};
      else append(transfer(scope,analysis::WorkBlockId{id.value},{id.value}));
    }
  }
  Require(depth==1);plan.nodes.resize(count);
  for(std::uint32_t e=0;e<view.ArcCount();++e) {
    quota.Work();const auto edge=view.Arc({e});const auto& owner=plan.nodes[edge.source.value];
    const auto placement=owner.arms?(edge.successor?EdgePlacement::kFallthrough:EdgePlacement::kTaken):
        owner.next?EdgePlacement::kNext:EdgePlacement::kJoin;
    plan.edges[e]={{e},{edge.source.value},placement};
  }
  const auto& layout=regions.layout;
  quota.Admit(1,sizeof(ForwardRegions)+sizeof(std::shared_ptr<const ForwardRegions>)+alignof(std::max_align_t));
  plan.allocated_bytes=Storage(plan.nodes)+Storage(plan.edges)+Storage(regions.regions)+
      Storage(regions.components)+Storage(regions.entries)+Storage(layout.order)+Storage(layout.scopes)+Storage(layout.targets)+Storage(layout.openings)+Storage(layout.next_opening)+sizeof(ForwardRegions);
  plan.forward_regions=std::make_shared<ForwardRegions>(std::move(regions));return plan;
}
void VerifyForwardControlView(ControlGraphView view,std::span<const ControlNodeId> entries,
    const ControlPlan& plan,ControlQuota& quota,std::span<const NestedForwardTransfer> transfers) {
  Require(plan.forward_regions && plan.view==view.Kind() &&
      plan.revision==view.Revision() && plan.cfg_revision==view.CfgRevision() &&
      plan.loops.empty() && plan.forwarding.empty() && !plan.switches && plan.edges.size()==view.ArcCount());
  const auto& regions=*plan.forward_regions;const auto& layout=regions.layout;
  const ForwardTransfers nested(view, transfers, quota);
  VerifyForwardComponents(view,entries,layout,regions.components,quota,nested.exits);
  const auto size=view.NodeCount(),scopes=layout.scopes.size(),roots=entries.size();
  Require(regions.regions.size()==scopes+roots && regions.entries.size()==roots && regions.outer.value==scopes &&
      plan.entry==regions.regions[scopes].wrapper && plan.nodes.size()>=size+scopes+roots);
  std::vector<std::uint32_t> position;std::vector<std::uint8_t> seen,entered;
  quota.Size(position,size);quota.Size(seen,plan.nodes.size());quota.Size(entered,scopes+roots);
  for(std::uint32_t i=0;i<size;++i){quota.Work();position[layout.order[i].value]=i;}
  struct Visit {std::optional<ControlId> cursor;std::optional<ForwardScopeId> leaving;};
  std::vector<Visit> pending;quota.Size(pending,plan.nodes.size()+scopes+roots);
  std::size_t count=0,rank=0;
  for(std::size_t c=roots;c-- >0;) {
    quota.Work();Require(regions.entries[c]==regions.regions[scopes+c].wrapper);
    pending[count++]={regions.entries[c],{}};
  }
  // A port owns only control transfer. Its exact original edge identity is
  // retained for subsequent phi-copy/source correspondence, never reconstructed
  // from equal operands or a shared destination.
  const auto port=[&](ControlId id,ForwardScopeId scope,RegionTransferSource source,analysis::WorkBlockId block) {
    Require(id.value>=size && id.value<plan.nodes.size() && !seen[id.value]);
    const auto& node=plan.nodes[id.value];const auto* transfer=std::get_if<RegionTransfer>(&node.synthetic);
    Require(transfer && *transfer==RegionTransfer{scope,source} && node.block==block && !node.arms && !node.next && !node.decision);
    seen[id.value]=1;
  };
  std::optional<ForwardScopeId> active_root;
  while(count) {
    quota.Work();const auto task=pending[--count];
    if(task.leaving) {
      const auto s=task.leaving->value;
      Require(rank==(s>=scopes?regions.components[s-scopes].first+regions.components[s-scopes].count:position[layout.scopes[s].target.value]));continue;
    }
    auto cursor=task.cursor;
    while(cursor) {
      quota.Work();const auto id=*cursor;Require(id.value<plan.nodes.size() && !seen[id.value]);seen[id.value]=1;
      const auto& node=plan.nodes[id.value];
      if(const auto* wrapper=std::get_if<RegionControl>(&node.synthetic)) {
        const auto s=wrapper->scope.value;Require(s<scopes+roots && !entered[s]);entered[s]=1;
        const auto& region=regions.regions[s];
        Require(id.value>=size && region.wrapper==id && !node.arms && !node.decision &&
            rank<size && rank==(s>=scopes?regions.components[s-scopes].first:layout.scopes[s].first) &&
            node.block.value==layout.order[rank].value && region.prefix==std::optional{node.block} &&
            (s>=scopes?!region.target:region.target==std::optional{analysis::WorkBlockId{layout.scopes[s].target.value}}));
        if(s>=scopes){Require(!node.next);active_root=wrapper->scope;}
        Require(count+3<=pending.size());pending[count++]={node.next,{}};
        pending[count++]={{},wrapper->scope};pending[count++]={region.body,{}};break;
      }
      Require(id.value<size && rank<size && layout.order[rank].value==id.value &&
          node.block.value==id.value && !node.decision);
      if (nested.ReplacesPort({id.value})) {
        const auto* transfer = std::get_if<RegionTransfer>(&node.synthetic);
        Require(active_root && transfer && !node.next && !node.arms &&
            *transfer == RegionTransfer{nested.Scope({id.value}, layout, *active_root), node.block});
        ++rank;
        break;
      }
      Require(std::holds_alternative<std::monostate>(node.synthetic));
      const auto original=view.Node({id.value});Require(node.arms.has_value()==(original.arc_count==analysis::kMaxNormalSuccessors));
      bool ends=false;
      for(std::uint32_t e=0;e<original.arc_count;++e) {
        quota.Work();const analysis::EdgeId edge{original.first_arc.value+e};const auto arc=view.Arc({edge.value});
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
        if(original.termination!=ControlTermination::kNormal)Require(!node.next);
        else {
          Require(node.next.has_value());
          // Components are contiguous in the verified order; the active root
          // is carried by the traversal, not rediscovered by a per-node scan.
          Require(active_root.has_value());
          port(*node.next,nested.Scope({id.value},layout,*active_root),analysis::WorkBlockId{id.value},{id.value});ends=true;
        }
      }
      ++rank;cursor=ends?std::nullopt:node.next;
    }
  }
  Require(rank==size);
  for(const auto value:seen){quota.Work();Require(value);}
  for(const auto value:entered){quota.Work();Require(value);}
}
ControlPlan BuildForwardControl(const analysis::ValueProgram& graph,ControlQuota& quota) {
  Require(graph.phases.empty());const ControlNodeId entry{0};
  try {
    if (auto structured = BuildForwardValueRegions(graph, quota)) return std::move(*structured);
  } catch (ControlError error) {
    if (error == ControlError::kResourceLimit || error == ControlError::kWorkLimit) throw;
  }
  return BuildForwardControlView(ControlGraphView(graph),{&entry,1},quota);
}
void VerifyForwardControl(const analysis::ValueProgram& graph,const ControlPlan& plan,ControlQuota& quota) {
  Require(graph.phases.empty());const ControlNodeId entry{0};
  if (plan.forward_regions && plan.forward_regions->value_regions) {
    VerifyForwardValueRegions(graph, plan, quota);
    return;
  }
  VerifyForwardControlView(ControlGraphView(graph),{&entry,1},plan,quota);
}
}
