// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "control_skeleton.h"
#include "forward_control.h"
#include "forward_value_regions.h"

#include <algorithm>
#include <bit>
#include <limits>

namespace abcd::source {
namespace {
using Error = ControlError;
void Require(bool condition, Error error) { if (!condition) throw error; }
struct LoopInterval { std::uint32_t begin = 0; std::uint32_t end = 0; };
struct LoopVisit { LoopId loop; bool leave; };

class LoopControlBuilder {
 public:
  LoopControlBuilder(ControlGraphView graph, std::span<const ScopedControlEntry> roots,
      ControlLoopLayout forest, std::span<const NestedForwardTransfer> transfers = {},
      std::span<const LoopExitConstraint> constraints = {})
      : graph_(graph), roots_(roots), forest_(std::move(forest)), transfers_(transfers),
        constraints_(constraints) {}
  void KeepNaturalBoundaries() { natural_boundaries_ = true; }
  ControlPlan Build(bool forward = false, std::span<const std::optional<LoopId>> backedges = {},
                    ControlFallback fallback = ControlFallback::kNone,
                    const analysis::ValueProgram* normal_program = nullptr,
                    std::span<const ControlScopeDemand> scopes = {},
                    std::optional<ForwardCaptureScopeDemand> capture = {}, ForwardOrderGroupIndex* groups = nullptr) {
    forward = forward || !transfers_.empty() || capture.has_value();
    ResolveLoopExits(backedges, graph_.Kind() == ControlViewKind::kNormal ||
        forward || fallback == ControlFallback::kForward);
    forward |= !forward_exits_.empty();
    Units(forward);
    // Original nodes retain their indices. Synthetic loop wrappers and
    // transfers have no independent source-region membership.
    const auto order = [&]() -> ForwardOrderGroups {
      if (!groups || groups->offsets.empty()) return {};
      Require(groups->offsets.size() == graph_.NodeCount() + 1 && View().NodeCount() >= graph_.NodeCount(),
          Error::kInvalidGraph);
      groups->offsets.resize(View().NodeCount() + 1, static_cast<std::uint32_t>(groups->groups.size()));
      return groups->View();
    };
    auto plan = [&] {
      if(forward) {
        const auto roots=ForwardEntries();
        std::vector<NestedForwardTransfer> translated;
        const auto transfers = ForwardTransfers(translated);
        // Preserve closed decisions in this loop projection before a forward
        // label can split their expression-valued arms. Original value joins
        // are still at their original block IDs in normal flow.
        return BuildScopedForwardControl(View(), roots, transfers,
            {.normal_program = normal_program, .scopes = scopes, .capture = capture, .groups = order()});
      }
      // The projection preserves original block IDs. Keep the declaration and
      // capture hints when structuring its regions; lifetime verification still
      // checks visibility and activation in the published tree.
      try { return BuildControlSkeleton(ControlGraphView{ControlProjection{
          graph_.Revision(), graph_.CfgRevision(), vertices_, links_}}, entries_, scopes); }
      catch (ControlFailure& failure) {
        if (fallback == ControlFallback::kForward && failure.kind == Error::kCrossEntry) {
          // Reuse the same loop projection. Exitless wrappers are terminal
          // only in the forward layout, where they have no next destination.
          for (std::uint32_t i = 0; i < forest_.loops.size(); ++i) {
            if (!exits_[i]) vertices_[Wrapper({i}).value].termination = ControlTermination::kExitless;
          }
          try {
            const auto roots = ForwardEntries();
            return BuildScopedForwardControl(View(), roots, {}, {.scopes = scopes, .groups = order()});
          } catch (Error error) {
            if (error == Error::kResourceLimit || error == Error::kWorkLimit) throw;
          }
        }
        const auto locate = [&](ControlLocation& location) {
          if (const auto* loop = std::get_if<LoopControl>(&synthetic_[location.node])) {
            location.origin = ControlOriginKind::kLoop; location.source = loop->loop.value;
          } else if (const auto* transfer = std::get_if<LoopTransfer>(&synthetic_[location.node])) {
            location.origin = ControlOriginKind::kLoopTransfer; location.source = transfer->loop.value;
          }
        };
        MapControlLocations(failure.control, locate);
        throw;
      }
    }();
    Publish(plan);
    return plan;
  }
  // Re-derive projection semantics from immutable CFG/loop analyses, then
  // check the published mapping before independent lexical/arc verification.
  // Never certify a candidate by rerunning its layout builder.
  void VerifyStructured(const ControlPlan& plan) {
    ResolveLoopExits({});
    CheckLoopMapping(plan);
    VerifyControlRegions(graph_, roots_, plan);
  }
  void Verify(const ControlPlan& plan, std::span<const std::optional<LoopId>> backedges) {
    ResolveLoopExits(backedges, true);
    Units(true);
    Require(plan.view==graph_.Kind() && plan.forward_regions && plan.forwarding.empty() && !plan.switches,Error::kInvalidGraph);
    const auto roots=ForwardEntries();
    std::vector<NestedForwardTransfer> translated;
    const auto transfers = ForwardTransfers(translated);
    CheckLoopMapping(plan);
    ControlPlan shadow;shadow.view=ControlViewKind::kProjection;shadow.revision=plan.revision;
    shadow.cfg_revision=plan.cfg_revision;shadow.entry=plan.entry;
    const auto copy=[&](auto& out,const auto& in){out.resize(in.size());std::copy(in.begin(),in.end(),out.begin());};
    copy(shadow.nodes,plan.nodes);shadow.edges.resize(links_.size());
    Require(plan.edges.size()==graph_.ArcCount(),Error::kInvalidGraph);
    std::copy(plan.edges.begin(),plan.edges.end(),shadow.edges.begin());
    auto regions=std::make_shared<ForwardRegions>();const auto& original=*plan.forward_regions;
    copy(regions->layout.decisions,original.layout.decisions);
    copy(regions->layout.guards,original.layout.guards);
    copy(regions->layout.local_joins,original.layout.local_joins);
    copy(regions->layout.order,original.layout.order);copy(regions->layout.scopes,original.layout.scopes);
    copy(regions->layout.targets,original.layout.targets);copy(regions->layout.openings,original.layout.openings);
    copy(regions->layout.next_opening,original.layout.next_opening);copy(regions->components,original.components);
    copy(regions->entries,original.entries);copy(regions->regions,original.regions);regions->outer=original.outer;
    regions->value_regions=original.value_regions;
    shadow.forward_regions=regions;
    MapForward(shadow,*regions,true);
    Require(shadow.nodes.size()>=synthetic_.size(),Error::kInvalidGraph);
    for(std::uint32_t i=0;i<synthetic_.size();++i) {
      auto& node=shadow.nodes[i];
      if (!RestoreExitPort(i, node)) {
        Require(node.synthetic==synthetic_[i] && node.block==Anchor(i),Error::kInvalidGraph);
        node.synthetic={};node.block={i};
      }
    }
    // Only loop-wrapper continuation arcs are synthetic. Their placements
    // follow the actual published wrapper, not an invented original EdgeId.
    for(std::uint32_t e=graph_.ArcCount();e<links_.size();++e) {
      const auto& link=links_[e];const auto& node=shadow.nodes[link.source.value];
      shadow.edges[e]={{e},{link.source.value},node.next?EdgePlacement::kNext:EdgePlacement::kJoin};
    }
    VerifyScopedForwardControl(View(), roots, transfers, shadow);
  }
 private:
  void CheckLoopMapping(const ControlPlan& plan) {
    Require(plan.loops.size() == forest_.loops.size(), Error::kInvalidGraph);
    for (std::uint32_t i = 0; i < plan.loops.size(); ++i) {
      Require(plan.loops[i] == Loop(i, plan), Error::kInvalidGraph);
    }
  }
  bool natural_boundaries_ = false;
  void ResolveLoopExits(std::span<const std::optional<LoopId>> backedges, bool forward = false) {
    try { ResolveExitOwners(backedges); }
    catch (Error error) {
      if (error != Error::kLoopExits || !forward ||
          (graph_.Kind() != ControlViewKind::kNormal && !forest_.ordinary_exception_projection &&
           constraints_.empty())) throw;
      // A loop can have more than one reachable landing in an enclosing
      // component. Reuse the existing label projector for those crossings.
      // A single known successor still uses the ordinary loop wrapper.
      forward_exits_.resize(exits_.size());
      std::fill(exits_.begin(), exits_.end(), std::nullopt);
      Exits(forward_exits_);
      bool any = false;
      for (std::size_t i = 0; i < exits_.size(); ++i) {
        if (forward_exits_[i]) { exits_[i].reset(); any = true; }
      }
      Require(any, error);
    }
    forest_.dominance = {};
    forest_.shared_dominance = nullptr;
    RetainNativeExhaustion(forward);
    // Ordinary projected loops can forward every explicit exit through
    // verified lexical ports. Native iterators also have an implicit
    // exhaustion path, which must retain its own continuation.
    if (graph_.Kind() == ControlViewKind::kProjection && !forward_exits_.empty()) {
      // Protocol ownership is local to an activation. An unrelated
      // ordinary loop has no implicit exhaustion to retain. Index the
      // innermost active iterator once for the explicit exits below.
      if (forest_.complete_iterator_exhaustions && !constraints_.empty()) {
        active_iterator_.resize(forest_.loops.size());
        const auto mark = [&](ControlNodeId header) {
          Require(header.value < headers_.size() && headers_[header.value], Error::kInvalidGraph);
          const auto loop = *headers_[header.value];
          active_iterator_[loop.value] = loop;
        };
        for (const auto& cut : constraints_) mark(cut.header);
        for (auto i = forest_.loops.size(); i-- > 0;) {
          const auto parent = forest_.loops[i].parent;
          if (parent && !active_iterator_[i]) active_iterator_[i] = active_iterator_[parent->value];
        }
        return;
      }
      // Lexical try ports with normal completion use wrapper.next.
      // Other nested completions still require separate cleanup ownership.
      // IndexLoops checked child-before-parent order.
      std::vector<bool> protected_body;
      if (forest_.ordinary_exception_projection) {
        protected_body.resize(forest_.loops.size());
        for (const auto& root : roots_) {
          if (!root.scope || root.normal_ports_only) continue;
          Require(root.scope->value < protected_body.size(), Error::kInvalidGraph);
          protected_body[root.scope->value] = true;
        }
      }
      for (std::size_t i = 0; i < forward_exits_.size(); ++i) {
        if (!protected_body.empty()) {
          if (!protected_body[i]) continue;
          if (const auto parent = forest_.loops[i].parent) protected_body[parent->value] = true;
        }
        Require(!forward_exits_[i] || (!retained_exhaustions_.empty() && retained_exhaustions_[i]),
            Error::kLoopExits);
      }
    }
  }
  void ResolveExitOwners(std::span<const std::optional<LoopId>> backedges) {
    IndexLoops();
    if (natural_boundaries_) {
      Require(graph_.Kind() == ControlViewKind::kNormal && constraints_.empty(), Error::kInvalidGraph);
      Exits();
      return;
    }
    try { Exits(); }
    catch (Error error) {
      if (error != Error::kLoopExits) throw;
      if (!backedges.empty() && NestExitLoops(backedges)) {
        std::fill(heads_.begin(), heads_.end(), std::nullopt);
        IndexLoops();
      }
      // Natural and projected loops share the same proof of exit prefix ownership.
      std::fill(exits_.begin(), exits_.end(), std::nullopt);
      auto narrower = ConvergeExits(true);
      std::vector<std::uint8_t> conflicts;
      conflicts.resize(exits_.size());
      Exits(conflicts);
      const bool needs_nesting = std::ranges::any_of(conflicts, [&](auto conflict) {
        return conflict != 0;
      });
      if (needs_nesting) {
        std::vector<std::optional<ControlNodeId>> original_parents;
        if (!forest_.Dominance().nodes.empty()) {
          original_parents.resize(graph_.NodeCount());
          for (const auto& loop : forest_.loops) if (loop.parent)
            original_parents[loop.header.value] = forest_.loops[loop.parent->value].header;
        }
        if (!NestDominatedExitLoops(conflicts)) {
          // Moving an enclosing-exit prefix into the outer scope can create
          // a second continuation for its source loop. Retain its inner scope
          // only where the complete arrival census proved that alternative.
          Require(!narrower.empty(), Error::kLoopExits);
          bool changed = false;
          for (std::size_t b = 0; b < narrower.size(); ++b) {
            // A private prefix can enter from several levels deeper than
            // the crossing loop that would otherwise gain another exit.
            const ControlNodeId target{static_cast<std::uint32_t>(b)};
            if (narrower[b] && conflicts[ExitOwner(*narrower[b], target).value]) {
              forest_.owners[b] = narrower[b];
              changed = true;
            }
          }
          Require(changed, Error::kLoopExits);
          std::fill(exits_.begin(), exits_.end(), std::nullopt);
          Exits();
          return;
        }
        auto original_owners = original_parents.empty() ? std::vector<std::optional<LoopId>>{} : forest_.owners;
        ReindexLoops();
        (void)ConvergeExits(false);
        Exits();
        // Removing an optional loop can move the exit before its bypass.
        // Recheck the shared continuation once against that earlier exit.
        // Bound the number of full graph passes independently of loop count.
        for (unsigned round = 0; round < 2 && KeepContinuationLoopsOutside(original_parents); ++round) {
          // The census may have absorbed prefixes under a speculative
          // parent. Reapply it to the original owners with the proved cut.
          forest_.owners = std::move(original_owners);
          RemapLoopRoots();
          if (round == 0) original_owners = forest_.owners;
          ReindexLoops();
          (void)ConvergeExits(false);
          Exits();
        }
      }
    }
  }
  ControlGraphView View() const {return ControlGraphView(ControlProjection{graph_.Revision(),graph_.CfgRevision(),vertices_,links_});}
  std::vector<ControlNodeId> ForwardEntries() {
    std::vector<ControlNodeId> result;result.resize(entries_.size());
    for(std::uint32_t i=0;i<entries_.size();++i){result[i]={entries_[i].value};}return result;
  }
  std::span<const NestedForwardTransfer> ForwardTransfers(std::vector<NestedForwardTransfer>& result) {
    if (transfers_.empty()) return exit_ports_;
    result.resize(transfers_.size() + exit_ports_.size());
    for (std::size_t i = 0; i < transfers_.size(); ++i) {
      const auto& transfer = transfers_[i];
      const auto anchor = transfer.exit.anchor;
      Require(anchor.value < graph_.NodeCount() && transfer.exit.target.value < graph_.NodeCount(),
          Error::kInvalidGraph);
      if (const auto loop = headers_[anchor.value]; loop && Inside(*loop, transfer.source) &&
          !Inside(*loop, transfer.exit.target)) {
        // The close stays in the iterator's body. Order its landing at
        // the outermost loop the transfer leaves, just as for an ordinary
        // exit. Its target can be outside several nested loop scopes.
        const auto owner = ExitOwner(*loop, transfer.exit.target);
        const auto target = EntryTarget(transfer.exit.target, forest_.loops[owner.value].parent);
        result[i] = {transfer.source, {{Wrapper(owner).value}, {target.value}}};
      } else {
        const auto target = EntryTarget(transfer.exit.target, forest_.owners[anchor.value]);
        result[i] = {transfer.source, {anchor, {target.value}}};
      }
    }
    for (std::size_t i = 0; i < exit_ports_.size(); ++i) {
      result[transfers_.size() + i] = exit_ports_[i];
    }
    return result;
  }
  const RegionTransferSource* ExitPortSource(std::uint32_t id) const {
    const auto* port = std::get_if<RegionTransfer>(&synthetic_[id]);
    return port ? &port->source : nullptr;
  }
  analysis::WorkBlockId Anchor(std::uint32_t id) const {
    Require(id<synthetic_.size(),Error::kInvalidGraph);
    if (const auto* port = ExitPortSource(id)) {
      if (const auto* edge = std::get_if<analysis::EdgeId>(port)) return {graph_.Arc({edge->value}).source.value};
      return {forest_.loops[std::get<LoopId>(*port).value].header.value};
    }
    if(const auto* wrapper=std::get_if<LoopControl>(&synthetic_[id]))return {forest_.loops[wrapper->loop.value].header.value};
    if(const auto* transfer=std::get_if<LoopTransfer>(&synthetic_[id])) {
      if(const auto* edge=std::get_if<analysis::EdgeId>(&transfer->source))return {graph_.Arc({edge->value}).source.value};
      return {forest_.loops[std::get<LoopId>(transfer->source).value].header.value};
    }
    return {id};
  }
  bool RestoreExitPort(std::uint32_t id, ControlNode& node) const {
    const auto* source = ExitPortSource(id);
    if (!source) return false;
    auto* transfer = std::get_if<RegionTransfer>(&node.synthetic);
    Require(transfer && transfer->source == *source && node.block == Anchor(id), Error::kInvalidGraph);
    transfer->source = analysis::WorkBlockId{id}; node.block = {id};
    return true;
  }
  ControlLoop Loop(std::uint32_t i,const ControlPlan& plan) const {
    const auto& loop=forest_.loops[i];ControlId body{loop.header.value};
    if(plan.forward_regions) {
      Require(roots_.size()+i<plan.forward_regions->entries.size(),Error::kInvalidGraph);
      body=plan.forward_regions->entries[roots_.size()+i];
    }
    return {{loop.header.value},loop.parent,body,Wrapper({i}),exits_[i]?std::optional<analysis::WorkBlockId>{{exits_[i]->value}}:std::nullopt};
  }
  // Projected loop links have no ABC EdgeId. A wrapper continuation becomes
  // LoopId provenance; only real block entries may move a declaration prefix
  // ahead of a label. Inverse checking must prove this mapping before mutation.
  void MapForward(ControlPlan& plan,ForwardRegions& regions,bool restore) {
    const auto scopes=regions.layout.scopes.size();
    Require(regions.value_regions || regions.regions.size()==scopes+regions.components.size(),Error::kInvalidGraph);
    for(std::uint32_t s=0;s<regions.regions.size();++s) {
      auto& region=regions.regions[s];
      Require(region.wrapper.value<plan.nodes.size(),Error::kInvalidGraph);
      const auto original = [&] {
        if (regions.value_regions) return ValueRegionAnchor(regions, {s});
        const auto first=s<scopes?regions.layout.scopes[s].first:regions.components[s-scopes].first;
        Require(first<regions.layout.order.size(),Error::kInvalidGraph);
        return ForwardValueAnchor{{regions.layout.order[first].value},
            s<scopes?std::optional{regions.layout.scopes[s].target}:std::nullopt};
      }();
      const auto id=original.prefix.value; const auto anchor=Anchor(id);
      const auto target = original.target ? std::optional{analysis::WorkBlockId{original.target->value}} : std::nullopt;
      const auto mapped=target?std::optional{Anchor(target->value)}:std::nullopt;
      const auto prefix=id<graph_.NodeCount()?std::optional{anchor}:std::nullopt;
      auto& node=plan.nodes[region.wrapper.value];
      if(restore)Require(node.block==anchor && region.target==mapped && region.prefix==prefix,Error::kInvalidGraph);
      node.block=restore?analysis::WorkBlockId{id}:anchor;region.target=restore?target:mapped;
      region.prefix=restore?std::optional{analysis::WorkBlockId{id}}:prefix;
    }
    for(std::uint32_t n=synthetic_.size();n<plan.nodes.size();++n) {
      auto& node=plan.nodes[n];auto* transfer=std::get_if<RegionTransfer>(&node.synthetic);
      if(!transfer){Require(std::holds_alternative<RegionControl>(node.synthetic),Error::kInvalidGraph);continue;}
      RegionTransferSource projected=transfer->source;
      if(restore) {
        if(const auto* loop=std::get_if<LoopId>(&transfer->source)) {
          Require(loop->value<forest_.loops.size() && vertices_[Wrapper(*loop).value].arc_count==1,Error::kInvalidGraph);
          projected=analysis::EdgeId{vertices_[Wrapper(*loop).value].first_arc.value};
        }
      }
      RegionTransferSource mapped=projected;std::uint32_t source=0;
      if(const auto* edge=std::get_if<analysis::EdgeId>(&projected)) {
        Require(edge->value<links_.size(),Error::kInvalidGraph);source=links_[edge->value].source.value;
        if(edge->value>=graph_.ArcCount()) {
          const auto* wrapper=std::get_if<LoopControl>(&synthetic_[source]);Require(wrapper,Error::kInvalidGraph);mapped=wrapper->loop;
        }
      }else {
        const auto* block=std::get_if<analysis::WorkBlockId>(&projected);
        Require(block && block->value<graph_.NodeCount(),Error::kInvalidGraph);source=block->value;
      }
      const auto anchor=Anchor(source);
      if(restore)Require(node.block==anchor && transfer->source==mapped,Error::kInvalidGraph);
      node.block=restore?analysis::WorkBlockId{source}:anchor;transfer->source=restore?projected:mapped;
    }
  }
  void Publish(ControlPlan& plan) {
    if(plan.forward_regions) {
      // Still exclusively builder-owned: no published immutable reader exists.
      Require(plan.forward_regions.use_count()==1,Error::kInvalidGraph);
      auto regions = std::const_pointer_cast<ForwardRegions>(plan.forward_regions);
      regions->natural_loop_boundaries = natural_boundaries_;
      MapForward(plan, *regions, false);
    }
    plan.view=graph_.Kind();
    for(std::uint32_t i=0;i<synthetic_.size();++i) {
      auto& node = plan.nodes[i];
      if (const auto* source = ExitPortSource(i)) {
        auto* transfer = std::get_if<RegionTransfer>(&node.synthetic);
        Require(transfer && transfer->source == RegionTransferSource{analysis::WorkBlockId{i}}, Error::kInvalidGraph);
        transfer->source = *source;
      } else node.synthetic = synthetic_[i];
      node.block = Anchor(i);
    }
    plan.edges.resize(graph_.ArcCount());plan.loops.resize(forest_.loops.size());
    for(std::uint32_t i=0;i<forest_.loops.size();++i){plan.loops[i]=Loop(i,plan);}
  }
  void IndexLoops() {
    const auto count = forest_.loops.size();
    Require(count != 0, Error::kCycle);
    Require(count <= std::numeric_limits<std::size_t>::max() / 2, Error::kResourceLimit);
    intervals_.resize(count);
    heads_.resize(count + 1);
    siblings_.resize(count);
    visits_.resize(count * 2);
    exits_.resize(count);
    headers_.resize(graph_.NodeCount());
    for (std::size_t i = 0; i < count; ++i) {
      const auto& loop = forest_.loops[i];
      const auto parent = loop.parent ? loop.parent->value : count;
      Require(parent > i && parent <= count, Error::kInvalidGraph);
      siblings_[i] = heads_[parent]; heads_[parent] = LoopId{static_cast<std::uint32_t>(i)};
      headers_[loop.header.value] = LoopId{static_cast<std::uint32_t>(i)};
    }
    std::size_t pending = 0;
    for (auto root = heads_[count]; root; root = siblings_[root->value]) {
      visits_[pending++] = {*root, false};
    }
    std::uint32_t stamp = 0;
    while (pending != 0) {
      const auto visit = visits_[--pending];
      auto& interval = intervals_[visit.loop.value];
      if (visit.leave) { interval.end = stamp; continue; }
      interval.begin = stamp++;
      visits_[pending++] = {visit.loop, true};
      for (auto child = heads_[visit.loop.value]; child; child = siblings_[child->value]) {
        Require(pending < visits_.size(), Error::kResourceLimit);
        visits_[pending++] = {*child, false};
      }
    }
    // Binary lifting locates the outermost crossed loop in logarithmic time;
    // never walk the entire ancestor chain separately for each exit edge.
    levels_ = std::bit_width(count);
    Require(count <= std::numeric_limits<std::size_t>::max() / levels_, Error::kResourceLimit);
    ancestors_.resize(count * levels_);
    for (std::size_t i = count; i-- > 0;) {
      ancestors_[i * levels_] = forest_.loops[i].parent;
      for (std::size_t level = 1; level < levels_; ++level) {
        const auto ancestor = ancestors_[i * levels_ + level - 1];
        ancestors_[i * levels_ + level] = ancestor
            ? ancestors_[ancestor->value * levels_ + level - 1] : std::nullopt;
      }
    }
  }
  void ReindexLoops() {
    std::fill(heads_.begin(), heads_.end(), std::nullopt);
    std::fill(exits_.begin(), exits_.end(), std::nullopt);
    IndexLoops();
  }
  bool Inside(LoopId loop, ControlNodeId block) const {
    const auto owner = forest_.owners[block.value];
    return owner && Encloses(loop, *owner);
  }
  bool Encloses(LoopId loop, LoopId owner) const {
    const auto& outer = intervals_[loop.value];
    const auto inner = intervals_[owner.value].begin;
    return outer.begin <= inner && inner < outer.end;
  }
  std::optional<LoopId> CommonScope(std::optional<LoopId> left, std::optional<LoopId> right) {
    if (!left || !right) return std::nullopt;
    if (Encloses(*left, *right)) return left;
    for (std::size_t level = levels_; level-- > 0;) {
      const auto ancestor = ancestors_[left->value * levels_ + level];
      if (ancestor && !Encloses(*ancestor, *right)) left = ancestor;
    }
    return forest_.loops[left->value].parent;
  }
  // Natural membership ends at backedges. A loop executed only on another
  // loop's break path has no backedge to that outer header, but every external
  // entry into its natural header can still prove an enclosing lexical scope.
  // Keep natural membership and each real edge unchanged. The region verifier
  // checks the rebuilt wrapper entry, continuations and transfers against them.
  bool NestExitLoops(std::span<const std::optional<LoopId>> backedges) {
    Require(backedges.size() == graph_.ArcCount(), Error::kInvalidGraph);
    std::vector<std::optional<LoopId>> entry_scopes;
    std::vector<bool> seen;
    entry_scopes.resize(forest_.loops.size());
    seen.resize(forest_.loops.size());
    for (const auto& root : roots_) {
      if (const auto header = headers_[root.node.value]) {
        entry_scopes[header->value] = root.scope;
        seen[header->value] = true;
      }
    }
    for (std::uint32_t e = 0; e < graph_.ArcCount(); ++e) {
      const auto edge = graph_.Arc({e});
      const auto target = headers_[edge.target.value];
      if (!target || backedges[e] == target) continue;
      const auto scope = forest_.owners[edge.source.value];
      auto& common = entry_scopes[target->value];
      common = seen[target->value] ? CommonScope(common, scope) : scope;
      seen[target->value] = true;
    }
    bool changed = false;
    for (std::uint32_t l = 0; l < forest_.loops.size(); ++l) {
      const auto parent = entry_scopes[l];
      auto& enclosing = forest_.loops[l].parent;
      // Reverse dominator preorder numbers a dominated header first. Keep
      // existing natural ancestors and add only a strictly enclosing scope.
      if (!parent || parent->value <= l || parent == enclosing ||
          (enclosing && !Encloses(*enclosing, *parent))) continue;
      enclosing = parent;
      changed = true;
    }
    return changed;
  }
  bool NestDominatedExitLoops(std::span<const std::uint8_t> conflicts) {
    // In a protocol projection the original header intervals may survive
    // after the node dominance proof was invalidated. A header still entered
    // from outside every loop must remain accessible at its original level.
    std::vector<bool> external;
    if (forest_.complete_iterator_exhaustions && !constraints_.empty() && forest_.Dominance().nodes.empty()) {
      external.resize(forest_.loops.size());
      for (std::uint32_t e = 0; e < graph_.ArcCount(); ++e) {
        const auto arc = graph_.Arc({e});
        const auto header = headers_[arc.target.value];
        if (header && !forest_.owners[arc.source.value]) external[header->value] = true;
      }
    }
    // An exit-only sequence may contain several natural loops separated by
    // corridors. Original dominance excludes independent entries across the
    // whole sequence before the corridor census assigns individual blocks.
    // A projected catch can remap loop IDs independently of their original
    // dominance intervals. Visit the intervals, then check the new ownership
    // against every original edge and scoped entry.
    const auto count = forest_.loops.size();
    std::vector<LoopId> scopes, order;
    scopes.resize(count); order.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) { order[i] = {i}; }
    std::sort(order.begin(), order.end(), [&](LoopId a, LoopId b) {
      return forest_.loops[a.value].dominance_begin < forest_.loops[b.value].dominance_begin;
    });
    std::size_t depth = 0;
    bool changed = false, reordered = false;
    for (const auto loop : order) {
      auto& layout = forest_.loops[loop.value];
      while (depth && layout.dominance_begin >= forest_.loops[scopes[depth - 1].value].dominance_end) {
        --depth;
      }
      if (depth) {
        const auto enclosing = scopes[depth - 1];
        if ((external.empty() || !external[loop.value]) &&
            !Encloses(enclosing, loop) && !Encloses(loop, enclosing) &&
            (!layout.parent || Encloses(*layout.parent, enclosing))) {
          layout.parent = enclosing;
          changed = true;
          reordered |= enclosing < loop;
        }
      }
      if (conflicts[loop.value]) scopes[depth++] = loop;
    }
    if (reordered) RemapLoopRoots();
    return changed;
  }
  void RemapLoopRoots() {
    const auto remap = OrderLoopParents(forest_);
    ordered_roots_.resize(roots_.size());
    for (std::size_t i = 0; i < roots_.size(); ++i) {
      ordered_roots_[i] = roots_[i];
      if (const auto scope = roots_[i].scope) {
        Require(scope->value < remap.size(), Error::kInvalidGraph);
        ordered_roots_[i].scope = remap[scope->value];
      }
    }
    roots_ = ordered_roots_;
  }
  bool KeepContinuationLoopsOutside(std::span<const std::optional<ControlNodeId>> original_parents) {
    if (original_parents.empty()) return false;
    bool changed = false;
    for (auto& loop : forest_.loops) {
      if (!loop.parent) continue;
      const auto original = original_parents[loop.header.value];
      const auto parent_header = forest_.loops[loop.parent->value].header;
      if (original == parent_header) continue;
      const auto exit = exits_[loop.parent->value];
      // Header dominance permits an exit-only child, but a normal exit
      // that dominates that child orders its entry after the parent ends.
      // Consult the original node intervals, never the lexical intervals
      // of the tentative nesting. Natural membership is left intact.
      if (!exit || !forest_.Dominance().Dominates({parent_header.value}, {exit->value}) ||
          !forest_.Dominance().Dominates({exit->value}, {loop.header.value})) continue;
      loop.parent = original ? headers_[original->value] : std::nullopt;
      changed = true;
    }
    return changed;
  }
  std::vector<std::optional<LoopId>> ConvergeExits(bool refine) {
    std::vector<std::optional<EnclosingLoopExit>> enclosing_exits;
    enclosing_exits.resize(graph_.ArcCount());
    for (std::uint32_t e = 0; e < graph_.ArcCount(); ++e) {
      const auto edge = graph_.Arc({e});
      const auto source = forest_.owners[edge.source.value];
      if (!source || Inside(*source, edge.target)) continue;
      const auto header = headers_[edge.target.value];
      if (header && Inside(*header, edge.source)) {
        enclosing_exits[e] = EnclosingLoopExit{*source, {}};
      } else if (const auto owner = ExitOwner(*source, edge.target); owner != source) {
        enclosing_exits[e] = EnclosingLoopExit{*source, owner};
      }
    }
    std::vector<ControlNodeId> entries;
    entries.resize(roots_.size());
    for (std::size_t i = 0; i < roots_.size(); ++i) {
      entries[i] = roots_[i].node;
    }
    std::vector<std::optional<LoopId>> narrower;
    ExtendLoopExitCorridors(graph_, entries, forest_, constraints_, enclosing_exits, refine ? &narrower : nullptr);
    return narrower;
  }
  void Exit(LoopId loop, ControlNodeId target, std::span<std::uint8_t> conflicts) {
    auto& exit = exits_[loop.value];
    if (!exit || *exit == target) {
      exit = target;
    } else {
      Require(!conflicts.empty(), Error::kLoopExits);
      conflicts[loop.value] = 1;
    }
  }
  LoopId ExitOwner(LoopId loop, ControlNodeId target) {
    Require(!Inside(loop, target), Error::kLoopExits);
    for (std::size_t level = levels_; level-- > 0;) {
      const auto ancestor = ancestors_[loop.value * levels_ + level];
      if (ancestor && !Inside(*ancestor, target)) loop = *ancestor;
    }
    return loop;
  }
  void Exits(std::span<std::uint8_t> conflicts = {}) {
    for (std::uint32_t i = 0; i < graph_.ArcCount(); ++i) {
      const auto edge = graph_.Arc({i});
      const auto owner = forest_.owners[edge.source.value];
      // An edge to an enclosing header is an abrupt continue, not an inner
      // loop's normal successor. It must retain its exact outer owner.
      const auto header = headers_[edge.target.value];
      if (owner && header && Inside(*header, edge.source)) continue;
      // Assign a cross-nesting edge to the loop it actually exits. Intermediate
      // loops need no made-up fallthrough port: the AST emits break outer.
      if (owner && !Inside(*owner, edge.target))
        Exit(ExitOwner(*owner, edge.target), edge.target, conflicts);
    }
  }
  void RetainNativeExhaustion(bool forward) {
    for (const auto& constraint : constraints_) {
      Require(constraint.header.value < headers_.size() && constraint.source.value < graph_.NodeCount() &&
          headers_[constraint.header.value], Error::kInvalidGraph);
      const auto scope = *headers_[constraint.header.value];
      const auto parent = forest_.loops[scope.value].parent;
      const bool forwarded = !forward_exits_.empty() && forward_exits_[scope.value];
      if (!parent && !forwarded) continue;
      const auto& source = graph_.Node(constraint.source);
      for (std::uint8_t e = 0; e < source.arc_count; ++e) {
        const ControlArcId id{source.first_arc.value + e};
        const auto arc = graph_.Arc(id);
        if (arc.kind != constraint.kind) continue;
        const auto destination = headers_[arc.target.value];
        const bool continues_enclosing = parent && destination && Encloses(*destination, *parent);
        if (!forwarded && !continues_enclosing && Inside(*parent, arc.target)) continue;
        // Exhaustion is the native wrapper's implicit continuation. A
        // competing exit keeps its original edge through the same forward
        // ports used when exit discovery finds multiple destinations.
        Require(forest_.owners[arc.source.value] == scope, Error::kLoopExits);
        if (exits_[scope.value] && exits_[scope.value] != arc.target) {
          Require(forward, Error::kLoopExits);
          if (forward_exits_.empty()) forward_exits_.resize(exits_.size());
          forward_exits_[scope.value] = 1;
        }
        if (retained_exhaustions_.empty()) retained_exhaustions_.resize(forest_.loops.size());
        Require(!retained_exhaustions_[scope.value], Error::kInvalidGraph);
        retained_exhaustions_[scope.value] = id;
        exits_[scope.value] = arc.target;
      }
    }
  }
  ControlId Wrapper(LoopId loop) const {
    return {static_cast<std::uint32_t>(graph_.NodeCount() + loop.value)};
  }
  ControlId Transfer(LoopId loop, LoopTransferKind kind, ControlTransferSource source) {
    Require(unit_count_ < synthetic_.size(), Error::kResourceLimit);
    const ControlId id{unit_count_++};
    synthetic_[id.value] = LoopTransfer{loop, kind, source};
    vertices_[id.value].MarkAbrupt(kind == LoopTransferKind::kBreak ?
        AbruptKind::kBreak : AbruptKind::kContinue);
    return id;
  }
  ControlId ForwardExit(LoopId loop, ControlNodeId target, ControlTransferSource original) {
    Require(unit_count_ < synthetic_.size(), Error::kResourceLimit);
    const ControlId port{unit_count_++};
    // Keep the original arc or the completed inner loop. A wrapper
    // continuation is source control and has no additional raw edge.
    const auto source = std::visit([](auto value) -> RegionTransferSource { return value; }, original);
    synthetic_[port.value] = RegionTransfer{{}, source};
    const auto entry = EntryTarget(target, forest_.loops[loop.value].parent);
    if (exit_ports_.size() == exit_ports_.capacity()) {
      const auto old = exit_ports_.capacity();
      const auto size = std::min(graph_.ArcCount(), old ? 2 * old : 1);
      Require(size > old, Error::kResourceLimit);
      exit_ports_.reserve(size);
    }
    exit_ports_.push_back({{port.value}, {{Wrapper(loop).value}, {entry.value}}, true});
    return port;
  }
  ControlId Target(ControlNodeId block, std::optional<LoopId> scope,
      ControlTransferSource source) {
    const auto* edge = std::get_if<analysis::EdgeId>(&source);
    if (scope && edge && !retained_exhaustions_.empty() &&
        retained_exhaustions_[scope->value] == ControlArcId{edge->value}) {
      Require(exits_[scope->value] == block, Error::kInvalidGraph);
      return Transfer(*scope, LoopTransferKind::kBreak, source);
    }
    const auto header = headers_[block.value];
    if (scope && header && Inside(*header, forest_.loops[scope->value].header))
      return Transfer(*header, LoopTransferKind::kContinue, source);
    if (scope && !Inside(*scope, block)) {
      const auto owner = ExitOwner(*scope, block);
      if (!forward_exits_.empty() && forward_exits_[owner.value] && exits_[owner.value] != block) {
        if (!active_iterator_.empty() &&
            (retained_exhaustions_.empty() || !retained_exhaustions_[owner.value])) {
          // An ordinary label cannot replace a close. A completed inner
          // wrapper already executes in its parent's scope. A raw edge
          // also has to be free of any pending abrupt completion.
          const auto parent = forest_.loops[owner.value].parent;
          const auto enclosing = parent ? active_iterator_[parent->value] : std::nullopt;
          Require(active_iterator_[scope->value] == enclosing, Error::kLoopExits);
          if (edge) {
            const auto& node = graph_.Node(graph_.Arc({edge->value}).source);
            Require(node.termination == ControlTermination::kNormal &&
                    node.completion == ControlCompletion::kOrdinary, Error::kLoopExits);
          }
        }
        return ForwardExit(owner, block, source);
      }
      Require(exits_[owner.value] == block, Error::kLoopExits);
      return Transfer(owner, LoopTransferKind::kBreak, source);
    }
    return EntryTarget(block, scope);
  }
  ControlId EntryTarget(ControlNodeId block, std::optional<LoopId> scope) const {
    if (forest_.owners[block.value] == scope) return {block.value};
    const auto loop = headers_[block.value];
    Require(loop && forest_.loops[loop->value].parent == scope, Error::kCrossEntry);
    return Wrapper(*loop);
  }
  void Units(bool forward=false) {
    constexpr auto kMaxId = std::numeric_limits<std::uint32_t>::max();
    Require(forest_.loops.size() <= (kMaxId - graph_.NodeCount()) / 2 &&
        graph_.ArcCount() <= kMaxId - graph_.NodeCount() - forest_.loops.size() * 2,
        Error::kResourceLimit);
    const auto capacity = graph_.NodeCount() + forest_.loops.size() * 2 + graph_.ArcCount();
    vertices_.resize(capacity);
    synthetic_.resize(capacity);
    links_.resize(graph_.ArcCount() + forest_.loops.size());
    entries_.resize(forest_.loops.size() + roots_.size());
    unit_count_ = static_cast<std::uint32_t>(graph_.NodeCount() + forest_.loops.size());
    std::uint32_t edge_count = 0;
    for (std::uint32_t b = 0; b < graph_.NodeCount(); ++b) {
      auto& block = vertices_[b];
      block = graph_.Node({b});
      block.first_arc = {edge_count};
      for (std::uint8_t e = 0; e < block.arc_count; ++e) {
        const auto& edge = graph_.Arc({edge_count});
        const auto target = Target(edge.target, forest_.owners[b], analysis::EdgeId{edge_count});
        links_[edge_count++] = {{b}, {target.value}, edge.kind, e};
      }
    }
    for (std::uint32_t i = 0; i < forest_.loops.size(); ++i) {
      const LoopId loop{i};
      const auto id = Wrapper(loop);
      synthetic_[id.value] = LoopControl{loop};
      auto& block = vertices_[id.value];
      block.first_arc = {edge_count};
      // The exit arc summarizes a structured loop that must stay a statement.
      block.prefix = ControlPrefixPlacement::kRegion;
      if (exits_[i]) {
        const auto target = Target(*exits_[i], forest_.loops[i].parent, loop);
        links_[edge_count++] = {{id.value}, {target.value}, analysis::FlowEdgeKind::kTaken, 0};
        block.arc_count = 1;
      }
      if(forward && !exits_[i])block.termination=ControlTermination::kExitless;
      entries_[i + roots_.size()] = {forest_.loops[i].header.value};
    }
    for (std::size_t i = graph_.NodeCount() + forest_.loops.size(); i < unit_count_; ++i) {
      vertices_[i].first_arc = {edge_count};
    }
    for (std::size_t i = 0; i < roots_.size(); ++i) {
      const auto node = roots_[i].node;
      const auto scope = roots_[i].scope;
      if (forest_.owners[node.value] != scope) {
        const auto root = headers_[node.value];
        Require(root && forest_.loops[root->value].parent == scope, Error::kCrossEntry);
        entries_[i] = Wrapper(*root);
      } else entries_[i] = {node.value};
    }
    vertices_.resize(unit_count_); synthetic_.resize(unit_count_); links_.resize(edge_count);
  }
  ControlGraphView graph_;
  std::span<const ScopedControlEntry> roots_;
  std::vector<ScopedControlEntry> ordered_roots_;
  ControlLoopLayout forest_;
  std::span<const NestedForwardTransfer> transfers_;
  std::span<const LoopExitConstraint> constraints_;
  std::vector<ControlVertex> vertices_;
  std::vector<ControlLink> links_;
  std::vector<LoopInterval> intervals_;
  std::vector<std::optional<LoopId>> heads_, siblings_, headers_;
  std::vector<std::optional<LoopId>> ancestors_;
  std::size_t levels_ = 0;
  std::vector<LoopVisit> visits_;
  std::vector<std::optional<ControlNodeId>> exits_;
  std::vector<std::optional<LoopId>> active_iterator_;
  std::vector<std::uint8_t> forward_exits_;
  std::vector<NestedForwardTransfer> exit_ports_;
  std::vector<std::optional<ControlArcId>> retained_exhaustions_;
  std::vector<ControlSynthetic> synthetic_;
  std::vector<ControlId> entries_;
  std::uint32_t unit_count_ = 0;
};
struct LoopBackedges {
  std::vector<std::optional<LoopId>> local;
  const LoopForest* shared = nullptr;
  std::span<const std::optional<LoopId>> View() const {
    return shared ? shared->backedges : local;
  }
};
LoopBackedges DiscoverLoopLayout(ControlGraphView graph,
    std::span<const ControlNodeId> entries, ControlLoopLayout& layout,
    std::span<const ControlScopeDemand> scopes = {}) {
  auto found = DiscoverControlLoops(graph, entries, &layout.dominance);
  if (const auto* error = std::get_if<LoopError>(&found)) {
    switch (*error) {
      case LoopError::kInvalidGraph: throw Error::kInvalidGraph;
      case LoopError::kUnreachable: throw Error::kUncoveredBlock;
      case LoopError::kIrreducible: throw Error::kIrreducible;
      case LoopError::kResourceLimit: throw Error::kResourceLimit;
      case LoopError::kWorkLimit: throw Error::kWorkLimit;
    }
  }
  auto& discovery = std::get<LoopDiscovery>(found);
  if (discovery.shared) {
    // Lexical extension and reparenting are candidate-local. Backedges
    // and original dominance stay immutable throughout exit resolution.
    layout.loops = discovery.shared->loops;
    layout.owners = discovery.shared->owners;
    layout.shared_dominance = discovery.shared_dominance;
  } else {
    layout.loops = std::move(discovery.local.loops);
    layout.owners = std::move(discovery.local.owners);
  }
  ExtendLoopExitCorridors(graph, entries, layout, {}, {}, nullptr, {}, scopes);
  return {std::move(discovery.local.backedges),discovery.shared};
}
}  // namespace

