#include "forward_layout.h"
#include <algorithm>
#include <limits>
namespace abcd::source {
namespace {
void Require(bool condition) {
  if(!condition)throw ControlError::kInvalidGraph;
}
}
ForwardForestLayout BuildForwardForestLayout(ControlGraphView graph,
    std::span<const ControlNodeId> entries,ControlQuota& quota) {
  const auto size=graph.NodeCount();
  Require(size && size<std::numeric_limits<std::uint32_t>::max() && !entries.empty() && entries.size()<=size);
  ForwardForestLayout forest;auto& result=forest.layout;
  quota.Size(forest.components,entries.size());
  std::vector<std::optional<std::uint32_t>> owner;quota.Size(owner,size);
  std::vector<std::uint32_t> incoming,position;
  std::vector<std::optional<std::uint32_t>> first;
  std::vector<ForwardScopeId> pending;
  quota.Size(result.order,size);quota.Size(result.targets,size);quota.Size(result.openings,size);
  quota.Size(result.scopes,size);quota.Size(result.next_opening,size);
  quota.Size(incoming,size);quota.Size(position,size);quota.Size(first,size);quota.Size(pending,size);
  std::size_t arcs=0;
  for(std::uint32_t n=0;n<size;++n) {
    quota.Work();const auto node=graph.Node({n});
    Require(node.first_arc.value==arcs && node.arc_count<=graph.ArcCount()-arcs);
    for(std::uint32_t i=0;i<node.arc_count;++i) {
      quota.Work();const auto edge=graph.Arc({static_cast<std::uint32_t>(arcs++)});
      Require(edge.source.value==n && edge.target.value<size && edge.successor==i);
      Require(incoming[edge.target.value]!=std::numeric_limits<std::uint32_t>::max());
      ++incoming[edge.target.value];
    }
  }
  Require(arcs==graph.ArcCount());
  for(std::uint32_t c=0;c<entries.size();++c) {
    quota.Work();const auto entry=entries[c];Require(entry.value<size && !owner[entry.value]);
    if(incoming[entry.value])throw ControlError::kCycle;
    owner[entry.value]=c;
  }
  for(std::uint32_t n=0;n<size;++n) {
    quota.Work();if(!owner[n] && !incoming[n])throw ControlError::kCrossEntry;
  }
  // Drain one component before the next; each arc assigns/checks its root
  // identity once. A shared suffix across roots is a cross-entry error, never
  // an invitation to merge activation scopes or repeat a full-graph scan.
  std::size_t ready=0;
  for(std::uint32_t c=0;c<entries.size();++c) {
    quota.Work();const auto begin=ready;Require(ready<size);result.order[ready++]=entries[c];
    for(std::size_t at=begin;at<ready;++at) {
      quota.Work();const auto id=result.order[at];position[id.value]=static_cast<std::uint32_t>(at);
      const auto node=graph.Node(id);
      for(std::uint32_t i=0;i<node.arc_count;++i) {
        quota.Work();const auto edge=graph.Arc({node.first_arc.value+i});
        auto& assigned=owner[edge.target.value];
        if(assigned && *assigned!=c)throw ControlError::kCrossEntry;
        assigned=c;
        if(!--incoming[edge.target.value]){Require(ready<size);result.order[ready++]=edge.target;}
      }
    }
    forest.components[c]={entries[c],static_cast<std::uint32_t>(begin),static_cast<std::uint32_t>(ready-begin)};
  }
  if(ready!=size)throw ControlError::kCycle;
  for(std::uint32_t at=0;at<size;++at) {
    quota.Work();const auto node=graph.Node(result.order[at]);
    for(std::uint32_t i=0;i<node.arc_count;++i) {
      quota.Work();const auto target=position[graph.Arc({node.first_arc.value+i}).target.value];
      Require(target>at);
      if(target!=at+1)first[target]=first[target]?std::min(*first[target],at):at;
    }
  }
  std::size_t depth=0,count=0;
  // CFG stackification uses block ends as forward labels (LLVM's
  // WebAssemblyCFGStackify is an independent reference, not a dependency).
  // Closing-order interval closure keeps maximal disjoint intervals in a
  // monotone stack. Every interval is pushed/popped once: O(V+E), no per-edge
  // ancestry walk. Crossing intervals widen; contained scopes remain intact.
  for(std::uint32_t stop=0;stop<size;++stop) {
    quota.Work();if(!first[stop])continue;
    auto begin=*first[stop];
    while(depth) {
      quota.Work();const auto& previous=result.scopes[pending[depth-1].value];
      if(position[previous.target.value]<=begin)break;
      begin=std::min(begin,previous.first);--depth;
    }
    const ForwardScopeId id{static_cast<std::uint32_t>(count++)};
    result.scopes[id.value]={begin,result.order[stop]};
    result.targets[result.order[stop].value]=id;
    result.next_opening[id.value]=result.openings[begin];result.openings[begin]=id;
    pending[depth++]=id;
  }
  result.scopes.resize(count);result.next_opening.resize(count);
  return forest;
}
void VerifyForwardComponents(ControlGraphView graph,std::span<const ControlNodeId> entries,
    const ForwardLayout& layout,std::span<const ForwardComponent> components,ControlQuota& quota) {
  const auto size=graph.NodeCount();
  Require(size && size<std::numeric_limits<std::uint32_t>::max() && !entries.empty() && entries.size()==components.size() && layout.order.size()==size &&
      layout.targets.size()==size && layout.openings.size()==size &&
      layout.next_opening.size()==layout.scopes.size());
  std::vector<std::uint32_t> position;
  std::vector<std::uint8_t> seen,opened;
  std::vector<ForwardScopeId> active;
  quota.Size(position,size);quota.Size(seen,size);quota.Size(opened,layout.scopes.size());
  quota.Size(active,layout.scopes.size());
  for(std::uint32_t i=0;i<size;++i) {
    quota.Work();const auto node=layout.order[i];Require(node.value<size && !seen[node.value]);
    seen[node.value]=1;position[node.value]=i;
  }
  std::uint32_t total=0;
  for(std::size_t c=0;c<components.size();++c) {
    quota.Work();const auto& part=components[c];
    Require(part.first==total && part.count && part.count<=size-total &&
        part.entry==entries[c] && part.entry.value<size && layout.order[total]==part.entry);
    total+=part.count;
  }
  Require(total==size);
  quota.Work(size);std::fill(seen.begin(),seen.end(),0);
  std::size_t component=0;
  std::size_t depth=0,arcs=0;
  for(std::uint32_t i=0;i<size;++i) {
    quota.Work();const auto id=layout.order[i];
    if(i==components[component].first+components[component].count){Require(!depth);++component;}
    Require(component<components.size());const auto& part=components[component];
    const auto end=part.first+part.count;
    if(i==part.first){Require(!seen[id.value]);seen[id.value]=1;}
    Require(seen[id.value]);
    if(const auto scope=layout.targets[id.value]) {
      Require(scope->value<layout.scopes.size() && depth && active[depth-1]==*scope &&
          layout.scopes[scope->value].target==id);--depth;
    }
    for(auto scope=layout.openings[i];scope;scope=layout.next_opening[scope->value]) {
      quota.Work();Require(scope->value<layout.scopes.size() && !opened[scope->value]);
      const auto& region=layout.scopes[scope->value];
      Require(region.first==i && region.target.value<size && position[region.target.value]>i && position[region.target.value]<end &&
          layout.targets[region.target.value]==scope);
      if(depth)Require(position[region.target.value]<position[layout.scopes[active[depth-1].value].target.value]);
      opened[scope->value]=1;active[depth++]=*scope;
    }
    const auto node=graph.Node(id);
    Require(node.first_arc.value<=graph.ArcCount() &&
        node.arc_count<=graph.ArcCount()-node.first_arc.value && node.arc_count<=graph.ArcCount()-arcs);
    arcs+=node.arc_count;
    for(std::uint32_t e=0;e<node.arc_count;++e) {
      quota.Work();const auto edge=graph.Arc({node.first_arc.value+e});
      Require(edge.source==id && edge.successor==e && edge.target.value<size && position[edge.target.value]>i && position[edge.target.value]<end);
      seen[edge.target.value]=1;
      if(position[edge.target.value]!=i+1) {
        const auto scope=layout.targets[edge.target.value];
        Require(scope && scope->value<layout.scopes.size() && layout.scopes[scope->value].first<=i);
      }
    }
  }
  Require(!depth && arcs==graph.ArcCount());
  for(const auto used:opened){quota.Work();Require(used);}
}
ForwardLayout BuildForwardLayout(ControlGraphView graph,ControlNodeId entry,ControlQuota& quota) {
  return BuildForwardForestLayout(graph,{&entry,1},quota).layout;
}
void VerifyForwardLayout(ControlGraphView graph,ControlNodeId entry,
    const ForwardLayout& layout,ControlQuota& quota) {
  Require(graph.NodeCount()<std::numeric_limits<std::uint32_t>::max());
  const ForwardComponent component{entry,0,static_cast<std::uint32_t>(graph.NodeCount())};
  VerifyForwardComponents(graph,{&entry,1},layout,{&component,1},quota);
}
void VerifyForwardForestLayout(ControlGraphView graph,std::span<const ControlNodeId> entries,
    const ForwardForestLayout& forest,ControlQuota& quota) {
  VerifyForwardComponents(graph,entries,forest.layout,forest.components,quota);
}
}
