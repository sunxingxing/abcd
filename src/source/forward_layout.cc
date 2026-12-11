// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "forward_layout.h"
#include <algorithm>
#include <limits>
namespace abcd::source {
namespace {
void Require(bool condition) {
  if(!condition)throw ControlError::kInvalidGraph;
}

class NestedExitIndex {
 public:
  NestedExitIndex(std::span<const NestedForwardExit> exits, std::size_t nodes, ControlQuota& quota)
      : exits_(exits), quota_(quota) {
    if (exits.empty()) return;
    quota_.Size(first_, nodes);
    quota_.Size(next_, exits.size());
    // Use one-based links so zero is absence. Retain the caller's order per
    // anchor without sorting or scanning the complete exit set at each node.
    for (auto link = exits.size(); link != 0; --link) {
      quota_.Work();
      const auto& exit = exits[link - 1];
      Require(exit.anchor.value < nodes && exit.target.value < nodes);
      next_[link - 1] = first_[exit.anchor.value];
      first_[exit.anchor.value] = link;
    }
  }

  template <typename Visit>
  void Targets(ControlNodeId anchor, Visit visit) const {
    if (first_.empty()) return;
    for (auto link = first_[anchor.value]; link != 0; link = next_[link - 1]) {
      quota_.Work();
      visit(exits_[link - 1].target);
    }
  }

