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

// The layout verifier checks nesting and edge ownership in forward
// order. Consume its sparse closing ranks backwards alongside each
// decision tree, without a per-vertex join table.
class ReverseJoins {
 public:
  explicit ReverseJoins(const ForwardLayout& layout,
                        std::pmr::memory_resource* memory = std::pmr::get_default_resource())
      : layout_(layout), stack_(memory) {}
  void Begin(std::uint32_t end) {
    next_ = consumed_;
    while (consumed_ < layout_.local_joins.size() && layout_.local_joins[consumed_].end < end)
      ++consumed_;
    limit_ = consumed_;
  }
  const ForwardLocalJoin* At(std::uint32_t rank) {
    if (!stack_.empty() && stack_.back().first > rank) stack_.pop_back();
    if (limit_ > next_ && layout_.local_joins[limit_-1].end == rank + 1)
      stack_.push_back(layout_.local_joins[--limit_]);
    return stack_.empty() ? nullptr : &stack_.back();
  }
 private:
  const ForwardLayout& layout_;
  std::size_t next_ = 0, limit_ = 0, consumed_ = 0;
  std::pmr::vector<ForwardLocalJoin> stack_;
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
  std::optional<ControlId>* arm_entry = nullptr;
  const auto append=[&](ControlId id) {
    const auto scope=active[depth-1].value;
    if (arm_entry) {
      *arm_entry = id;
      arm_entry = nullptr;
    } else if(tails[scope])plan.nodes[tails[scope]->value].next=id;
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
  struct Arm { std::uint32_t height; bool resumes; };
  std::pmr::vector<Arm> arms(&scratch);
  ReverseJoins joins(regions.layout,&scratch);
  std::pmr::vector<ForwardGuard> guards(&scratch);
  std::size_t component=0,tree=0,guard_index=0;
  for(std::uint32_t at=0;at<size;++at) {
    if(at==regions.components[component].first+regions.components[component].count) {
      Require(depth==1);++component;Require(component<roots);active[0]={static_cast<std::uint32_t>(scopes+component)};
    }const auto id=regions.layout.order[at];
    while (!guards.empty() && guards.back().end == at) {
      // The body cannot fall through. Link the next wrapper or
      // executable node from the guard, never from the final arm node.
      tails[active[depth-1].value] = ControlId{regions.layout.order[guards.back().first].value};
      guards.pop_back();
    }
    if(const auto closing=regions.layout.targets[id.value]){Require(depth>1&&active[depth-1]==*closing);--depth;}
    for(auto scope=regions.layout.openings[at];scope;scope=regions.layout.next_opening[scope->value]) {
      append(regions.regions[scope->value].wrapper);Require(depth<active.size());active[depth++]=*scope;
    }
    append({id.value});
    if (guard_index < regions.layout.guards.size() && regions.layout.guards[guard_index].first == at) {
      guards.push_back(regions.layout.guards[guard_index++]);
      // The nodes array was sized before placement. The next append
      // may be a wrapper, so bind the slot, not the raw CFG successor.
      auto& branch = plan.nodes[id.value].arms.emplace();
      const auto taken = view.Arc(view.Node(id).first_arc).target;
      arm_entry = taken == regions.layout.order[at+1] ? &branch.taken : &branch.fallthrough;
      continue;
    }
    if (tree < regions.layout.decisions.size() && regions.layout.decisions[tree].first == at) {
      const auto region = regions.layout.decisions[tree++];
      const auto end = region.end;
      // The normal continuation stays outside this interval and may
      // close a wrapper. Only append() can install the root's successor.
      // Reverse preorder consumes each child once, including mixed arms
      // with a terminal branch and a path to the continuation.
      const auto outer_join = region.resumes ? regions.layout.order[end] : ControlNodeId{static_cast<std::uint32_t>(size)};
      joins.Begin(end);
      for (auto i = end; i-- > at;) {
        const auto* local = joins.At(i);
        const auto join = local ? regions.layout.order[local->end] : outer_join;
        const auto part = regions.layout.order[i];
        const auto site = view.Node(part);
        auto& row = plan.nodes[part.value];
        const auto target = [&](std::uint32_t e) -> std::optional<ControlId> {
          const auto id = view.Arc({site.first_arc.value + e}).target;
          if (id == join) return {};
          return ControlId{id.value};
        };
        if (!site.arc_count) {
          arms.push_back({1,false});
        } else if (site.arc_count == 1) {
          row.next = target(0);
          if (!row.next) arms.push_back({1,true});
        } else {
          row.arms = ControlArms{target(0),target(1)};
          const auto consume = [&](std::optional<ControlId> child) -> Arm {
            if (!child) return {0,true};
            Require(!arms.empty());
            const auto result = arms.back();
            arms.pop_back();
            return result;
          };
          // The ready order need not match the branch polarity.
          const bool reversed = row.arms->fallthrough && i + 1 < end &&
              row.arms->fallthrough->value == regions.layout.order[i+1].value;
          auto left = consume(reversed ? row.arms->fallthrough : row.arms->taken);
          auto right = consume(reversed ? row.arms->taken : row.arms->fallthrough);
          if (reversed) std::swap(left,right);
          const bool deeper_left = left.height > right.height;
          const auto nested = deeper_left ? right : left;
          const auto choice = ChooseTerminalLayout(left.height,right.height,nested.height);
          // A guard's body must terminate on every path. Otherwise it
          // could run the opposite arm before reaching the outer join.
          if (local && i == local->first) {
            // Both inputs bypass the join in their own rows. Consume
            // the continuation once, as a sibling of the entire fork.
            Require(!arms.empty() && (left.resumes || right.resumes));
            row.next = ControlId{join.value};
            auto& tail = arms.back();
            tail.height = std::max(tail.height, 1U + std::max(left.height,right.height));
            continue;
          }
          const bool follow = choice.use_follow && !nested.resumes && !(i == at && region.resumes);
          if (follow) {
            auto& child = deeper_left ? row.arms->taken : row.arms->fallthrough;
            row.next = child;
            child.reset();
          }
          arms.push_back({follow ? choice.height : 1U + std::max(left.height,right.height),
                          left.resumes || right.resumes});
        }
      }
      Require(arms.size() == 1 && arms.back().resumes == region.resumes);
      arms.clear();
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
  Require(depth==1 && count==capacity && guards.empty() && !arm_entry);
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
  PhaseArena scratch;
  ReverseJoins local_joins(layout,&scratch);
  std::pmr::vector<std::uint32_t> guard_ends(&scratch);
  std::size_t count=0,rank=0,tree=0,guard_index=0;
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
      if (guard_index < layout.guards.size() && layout.guards[guard_index].first == rank) {
        const auto guard = layout.guards[guard_index++];
        // The outer predicate or a closing label supplies the
        // continuation. Only its owner may have an explicit next.
        while (!guard_ends.empty() && guard_ends.back() <= rank) guard_ends.pop_back();
        const bool inherited = !guard_ends.empty() && guard_ends.back() == guard.end;
        if (!inherited) guard_ends.push_back(guard.end);
        const bool implicit = inherited || layout.targets[layout.order[guard.end].value].has_value();
        Require(std::holds_alternative<std::monostate>(node.synthetic) && node.arms &&
                node.next.has_value() == !implicit && count < pending.size());
        const auto original = view.Node({id.value});
        const bool taken = view.Arc(original.first_arc).target == layout.order[rank+1];
        const auto body = taken ? node.arms->taken : node.arms->fallthrough;
        Require(body && !(taken ? node.arms->fallthrough : node.arms->taken));
        for (unsigned e = 0; e < 2; ++e) {
          const analysis::EdgeId edge{original.first_arc.value + e};
          const auto& placed = plan.edges[edge.value];
          Require(placed.edge == edge && placed.owner == id &&
                  placed.placement == (e ? EdgePlacement::kFallthrough : EdgePlacement::kTaken));
          const auto in_body = (e == 0) == taken;
          if (!in_body && implicit) continue;
          const auto entry = in_body ? *body : *node.next;
          const auto at = in_body ? rank + 1 : guard.end;
          const auto opening = layout.openings[at];
          Require(entry == (opening ? regions.regions[opening->value].wrapper :
                            ControlId{layout.order[at].value}));
        }
        if (node.next) pending[count++] = {node.next,{}};
        cursor = body;
        ++rank;
        continue;
      }
      if (tree < layout.decisions.size() && layout.decisions[tree].first == rank) {
        const auto region = layout.decisions[tree++];
        const auto end = region.end;
        // Reconstruct normal reachability from physical arcs in reverse
        // order. Reuse the visitation byte: 1 is abrupt, 2 can resume.
        // A lexical follow is safe only after an entirely abrupt arm.
        local_joins.Begin(end);
        for (auto i = end; i-- > rank;) {
          const auto* local = local_joins.At(i);
          const bool fork = local && i == local->first;
          const auto part = layout.order[i];
          const ControlId owner{part.value};
          if (i != rank) Require(!seen[part.value]);
          const auto& row = plan.nodes[part.value];
          const auto site = view.Node(part);
          Require(row.block.value == part.value && !row.decision &&
                  std::holds_alternative<std::monostate>(row.synthetic) &&
                  row.arms.has_value() == (site.arc_count == 2));
          if (!site.arc_count) Require(!row.next);
          const bool outer = i == rank && region.resumes;
          if (fork) Require(row.arms && row.next == ControlId{layout.order[local->end].value});
          const bool follow = row.arms && row.next && !outer && !fork;
          if (follow) Require(row.arms->taken.has_value() != row.arms->fallthrough.has_value());
          bool resumes = false;
          for (std::uint32_t e = 0; e < site.arc_count; ++e) {
            const analysis::EdgeId edge{site.first_arc.value + e};
            const auto arc = view.Arc({edge.value});
            const auto arm = row.arms ? (e ? row.arms->fallthrough : row.arms->taken) : std::nullopt;
            const auto child = !row.arms || (follow && !arm) ? row.next : arm;
            const bool joins = local ? arc.target == layout.order[local->end] :
                region.resumes && arc.target == layout.order[end];
            if (joins) Require(!child);
            else Require(child == ControlId{arc.target.value} && seen[arc.target.value]);
            const bool reaches = joins || seen[arc.target.value] == 2;
            if (follow && arm) Require(!reaches);
            resumes |= reaches;
            const auto placement = row.arms ? (e ? EdgePlacement::kFallthrough : EdgePlacement::kTaken) :
                (joins ? EdgePlacement::kJoin : EdgePlacement::kNext);
            Require(plan.edges[edge.value] == PlacedEdge{edge,owner,placement});
          }
          if (fork) {
            Require(resumes && seen[row.next->value]);
            seen[part.value] = seen[row.next->value];
          } else seen[part.value] = resumes ? 2 : 1;
        }
        Require((seen[id.value] == 2) == region.resumes);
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
