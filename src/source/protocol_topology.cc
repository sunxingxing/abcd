// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "exception_topology.h"
#include "close_loop_body.h"
#include "completion_ports.h"
#include <algorithm>
#include <limits>
namespace abcd::source {
namespace {
using namespace analysis;
void Require(bool b) {if(!b)throw ExceptionControlError::kStructure;}
struct EntryIndex {
  CompletionEdge edge;
  std::uint32_t unit;
  bool retained_continuation = false;
  bool operator<(const EntryIndex& b) const {return edge<b.edge;}
};
struct ProtocolTopology {
  ExceptionTopology topology;
  bool compose_enclosures;
  std::vector<std::optional<ControlId>> protected_entries;
};
// Cache the first retained phase and the original extent of each erased
// prefix. The original try plan has already verified its lexical entries.
// Relocation is valid only when every path stays in that protected arm,
// completes without an observation, and reaches the same retained phase.
class CloseEntryProjection {
 public:
  using Phases = std::span<const std::optional<ControlId>>;
  CloseEntryProjection(const ExceptionFlow& flow, const std::vector<bool>& members,
      Phases retained)
      : flow_(flow), members_(members), retained_(retained) {}

  std::optional<ControlId> Entry(ExceptionNodeId start, InstructionRange protection) {
    if (states_.empty()) {
      states_.resize(flow_.nodes.size());
      stack_.resize(flow_.nodes.size());
    }
    std::size_t pending = 0;
    Offer(start, pending);
    while (pending) {
      auto& visit = stack_[pending - 1];
      const auto& node = flow_.nodes[visit.node.value];
      if (visit.next < node.successor_count) {
        const auto& edge = node.successors[visit.next++];
        if (edge.kind != ExceptionArcKind::kException) Offer(edge.target, pending);
        continue;
      }
      Finish(visit.node);
      --pending;
    }
    const auto& prefix = states_[start.value].prefix;
    if (prefix && protection.begin <= prefix->first && prefix->last < protection.end)
      return prefix->destination;
    return {};
  }

 private:
  struct Prefix {
    ControlId destination;
    InstructionId first, last;
  };
  struct State {
    bool seen = false;
    std::optional<Prefix> prefix;
  };
  struct Visit {
    ExceptionNodeId node;
    std::uint8_t next;
  };

  void Offer(ExceptionNodeId id, std::size_t& pending) {
    Require(id.value < states_.size());
    auto& state = states_[id.value];
    if (state.seen) return;
    state.seen = true;
    const auto& node = flow_.nodes[id.value];
    if (const auto phase = retained_[id.value]) {
      state.prefix = Prefix{*phase, node.instruction, node.instruction};
    } else if (members_[id.value] && IsInertCloseEvent(flow_, id)) {
      stack_[pending++] = {id, 0};
    }
  }

  void Finish(ExceptionNodeId id) {
    const auto& node = flow_.nodes[id.value];
    std::optional<Prefix> prefix;
    for (std::uint8_t next = 0; next < node.successor_count; ++next) {
      const auto& edge = node.successors[next];
      if (edge.kind == ExceptionArcKind::kException) return;
      const auto& tail = states_[edge.target.value].prefix;
      // An unfinished successor is a cycle. Erasing it can alter execution
      // even when its terminating paths agree on the destination.
      if (!tail || (prefix && prefix->destination != tail->destination)) return;
      if (!prefix) prefix = Prefix{tail->destination, node.instruction, node.instruction};
      prefix->first = std::min(prefix->first, tail->first);
      prefix->last = std::max(prefix->last, tail->last);
    }
    states_[id.value].prefix = prefix;
  }