 private:
  std::span<const NestedForwardExit> exits_;
  ControlQuota& quota_;
  std::vector<std::size_t> first_, next_;
};
}
ForwardForestLayout BuildForwardForestLayout(ControlGraphView graph,
    std::span<const ControlNodeId> entries,ControlQuota& quota,
    std::span<const NestedForwardExit> exits, std::optional<ForwardCaptureScopeDemand> scope) {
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
  const NestedExitIndex nested(exits, size, quota);
  const auto count_incoming = [&](ControlNodeId target) {
    Require(incoming[target.value] != std::numeric_limits<std::uint32_t>::max());
    ++incoming[target.value];
  };
  std::size_t arcs=0;
  for(std::uint32_t n=0;n<size;++n) {
    quota.Work();const auto node=graph.Node({n});
    Require(node.first_arc.value==arcs && node.arc_count<=graph.ArcCount()-arcs);
    for(std::uint32_t i=0;i<node.arc_count;++i) {
      quota.Work();const auto edge=graph.Arc({static_cast<std::uint32_t>(arcs++)});
      Require(edge.source.value==n && edge.target.value<size && edge.successor==i);
      count_incoming(edge.target);
    }
    nested.Targets({n}, count_incoming);
  }
  Require(arcs==graph.ArcCount());
  constexpr auto queued_capture = std::numeric_limits<std::uint32_t>::max();
  if (scope) {
    Require(scope->declaration.value < size && !scope->captures.empty());
    // Use the unassigned position column to count each proposed placement
    // dependency once. Ordering constraints are never transferred to arcs.
    for (const auto capture : scope->captures) {
      quota.Work();
      Require(capture.value < size && capture != scope->declaration && position[capture.value] != queued_capture);
      position[capture.value] = queued_capture;
      count_incoming({scope->declaration.value});
    }
  }
  for(std::uint32_t c=0;c<entries.size();++c) {
    quota.Work();const auto entry=entries[c];Require(entry.value<size && !owner[entry.value]);
    if(incoming[entry.value])throw ControlError::kCycle;
    owner[entry.value]=c;
  }
  for(std::uint32_t n=0;n<size;++n) {
    quota.Work();if(!owner[n] && !incoming[n])throw ControlError::kCrossEntry;
  }
  std::size_t ordered = 0;
  {
    std::vector<ControlNodeId> ready;
    quota.Size(ready, size);
    std::size_t head = 0, tail = 0;
    // Drain each component separately. Follow a newly ready sole successor
    // before other queued paths, so a linear execution path does not acquire
    // synthetic lexical blocks between an initializer and its uses.
    for (std::uint32_t c = 0; c < entries.size(); ++c) {
      quota.Work();
      const auto begin = ordered;
      std::optional<ControlNodeId> next = entries[c];
      std::size_t suspended = 0;
      while (next || head < tail) {
        quota.Work();
        // A sibling label can close around a deferred store before its
        // dominated reads. Drain only paths unlocked after the store first.
        // An outside join still waits for every predecessor. This ordering
        // neither hoists a declaration nor certifies its lifetime.
        if (!next && tail == suspended) suspended = 0;
        const auto id = next ? *next : suspended ? ready[--tail] : ready[head++];
        next.reset();
        Require(ordered < size);
        const bool captures_declaration = scope && position[id.value] == queued_capture;
        position[id.value] = static_cast<std::uint32_t>(ordered);
        result.order[ordered++] = id;
        const auto node = graph.Node(id);
        if (node.lexical_store && !suspended && head < tail) suspended = tail;
        const auto visit = [&](ControlNodeId target, bool continuation) {
          auto& assigned = owner[target.value];
          if (assigned && *assigned != c) throw ControlError::kCrossEntry;
          assigned = c;
          if (--incoming[target.value]) return;
          if (continuation) next = target;
          else {
            Require(tail < ready.size());
            ready[tail++] = target;
          }
        };
        for (std::uint32_t i = 0; i < node.arc_count; ++i) {
          quota.Work();
          visit(graph.Arc({node.first_arc.value + i}).target, node.arc_count == 1);
        }
        nested.Targets(id, [&](auto target) { visit(target, false); });
        if (captures_declaration)
          visit({scope->declaration.value}, false);
      }
      forest.components[c] = {entries[c], static_cast<std::uint32_t>(begin),
          static_cast<std::uint32_t>(ordered - begin)};
    }
  }
  if (ordered != size) throw ControlError::kCycle;
  for(std::uint32_t at=0;at<size;++at) {
    quota.Work();const auto id=result.order[at];const auto node=graph.Node(id);
    const auto require_label = [&](std::uint32_t target) {
      first[target]=first[target]?std::min(*first[target],at):at;
    };
    for(std::uint32_t i=0;i<node.arc_count;++i) {
      quota.Work();const auto target=position[graph.Arc({node.first_arc.value+i}).target.value];
      Require(target>at);
      if(target!=at+1)require_label(target);
    }
    // Even an adjacent continuation must have a label. A nested exit may
    // cross intervening executable statements inside its anchor.
    nested.Targets(id, [&](ControlNodeId target) {
      Require(position[target.value] > at);
      require_label(position[target.value]);
    });
  }
  if (scope) {
    const auto target = position[scope->declaration.value];
    for (const auto capture : scope->captures) {
      quota.Work();
      const auto at = position[capture.value];
      Require(at < target);
      first[target] = first[target] ? std::min(*first[target], at) : at;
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
    const ForwardLayout& layout,std::span<const ForwardComponent> components,ControlQuota& quota,
    std::span<const NestedForwardExit> exits) {
  const auto size=graph.NodeCount();
  Require(size && size<std::numeric_limits<std::uint32_t>::max() && !entries.empty() && entries.size()==components.size() && layout.order.size()==size &&
      layout.targets.size()==size && layout.openings.size()==size &&
      layout.next_opening.size()==layout.scopes.size());
  std::vector<std::uint32_t> position;
  std::vector<std::uint8_t> seen,opened;
  std::vector<ForwardScopeId> active;
  const NestedExitIndex nested(exits, size, quota);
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
    const auto verify_target = [&](ControlNodeId target, bool nested_exit) {
      Require(target.value < size && position[target.value] > i && position[target.value] < end);
      seen[target.value] = 1;
      if (nested_exit || position[target.value] != i + 1) {
        const auto scope = layout.targets[target.value];
        Require(scope && scope->value < layout.scopes.size() && layout.scopes[scope->value].first <= i);
      }
    };
    for(std::uint32_t e=0;e<node.arc_count;++e) {
      quota.Work();const auto edge=graph.Arc({node.first_arc.value+e});
      Require(edge.source == id && edge.successor == e);
      verify_target(edge.target, false);
    }
    nested.Targets(id, [&](ControlNodeId target) { verify_target(target, true); });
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
    const ForwardForestLayout& forest,ControlQuota& quota,std::span<const NestedForwardExit> exits) {
  VerifyForwardComponents(graph,entries,forest.layout,forest.components,quota,exits);
}
}