std::vector<LoopId> OrderLoopParents(ControlLoopLayout& layout) {
  const auto count = layout.loops.size();
  std::vector<std::size_t> children;
  std::vector<LoopId> order, remap;
  children.resize(count); order.resize(count); remap.resize(count);
  for (const auto& loop : layout.loops) {
    if (loop.parent) {
      Require(loop.parent->value < count, Error::kInvalidGraph);
      ++children[loop.parent->value];
    }
  }
  std::size_t first = 0, last = 0;
  for (std::uint32_t i = 0; i < count; ++i) {
    if (children[i] == 0) order[last++] = {i};
  }
  while (first < last) {
    const auto id = order[first];
    remap[id.value] = {static_cast<std::uint32_t>(first++)};
    const auto parent = layout.loops[id.value].parent;
    if (parent && --children[parent->value] == 0) order[last++] = *parent;
  }
  Require(last == count, Error::kInvalidGraph);
  std::vector<NaturalLoop> loops;
  loops.resize(count);
  for (std::size_t i = 0; i < count; ++i) {
    loops[i] = layout.loops[order[i].value];
    if (loops[i].parent) loops[i].parent = remap[loops[i].parent->value];
  }
  for (auto& owner : layout.owners) {
    if (owner) {
      Require(owner->value < count, Error::kInvalidGraph);
      owner = remap[owner->value];
    }
  }
  layout.loops = std::move(loops);
  return remap;
}