  const ExceptionFlow& flow_;
  const std::vector<bool>& members_;
  Phases retained_;
  std::vector<State> states_;
  std::vector<Visit> stack_;
};

ProtocolTopology BuildProtocolTopology(const ValueProgram& g, const ExceptionPlan& plan,
    const PhasedValueInput& input, const VerifiedProtocolRegionOwnership& ownership, std::shared_ptr<const IteratorContinuationProof> continuations) {
  const auto& summary=ownership.Summary();
  Require(summary.revision==g.revision && summary.cfg_revision==g.cfg_revision);
  ExceptionTopology t;
  t.mapping.continuations = std::move(continuations);
  std::vector<bool> members;
  std::vector<std::uint8_t> iterator_boundaries;
  std::vector<std::optional<ControlId>> raw, phase;
  std::vector<EntryIndex> entries;
  members.resize(input.flow.nodes.size()); raw.resize(input.flow.nodes.size());
  phase.resize(g.blocks.size());entries.resize(summary.entries.size());
  const auto& candidates = ownership.Scan().candidates;
  Require(candidates.size() == summary.iterations.size());
  for (std::size_t i = 0; i < summary.iterations.size(); ++i) {
    const auto& iteration = summary.iterations[i];
    if (iteration.loop_header) continue;
    if (iterator_boundaries.empty()) iterator_boundaries.resize(input.flow.nodes.size());
    // A single-pass iterator has no loop wrapper in this projection yet.
    // Keep its original entry and done test out of surrounding short-circuit
    // decisions so its success path will belong to the later native scope.
    for (const auto site : {candidates[i].acquisition.before, iteration.advance, iteration.exhausted.source}) {
      Require(site.value < iterator_boundaries.size());
      iterator_boundaries[site.value] = 1;
    }
  }
  t.mapping.regions.resize(plan.regions.size());t.mapping.region_roles.resize(plan.regions.size());
  for(std::size_t i=0;i<plan.regions.size();++i) {
    t.mapping.region_roles[i]=plan.layout.regions[i].inactive?
        ExceptionRegionRole::kInactive:ExceptionRegionRole::kOrdinaryTry;
  }
  std::size_t ports=0;
  for(const auto& region:summary.regions) {
    Require(region.boundary && region.outcomes && region.protocol.value<summary.iterations.size());
    Require(region.boundary->ports.size()<=UINT32_MAX-ports);
    ports+=region.boundary->ports.size();
    for(const auto& member:region.members) {Require(member.node.value<members.size());members[member.node.value]=true;}
    for(const auto id:region.boundary->regions) {
      Require(id.value<t.mapping.region_roles.size());
      t.mapping.region_roles[id.value]=ExceptionRegionRole::kProtocolOwned;
    }
  }
  const auto& forwarding=ownership.Forwarding();
  if(!forwarding.regions.empty()) {
    std::vector<std::uint8_t> owned,retained,entered,close;owned.resize(plan.regions.size());retained.resize(plan.regions.size());entered.resize(plan.regions.size());close.resize(g.blocks.size());
    for(std::size_t r=0;r<owned.size();++r){owned[r]=entered[r]=t.mapping.region_roles[r]==ExceptionRegionRole::kProtocolOwned;}
    for(std::size_t b=0;b<close.size();++b){close[b]=members[g.phases[b].input.value];}
    for(const auto& region:summary.regions)for(const auto id:region.boundary->enclosures){owned[id.value]=true;retained[id.value]=true;}
    std::vector<TryId> bodies;
    {std::size_t count=0;for(const auto& r:summary.regions){for(const auto& range:r.boundary->protected_ranges)count+=range.role==ProtectedRangeRole::kLoopBody;}
     bodies.resize(count);count=0;for(const auto& r:summary.regions)for(const auto& range:r.boundary->protected_ranges)if(range.role==ProtectedRangeRole::kLoopBody)bodies[count++]=range.region;}
    const auto verified=AnalyzeProtocolForwarding(g,plan,input.flow.nodes,owned,close,retained,entered,bodies,&summary);
    if(const auto* f=std::get_if<ForInFailure>(&verified))throw f->kind==ForInError::kResourceLimit?ExceptionControlError::kResourceLimit:f->kind==ForInError::kWorkLimit?ExceptionControlError::kWorkLimit:ExceptionControlError::kStructure;
    const auto& actual=std::get<ProtocolForwarding>(verified);
    Require(actual==forwarding);
  }
  bool has_forwarding = false;
  for (std::size_t r = 0; r < forwarding.regions.size(); ++r) {
    if (!forwarding.regions[r]) continue;
    Require(t.mapping.region_roles[r] == ExceptionRegionRole::kOrdinaryTry);
    t.mapping.region_roles[r] = ExceptionRegionRole::kForwardedTry;
    has_forwarding = true;
  }
  if (has_forwarding) {
    // The universal forwarding proof owns these erased handlers. Resolve a
    // chain once in parent order for both construction and tree verification.
    t.mapping.forwarded_enclosures.resize(plan.layout.regions.size());
    for (const auto region : plan.layout.source_order) {
      if (t.mapping.region_roles[region.value] == ExceptionRegionRole::kForwardedTry)
        t.mapping.forwarded_enclosures[region.value] = t.mapping.ForwardedScope(plan.layout.regions[region.value].parent);
    }
  }
  if (plan.layout.requires_forwarding) {
    for (std::size_t r = 0; r < plan.layout.regions.size(); ++r) {
      const auto& layout = plan.layout.regions[r];
      if (!layout.forwarding_tail) continue;
      // The projected range is only valid if this catch disappears. The
      // sealed owner has independently checked its payload, dispatch and
      // close boundaries using the original phases.
      Require(r < forwarding.regions.size() && forwarding.regions[r] &&
          forwarding.regions[r]->destination && layout.outer_dispatch &&
          forwarding.regions[r]->destination->dispatch.region == *layout.outer_dispatch);
    }
  }
  // Retain ordinary enclosures around sealed statements. Only independently
  // proved transparent routes are erased; effectful user catches stay ordinary.
  bool compose_enclosures=false;
  for(const auto role:t.mapping.region_roles) {compose_enclosures|=role==ExceptionRegionRole::kOrdinaryTry;}
  Require(g.blocks.size()<=UINT32_MAX-summary.entries.size());
  t.mapping.units.resize(g.blocks.size()+summary.entries.size());
  t.mapping.protocol_ports.resize(ports);
  std::size_t count=0;
  for(std::uint32_t b=0;b<g.blocks.size();++b) {
    const auto& site=g.phases[b];Require(site.input.value<members.size());
    if(members[site.input.value] || (!forwarding.blocks.empty() && forwarding.blocks[b]) || site.reachability==PhaseReachability::kUnreachable)continue;
    const ControlId id{static_cast<std::uint32_t>(count++)};
    Require(!raw[site.input.value]);raw[site.input.value]=id;phase[b]=id;
    t.mapping.units[id.value]=PhaseControlUnit{{b}};
  }
  std::vector<std::optional<ControlId>> protected_entries;
  {
    CloseEntryProjection projection(input.flow, members, raw);
    for (const auto region : plan.layout.source_order) {
      if (t.mapping.region_roles[region.value] != ExceptionRegionRole::kOrdinaryTry) continue;
      const auto body = plan.regions[region.value].body;
      if (phase[body.value]) continue;
      const auto start = g.phases[body.value].input;
      Require(members[start.value]);
      const auto entry = projection.Entry(start, plan.layout.regions[region.value].body);
      Require(entry.has_value());
      if (protected_entries.empty()) protected_entries.resize(plan.regions.size());
      protected_entries[region.value] = entry;
    }
  }
  std::size_t port=0,entry_count=0;
  std::uint32_t local=0;
  std::vector<CloseOutcomeLeaving> ordered_ports;
  std::optional<OpId> previous_read;
  for(std::uint32_t i=0;i<summary.entries.size();++i) {
    const auto& entry=summary.entries[i];
    const auto region=std::lower_bound(summary.regions.begin(),summary.regions.end(),entry.read,
        [&](const auto& a,OpId read){return a.read<read;});
    // Regions are original OpId ordered by the certificate producer.
    Require(region!=summary.regions.end() && region->read==entry.read && region->protocol==entry.protocol);
    // Relation entry numbers are local to each return-read occurrence.
    if(!summary.completion_ports && previous_read!=entry.read) {
      // Each port table is indexed once, never scanned once per close entry.
      // Retain the conservative previous allocation charge across resize.
      ordered_ports.resize(region->boundary->ports.size());
      std::copy(region->boundary->ports.begin(),region->boundary->ports.end(),ordered_ports.begin());
      std::sort(ordered_ports.begin(),ordered_ports.end(),[&](const auto& a,const auto& b){return a.entry<b.entry;});
      previous_read=entry.read;local=0;
    } else if(!summary.completion_ports) ++local;
    // An entry whose source is already inside a proved close is an implicit
    // continuation, not another native return/throw action. Its original
    // edge and every outcome remain in the independently verified port owner.
    if(summary.completion_ports && members[entry.source.source.value])continue;
    const ControlId id{static_cast<std::uint32_t>(count)};
    ProtocolCloseUnit unit{};unit.protocol=entry.protocol;unit.entry=entry.source;unit.pending=entry.pending;
    Require(!region->boundary->regions.empty());
    unit.first_port=static_cast<std::uint32_t>(port);
    const auto append=[&](const CloseOutcomeLeaving& outcome) {
      Require(port<t.mapping.protocol_ports.size());
      t.mapping.protocol_ports[port++]=outcome;++unit.port_count;
    };
    if(const auto& proof=summary.completion_ports) {
      // Only transitions from the qualified action belong to this unit.
      // Raw bypasses and continuation-only activations remain in the proof.
      const auto found=std::lower_bound(proof->entries.begin(),proof->entries.end(),entry.source,
          [&](const auto& a,auto edge){return a.original.edge<edge;});
      Require(found!=proof->entries.end() && found->original.edge==entry.source &&
          found->read==entry.read && found->protocol==entry.protocol && found->original.pending==entry.pending);
      const auto index=static_cast<std::uint32_t>(found-proof->entries.begin());
      Require(index<proof->roots.size());
      // Cleanup stays ordinary control. Its original throw port has a
      // verified closed bypass and emits no additional native close action.
      if (found->disposition == CompletionPortDisposition::kClosedThrow) {
        Require(proof->roots[index] && *proof->roots[index] < proof->qualified.size());
        const auto& route = proof->qualified[*proof->roots[index]];
        Require(route.position == CompletionPosition{CompletionEntryIndex{index}} && !route.executes);
        continue;
      }
      if (!proof->roots[index]) {
        Require(found->disposition == CompletionPortDisposition::kContinuation);
        continue;
      }
      const auto root=*proof->roots[index];
      Require(root<proof->qualified.size());
      const auto& route=proof->qualified[root];
      const bool closed_return = found->disposition == CompletionPortDisposition::kClosedReturn;
      // A closed Return still owns its real source action and payload.
      Require(route.position==CompletionPosition{CompletionEntryIndex{index}} &&
          route.executes != closed_return && route.first<=proof->transitions.size() &&
          route.count<=proof->transitions.size()-route.first);
      if (route.executes && unit.pending.kind == PendingCompletionKind::kReturn) {
        // An actual native close executes while this iterator is active.
        // A guard-bypassed return already lies outside that activation.
        const auto header = summary.iterations[unit.protocol.value].loop_header;
        if (header && raw[header->value])
          t.loops.iterator_body_scopes.push_back({{id.value}, {raw[header->value]->value}});
      }
      for(auto p=route.first;p<route.first+route.count;++p) {
        const auto exit=proof->transitions[p].CloseExit();
        Require(exit && *exit<proof->exits.size() && proof->exits[*exit].entry==index);
        const auto& outcome = proof->exits[*exit].original;
        Require(!closed_return || (outcome.outcome.BypassesGuard() && outcome.pending == unit.pending &&
            !proof->transitions[p].next));
        append(outcome);
      }
    } else {
      auto p=std::lower_bound(ordered_ports.begin(),ordered_ports.end(),local,
          [&](const auto& a,std::uint32_t b){return a.entry<b;});
      for(;p!=ordered_ports.end() && p->entry==local;++p) append(*p);
    }
    Require(unit.port_count!=0);
    t.mapping.units[id.value]=unit;
    entries[entry_count++]={entry.source,id.value,entry.retained_continuation};
    ++count;
  }
  // Each relation exit occurs once per entry; no duplicated storage is charged
  // by the entry table. Inputs remain borrowed under their owner's live grant.
  Require(summary.completion_ports || port==ports);t.mapping.protocol_ports.resize(port);
  t.mapping.units.resize(count);entries.resize(entry_count);
  t.blocks.resize(count);t.owners.resize(count);t.entries.resize(count);
  std::sort(entries.begin(),entries.end(),[&](const auto& a,const auto& b){return a<b;});
  for(std::size_t i=0;i<entries.size();++i) {
    const auto& entry=entries[i];
    Require(!i || entries[i-1].edge!=entry.edge);
    if(entry.retained_continuation)t.blocks[entry.unit].completion=ControlCompletion::kAfterClose;
  }
  t.edges.resize(g.edges.size()+summary.entries.size());t.mapping.arcs.resize(t.edges.size());
  std::vector<std::uint32_t> incoming;incoming.resize(count);
  std::size_t edge_count=0;
  const auto add=[&](ControlId from,ControlId to,FlowEdgeKind kind,std::optional<EdgeId> origin) {
    auto& b=t.blocks[from.value];Require(b.arc_count<kMaxNormalSuccessors && edge_count<t.edges.size());
    t.edges[edge_count]={{from.value},{to.value},kind,b.arc_count++};t.mapping.arcs[edge_count++]={origin};++incoming[to.value];
  };
  for(std::uint32_t n=0;n<count;++n) {
    auto& node=t.blocks[n];node.first_arc={static_cast<std::uint32_t>(edge_count)};
    if(const auto* block=std::get_if<PhaseControlUnit>(&t.mapping.units[n])) {
      node.termination=BlockTermination(g,g.blocks[block->block.value]);
      ProjectPhasePrefix(g, block->block, node);
      const auto& b=g.blocks[block->block.value];
      if (!iterator_boundaries.empty() && iterator_boundaries[g.phases[block->block.value].input.value])
        node.prefix = ControlPrefixPlacement::kExcluded;
      const auto op=g.phases[block->block.value].operation;
      if(op && (std::holds_alternative<ValueReturn>(g.ops[op->value].operation) ||
          std::holds_alternative<ValueThrow>(g.ops[op->value].operation)))node.termination=ControlTermination::kAbrupt;
      for(std::uint8_t e=0;e<b.edge_count;++e) {
        const EdgeId id{b.first_edge.value+e};const auto& original=g.edges[id.value];
        if(std::holds_alternative<RaiseTransfer>(plan.transfers[id.value]))continue;
        const CompletionEdge source{g.phases[original.source.value].input,original.successor};
        const auto found=std::lower_bound(entries.begin(),entries.end(),EntryIndex{source,0},
            [&](const auto& a,const auto& b){return a<b;});
        if(found!=entries.end() && found->edge==source)add({n},{found->unit},original.kind,id);
        else {Require(phase[original.target.value].has_value());add({n},*phase[original.target.value],original.kind,id);}
      }
    } else {
      const auto& unit=std::get<ProtocolCloseUnit>(t.mapping.units[n]);
      node.prefix=ControlPrefixPlacement::kExcluded;
      switch(unit.pending.kind) {
        case PendingCompletionKind::kReturn:case PendingCompletionKind::kThrow:
          node.termination=ControlTermination::kAbrupt;break;
        case PendingCompletionKind::kNormal:case PendingCompletionKind::kBreak:case PendingCompletionKind::kContinue: {
          const auto* target=std::get_if<ExceptionNodeId>(&unit.pending.target);
          Require(target && target->value<raw.size() && raw[target->value]);
          auto destination=*target;
          if(unit.pending.kind==PendingCompletionKind::kBreak) {
            // Keep one lexical loop exit at the original exhaustion entry.
            // Emission retains each route's original copies: the exhaustion
            // corridor must not overwrite values delivered by native break.
            Require(unit.protocol.value<summary.iterations.size());
            const auto& iteration=summary.iterations[unit.protocol.value];
            if(destination==iteration.exit) {
              const auto exhausted=iteration.exhausted;
              Require(exhausted.source.value<input.flow.nodes.size() &&
                  exhausted.successor<input.flow.nodes[exhausted.source.value].successor_count);
              destination=input.flow.nodes[exhausted.source.value].successors[exhausted.successor].target;
            } else if (node.completion == ControlCompletion::kAfterClose) {
              // A retained close continuation away from the exhaustion
              // entry needs the same loop ownership proof with or without
              // an ordinary try wrapper.
              compose_enclosures = true;
            }
          }
          Require(destination.value<raw.size() && raw[destination.value]);
          add({n},*raw[destination.value],FlowEdgeKind::kFallthrough,{});break;
        }
      }
    }
  }
  t.edges.resize(edge_count);t.mapping.arcs.resize(edge_count);
  std::size_t roots=0;Require(!phase.empty() && phase[0]);
  t.entries[roots++]=*phase[0];
  for(std::uint32_t n=0;n<count;++n) {
    if(incoming[n]==0 && n!=phase[0]->value)t.entries[roots++]={n};
  }
  t.entries.resize(roots);
  auto& iterator_entries = t.loops.iterator_entries;
  std::size_t iterator_count = 0;
  for (std::size_t i = 0; i < candidates.size(); ++i) {
    const auto header = summary.iterations[i].loop_header;
    if (!header) continue;
    const auto acquisition = candidates[i].acquisition.before;
    Require(acquisition.value < raw.size() && header->value < raw.size());
    // Keep the acquisition coupled to its own native wrapper while assigning
    // exit corridors. The same proof identifies both original phases.
    const auto entry = raw[acquisition.value];
    if (!entry) continue;
    t.blocks[entry->value].acquires_iterator = true;
    if (const auto loop = raw[header->value]) {
      if (iterator_count == 0) iterator_entries.resize(candidates.size());
      iterator_entries[iterator_count++] = {{entry->value}, {loop->value}};
    }
  }
  if (!iterator_entries.empty()) {
    iterator_entries.resize(iterator_count);
    std::ranges::sort(iterator_entries, [&](ControlNodeId a, ControlNodeId b) {
      return a < b;
    }, &IteratorLoopEntry::acquisition);
  }
  if (summary.completion_ports) {
    // Body bounds and sealed return actions retain the iterator's original
    // activation even on routes that never reach a natural backedge.
    auto& scopes = t.loops.iterator_body_scopes;
    for (const auto& region : summary.regions) {
      const auto header = summary.iterations[region.protocol.value].loop_header;
      if (!header || !raw[header->value]) continue;
      for (const auto& range : region.boundary->protected_ranges) {
        if (range.role != ProtectedRangeRole::kLoopBody) continue;
        for (const auto node : range.ordinary) {
          if (raw[node.value]) scopes.push_back({{raw[node.value]->value}, {raw[header->value]->value}});
        }
      }
    }
    std::ranges::sort(scopes);
    scopes.erase(std::unique(scopes.begin(), scopes.end()), scopes.end());
  }
  if (!t.mapping.continuations) {
    // The verified protocol already identifies normal exhaustion. Retain
    // that actual arc when assigning loop exits, including a direct edge to
    // the next loop. Ordinary try composition preserves these phase IDs.
    t.loop_exit_constraints.resize(summary.iterations.size());
    std::size_t cuts = 0;
    std::size_t native_loops = 0;
    for (const auto& iteration : summary.iterations) {
      if (!iteration.loop_header) continue;
      ++native_loops;
      Require(iteration.loop_header->value < raw.size() && iteration.exhausted.source.value < raw.size());
      const auto header = raw[iteration.loop_header->value];
      const auto source = raw[iteration.exhausted.source.value];
      Require(header && source);
      const auto& node = t.blocks[source->value];
      for (std::uint8_t i = 0; i < node.arc_count; ++i) {
        const auto arc = node.first_arc.value + i;
        const auto original = t.mapping.arcs[arc].edge;
        if (!original || g.edges[original->value].successor != iteration.exhausted.successor) continue;
        t.loop_exit_constraints[cuts++] = {{header->value}, {source->value}, t.edges[arc].kind};
        break;
      }
    }
    t.loop_exit_constraints.resize(cuts);
    t.loops.complete_iterator_exhaustions = cuts == native_loops;
  }
  return {std::move(t), compose_enclosures, std::move(protected_entries)};
}
void KeepCloseSuccessors(ExceptionTopology& topology) {
  for (std::uint32_t i = 0; i < topology.mapping.units.size(); ++i) {
    auto* close = std::get_if<ProtocolCloseUnit>(&topology.mapping.units[i]);
    if (!close || topology.blocks[i].arc_count == 0) continue;
    const auto& block = topology.blocks[i];
    const auto arc = block.first_arc;
    Require(block.arc_count == 1 && arc.value < topology.edges.size());
    const auto& edge = topology.edges[arc.value];
    Require(edge.source.value == i);
    close->successor = ProtocolCloseSuccessor{arc, ControlId{edge.target.value}};
  }
}
}  // namespace
ExceptionTopology ProjectProtocolControl(const ValueProgram& graph, const ExceptionPlan& regions,
    const PhasedValueInput& input, const VerifiedProtocolRegionOwnership& owner, std::shared_ptr<const IteratorContinuationProof> continuations) {
  auto base = BuildProtocolTopology(graph, regions, input, owner, std::move(continuations));
  // The phase/edge indexes already died. The enclosure extends this owned
  // topology and admits any old/new reserve overlap.
  if (base.compose_enclosures) {
    auto topology = ComposeOrdinaryEnclosures(std::move(base.topology), regions, graph,
        owner.Summary().iterations, owner.Summary().completion_ports.get(),
        owner.Forwarding(), std::move(base.protected_entries));
    KeepCloseSuccessors(topology);
    return topology;
  }
  KeepCloseSuccessors(base.topology);
  return std::move(base.topology);
}
}  // namespace abcd::source
