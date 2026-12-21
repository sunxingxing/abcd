// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "forward_control.h"
#include "../phase_arena.h"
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
  ForwardTransfers(ControlGraphView view, std::span<const NestedForwardTransfer> transfers) {
    if (transfers.empty()) return;
    targets_.resize(view.NodeCount());
    exits.resize(transfers.size());
    for (std::size_t i = 0; i < transfers.size(); ++i) {
      const auto& transfer = transfers[i];
      Require(transfer.source.value < targets_.size() && transfer.source != transfer.exit.anchor &&
          transfer.source != transfer.exit.target && !targets_[transfer.source.value]);
      const auto node = view.Node(transfer.source);
      Require(!node.arc_count && node.termination == ControlTermination::kNormal);
      targets_[transfer.source.value] = &transfer;
      exits[i] = transfer.exit;
      if (transfer.replaces_port) ++replacements;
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
  std::size_t replacements = 0;

 private:
  std::vector<const NestedForwardTransfer*> targets_;
};
}
ControlPlan BuildForwardControlView(ControlGraphView view,std::span<const ControlNodeId> entries,
    std::span<const NestedForwardTransfer> transfers,
    std::optional<ForwardCaptureScopeDemand> scope, ForwardOrderGroups groups,
    std::span<const std::uint8_t> pinned) {
  const ForwardTransfers nested(view, transfers);
  ForwardRegions regions;auto forest=BuildForwardForestLayout(view,entries,nested.exits,scope,groups,pinned);
  regions.layout=std::move(forest.layout);regions.components=std::move(forest.components);
  const auto size=view.NodeCount(),scopes=regions.layout.scopes.size(),roots=entries.size();
  Require(size+scopes+roots<=std::numeric_limits<std::uint32_t>::max());
  Require(nested.replacements <= forest.transfer_count);
  const auto capacity=size+scopes+roots+(forest.transfer_count-nested.replacements);
  Require(capacity<=std::numeric_limits<std::uint32_t>::max());
  ControlPlan plan;plan.view=view.Kind();plan.revision=view.Revision();plan.cfg_revision=view.CfgRevision();
  plan.nodes.resize(capacity);plan.edges.resize(view.ArcCount());
  regions.regions.resize(scopes+roots);regions.entries.resize(roots);regions.outer={static_cast<std::uint32_t>(scopes)};
  std::vector<std::optional<ControlId>> tails;std::vector<ForwardScopeId> active;
  tails.resize(scopes+roots);active.resize(scopes+roots);
  for(std::uint32_t n=0;n<size;++n){plan.nodes[n].block={n};}
  for(std::uint32_t s=0;s<scopes+roots;++s) {
    const ControlId wrapper{static_cast<std::uint32_t>(size+s)};
    const auto first=s>=scopes?regions.components[s-scopes].first:regions.layout.scopes[s].first;
    regions.regions[s].wrapper=wrapper;
    if(s<scopes)regions.regions[s].target=analysis::WorkBlockId{regions.layout.scopes[s].target.value};
    plan.nodes[wrapper.value].block={regions.layout.order[first].value};
    regions.regions[s].prefix=plan.nodes[wrapper.value].block;
    plan.nodes[wrapper.value].synthetic=RegionControl{{s}};
  }
  for(std::uint32_t c=0;c<roots;++c){regions.entries[c]=regions.regions[scopes+c].wrapper;}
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
  PhaseArena scratch;
  std::pmr::vector<std::uint32_t> heights(&scratch);
  std::size_t component=0,tree=0;
  for(std::uint32_t at=0;at<size;++at) {
    if(at==regions.components[component].first+regions.components[component].count) {
      Require(depth==1);++component;Require(component<roots);active[0]={static_cast<std::uint32_t>(scopes+component)};
    }const auto id=regions.layout.order[at];
    if(const auto closing=regions.layout.targets[id.value]){Require(depth>1&&active[depth-1]==*closing);--depth;}
    for(auto scope=regions.layout.openings[at];scope;scope=regions.layout.next_opening[scope->value]) {
      append(regions.regions[scope->value].wrapper);Require(depth<active.size());active[depth++]=*scope;
    }
    append({id.value});
    if (tree < regions.layout.decisions.size() && regions.layout.decisions[tree].first == at) {
      const auto region = regions.layout.decisions[tree++];
      const auto end = region.end;
      // A shared continuation stays in the enclosing sequence. Its
      // edge events still belong to the original branch or arm tail.
      // Normal fallthrough leaves the arm, even when a wrapper closes
      // at the same position. Only append() may link the root's next.
      if (region.resumes) {
        const auto join = regions.layout.order[end];
        for (auto i = at; i < end; ++i) {
          const auto part = regions.layout.order[i];
          const auto site = view.Node(part);
          auto& row = plan.nodes[part.value];
          const auto child = [&](std::uint32_t e) -> std::optional<ControlId> {
            const auto target = view.Arc({site.first_arc.value + e}).target;
            if (target == join) return {};
            return ControlId{target.value};
          };
          if (site.arc_count == 1) row.next = child(0);
          else row.arms = ControlArms{child(0),child(1)};
        }
        at = end - 1;
        continue;
      }
      // The root terminates the current sequence. All inner children
      // are already original nodes. Keep both edge identities for phi
      // copies instead of allocating wrappers and transfer ports.
      // Reverse preorder reduces whole subtrees without a node index.
      // Both arms terminate, so neither needs a bounded continuation.
      for (auto i = end; i-- > at;) {
        const auto part = regions.layout.order[i];
        const auto site = view.Node(part);
        const auto target = [&](std::uint32_t edge) {
          return ControlId{view.Arc({site.first_arc.value + edge}).target.value};
        };
        auto& row = plan.nodes[part.value];
        if (!site.arc_count) heights.push_back(1);
        else if (site.arc_count == 1) row.next = target(0);
        else {
          Require(heights.size() >= 2);
          auto left = heights.back();
          heights.pop_back();
          auto right = heights.back();
          if (target(0).value != regions.layout.order[i+1].value) std::swap(left,right);
          const auto choice = ChooseTerminalLayout(left,right,std::min(left,right));
          heights.back() = choice.height;
          row.arms = ControlArms{target(0),target(1)};
          if (choice.use_follow) {
            auto& follow = left > right ? row.arms->taken : row.arms->fallthrough;
            row.next = follow;
            follow.reset();
          }
        }
      }
      Require(heights.size() == 1);
      heights.clear();
      at = end - 1;
      continue;
    }
    auto& node=plan.nodes[id.value];const auto original=view.Node(id);
    if(original.arc_count==analysis::kMaxNormalSuccessors)node.arms=ControlArms{};
    for(std::uint32_t e=0;e<original.arc_count;++e) {
      const analysis::EdgeId edge{original.first_arc.value+e};const auto target=view.Arc({edge.value}).target;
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
  Require(depth==1 && count==capacity);
  for(std::uint32_t e=0;e<view.ArcCount();++e) {
    const auto edge=view.Arc({e});const auto& owner=plan.nodes[edge.source.value];
    const auto placement=owner.arms?(edge.successor?EdgePlacement::kFallthrough:EdgePlacement::kTaken):
        owner.next?EdgePlacement::kNext:EdgePlacement::kJoin;
    plan.edges[e]={{e},{edge.source.value},placement};
  }
  plan.forward_regions=std::make_shared<ForwardRegions>(std::move(regions));return plan;
}
void VerifyForwardControlView(ControlGraphView view,std::span<const ControlNodeId> entries,
    const ControlPlan& plan,std::span<const NestedForwardTransfer> transfers) {
  Require(plan.forward_regions && plan.view==view.Kind() &&
      plan.revision==view.Revision() && plan.cfg_revision==view.CfgRevision() &&
      plan.loops.empty() && plan.forwarding.empty() && !plan.switches && plan.edges.size()==view.ArcCount());
  const auto& regions=*plan.forward_regions;const auto& layout=regions.layout;
  const ForwardTransfers nested(view, transfers);
  const auto transfers_needed=VerifyForwardComponents(view,entries,layout,regions.components,nested.exits);
  const auto size=view.NodeCount(),scopes=layout.scopes.size(),roots=entries.size();
  Require(regions.regions.size()==scopes+roots && regions.entries.size()==roots && regions.outer.value==scopes &&
      plan.entry==regions.regions[scopes].wrapper && transfers_needed>=nested.replacements &&
      plan.nodes.size()==size+scopes+roots+(transfers_needed-nested.replacements));
  std::vector<std::uint32_t> position;std::vector<std::uint8_t> seen,entered;
  position.resize(size);seen.resize(plan.nodes.size());entered.resize(scopes+roots);
  for(std::uint32_t i=0;i<size;++i){position[layout.order[i].value]=i;}
  struct Visit {std::optional<ControlId> cursor;std::optional<ForwardScopeId> leaving;};
  std::vector<Visit> pending;pending.resize(plan.nodes.size()+scopes+roots);
  std::size_t count=0,rank=0,tree=0;
  for(std::size_t c=roots;c-- >0;) {
    Require(regions.entries[c]==regions.regions[scopes+c].wrapper);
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
    const auto task=pending[--count];
    if(task.leaving) {
      const auto s=task.leaving->value;
      Require(rank==(s>=scopes?regions.components[s-scopes].first+regions.components[s-scopes].count:position[layout.scopes[s].target.value]));continue;
    }
    auto cursor=task.cursor;
    while(cursor) {
      const auto id=*cursor;Require(id.value<plan.nodes.size() && !seen[id.value]);seen[id.value]=1;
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
      if (tree < layout.decisions.size() && layout.decisions[tree].first == rank) {
        const auto region = layout.decisions[tree++];
        const auto end = region.end;
        // The interval checker proves that these physical edges form
        // a single tree. Compare every mapped child and placed edge
        // against the input. A lexical follow can replace exactly
        // one arm, and must reach that arm's original destination.
        for (auto i = rank; i < end; ++i) {
          const auto part = layout.order[i];
          const ControlId owner{part.value};
          if (i != rank) {
            Require(!seen[part.value]);
            seen[part.value] = 1;
          }
          const auto& row = plan.nodes[part.value];
          const auto site = view.Node(part);
          Require(row.block.value == part.value && !row.decision &&
                  std::holds_alternative<std::monostate>(row.synthetic) &&
                  row.arms.has_value() == (site.arc_count == 2));
          if (region.resumes) {
            if (row.arms && i != rank) Require(!row.next);
          } else if (row.arms) {
            const auto children = unsigned(row.arms->taken.has_value()) +
                unsigned(row.arms->fallthrough.has_value()) + unsigned(row.next.has_value());
            Require(children == 2);
          } else Require(row.next.has_value() == (site.arc_count == 1));
          for (std::uint32_t e = 0; e < site.arc_count; ++e) {
            const analysis::EdgeId edge{site.first_arc.value + e};
            const auto arc = view.Arc({edge.value});
            const auto arm = row.arms ? (e ? row.arms->fallthrough : row.arms->taken) : std::nullopt;
            const auto child = row.arms && region.resumes ? arm : (arm ? arm : row.next);
            const bool joins = region.resumes && arc.target == layout.order[end];
            if (joins) Require(!child);
            else Require(child == ControlId{arc.target.value});
            const auto placement = row.arms ? (e ? EdgePlacement::kFallthrough : EdgePlacement::kTaken) :
                (joins ? EdgePlacement::kJoin : EdgePlacement::kNext);
            Require(plan.edges[edge.value] == PlacedEdge{edge,owner,placement});
          }
        }
        rank = end;
        if (!region.resumes) break;
        cursor = node.next;
        continue;
      }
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
        const analysis::EdgeId edge{original.first_arc.value+e};const auto arc=view.Arc({edge.value});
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
  Require(rank==size && tree == layout.decisions.size());
  for(const auto value:seen){Require(value);}
  for(const auto value:entered){Require(value);}
}
ControlPlan BuildForwardControl(const analysis::ValueProgram& graph,
    std::span<const ControlScopeDemand> scopes) {
  Require(graph.phases.empty());
  const ControlNodeId entry{0};
  return BuildScopedForwardControl(ControlGraphView(graph), {&entry, 1}, {},
      {.normal_program = &graph, .scopes = scopes});
}
void VerifyForwardControl(const analysis::ValueProgram& graph,const ControlPlan& plan) {
  Require(graph.phases.empty());const ControlNodeId entry{0};
  if (plan.forward_regions && plan.forward_regions->value_regions) {
    VerifyForwardValueRegions(graph, plan);
    return;
  }
  VerifyForwardControlView(ControlGraphView(graph),{&entry,1},plan);
}
}