ControlPlan BuildLoopControl(const analysis::ValueProgram& graph, std::span<const ControlScopeDemand> scopes) {
  Require(graph.phases.empty(), Error::kInvalidGraph);
  constexpr ControlNodeId root{0};
  return BuildLoopControl(ControlGraphView{graph}, {&root, 1}, scopes);
}
ControlPlan BuildLoopControl(ControlGraphView graph,
    std::span<const ControlNodeId> entries, std::span<const ControlScopeDemand> scopes) {
  ControlLoopLayout layout;
  const auto backedges = DiscoverLoopLayout(graph, entries, layout, scopes);
  std::vector<ScopedControlEntry> scoped;
  scoped.resize(entries.size());
  for (std::size_t i = 0; i < entries.size(); ++i) scoped[i] = {entries[i], {}};
  return LoopControlBuilder(graph, scoped, std::move(layout))
      .Build(false, backedges.View(), ControlFallback::kNone, {}, scopes);
}
ControlPlan BuildLoopControl(ControlGraphView graph, std::span<const ScopedControlEntry> entries,
    ControlLoopLayout loops, ControlFallback fallback,
    std::span<const NestedForwardTransfer> transfers, std::span<const LoopExitConstraint> constraints,
    std::optional<ForwardCaptureScopeDemand> capture, ForwardOrderGroupIndex* groups) {
  Require(loops.owners.size() == graph.NodeCount(), Error::kInvalidGraph);
  return LoopControlBuilder(graph, entries, std::move(loops), transfers, constraints)
      .Build(false, {}, fallback, {}, {}, capture, groups);
}
void VerifyScopedLoopControl(ControlGraphView graph, std::span<const ScopedControlEntry> entries,
    ControlLoopLayout loops, const ControlPlan& plan, std::span<const LoopExitConstraint> constraints) {
  Require(!plan.forward_regions && plan.loops.size() == loops.loops.size() &&
      loops.owners.size() == graph.NodeCount(), Error::kInvalidGraph);
  const bool original = std::equal(plan.loops.begin(), plan.loops.end(), loops.loops.begin(),
      [&](const ControlLoop& actual, const NaturalLoop& expected) {
        return actual.header.value == expected.header.value && actual.parent == expected.parent;
      });
  // Replay the exit proof only for a proposed refinement of the input forest.
  if (original) {
    VerifyControlRegions(graph, entries, plan);
    return;
  }
  LoopControlBuilder(graph, entries, std::move(loops), {}, constraints).VerifyStructured(plan);
}
void VerifyLoopForwardControl(ControlGraphView graph, std::span<const ScopedControlEntry> entries,
    ControlLoopLayout loops, const ControlPlan& plan, std::span<const NestedForwardTransfer> transfers, std::span<const LoopExitConstraint> constraints) {
  Require(loops.owners.size() == graph.NodeCount(), Error::kInvalidGraph);
  LoopControlBuilder(graph, entries, std::move(loops), transfers, constraints).Verify(plan, {});
}
ControlPlan BuildLoopForwardControl(const analysis::ValueProgram& graph,
    std::span<const ControlScopeDemand> scopes) {
  Require(graph.phases.empty(), Error::kInvalidGraph);
  const ControlGraphView view(graph);
  constexpr ControlNodeId entry{0};
  const ScopedControlEntry root{entry, {}};
  const auto build = [&](bool natural) {
    ControlLoopLayout layout;
    const auto backedges = DiscoverLoopLayout(view, {&entry, 1}, layout);
    LoopControlBuilder builder(view, {&root, 1}, std::move(layout));
    if (natural) builder.KeepNaturalBoundaries();
    return builder.Build(true, backedges.View(), ControlFallback::kNone, &graph, scopes);
  };
  try { return build(false); }
  catch (Error error) {
    // An exit-only corridor may reach a sibling loop through a second
    // entry. Keep that continuation outside instead of splitting its body.
    if (error != Error::kCrossEntry && error != Error::kLoopExits) throw;
    return build(true);
  }
}
void VerifyLoopForwardControl(const analysis::ValueProgram& graph, const ControlPlan& plan) {
  Require(graph.phases.empty(), Error::kInvalidGraph);
  const ControlGraphView view(graph);
  constexpr ControlNodeId entry{0};
  ControlLoopLayout layout;
  const auto backedges = DiscoverLoopLayout(view, {&entry, 1}, layout);
  const ScopedControlEntry root{entry, {}};
  LoopControlBuilder builder(view, {&root, 1}, std::move(layout));
  if (plan.forward_regions && plan.forward_regions->natural_loop_boundaries)
    builder.KeepNaturalBoundaries();
  builder.Verify(plan, backedges.View());
}
}  // namespace abcd::source
