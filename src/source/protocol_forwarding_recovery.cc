// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "recovery_flow.h"
#include "completion_ports.h"
#include "forwarded_exclusion.h"
#include "recovery_scratch.h"
#include <algorithm>
namespace abcd::source {
namespace {
using namespace analysis;
template<class T>void Need(const T& v){RequireTree(bool(v),TreeStructureError::kOwnership);}
struct RelayTarget {
  SsaValueId selector;
  ExceptionNodeId catcher;
  FlowPoint target;
  bool operator==(const RelayTarget&) const = default;
};
struct RelayExits {
  std::optional<RelayTarget> closed;
  std::optional<FlowPoint> destination;
  bool seen = false;
  void Add(std::optional<RelayTarget> target) {
    if (!seen) closed = target;
    else if (closed != target) closed.reset();
    seen = true;
  }
};
}
// Same universal forwarding proof as for-in, with every original throw entry
// retained (ordinary RHS/body actions as well as native iterator events).
void VerifyProtocolForwardingRecovery(const FunctionTree&, RecoveryFlow& flow,
    std::span<const std::optional<FlowPoint>> relay_targets,
    std::span<const std::optional<FlowPoint>> forwarding_targets) {
  if(!flow.original || !flow.original->iterations)return;
  const auto& raw=*flow.original;const auto& f=raw.iterations->view.forwarding;
  if(f.regions.empty())return;
  const auto& ports = raw.iterations->view.completion_ports;
  Need(relay_targets.empty() || (ports && relay_targets.size() == ports->relay_gates.size()));
  Need(forwarding_targets.empty() || forwarding_targets.size() == raw.exceptional_exits.size());
  Need(f.blocks.size()==raw.blocks.size() && f.operations.size()==raw.operations.size() && f.exits.size()==raw.exceptional_exits.size());
  auto& memory = *std::pmr::new_delete_resource();
  std::pmr::vector<std::optional<std::uint32_t>> exits(raw.operations.size(),{},&memory);
  std::pmr::vector<std::uint32_t> pending(raw.blocks.size(),0,&memory),offset(raw.blocks.size()+1,0,&memory);
  std::pmr::vector<WorkBlockId> pred(raw.edges.size(),{},&memory),queue(&memory);queue.reserve(raw.blocks.size());
  std::pmr::vector<std::uint8_t> terminal(raw.blocks.size(),0,&memory),good(raw.blocks.size(),0,&memory);
  Need(f.regions.size()==raw.exception_regions.size());
  std::size_t instructions=0;for(const auto& phase:raw.phases){instructions=std::max(instructions,std::size_t{phase.instruction.value}+1);}
  std::pmr::vector<std::uint32_t> overlap(instructions+1,0,&memory);
  for(std::size_t b=0;b<raw.phases.size();++b){if(raw.iterations->view.close_blocks[b])++overlap[raw.phases[b].instruction.value+1];}
  for(std::size_t i=1;i<overlap.size();++i){overlap[i]+=overlap[i-1];}
  std::size_t enclosure = 0;
  const auto disjoint = [&](InstructionRange range) {
    Need(range.begin.value <= range.end.value && range.end.value < overlap.size());
    return overlap[range.begin.value] == overlap[range.end.value];
  };
  for (std::size_t r = 0; r < f.regions.size(); ++r) {
    if (!f.regions[r]) continue;
    const auto& region = raw.exception_regions[r];
    const bool shared = enclosure < f.close_enclosures.size() && f.close_enclosures[enclosure].value == r;
    if (shared) { Need(raw.iterations->view.completion_ports); ++enclosure; }
    Need(disjoint(region.handler) && (disjoint(region.body) || shared));
  }
  Need(enclosure == f.close_enclosures.size());
  for(std::uint32_t e=0;e<raw.exceptional_exits.size();++e){const auto o=raw.exceptional_exits[e].op;Need(o.value<exits.size()&&!exits[o.value]);exits[o.value]=e;}
  for(std::uint32_t b=0;b<raw.blocks.size();++b){
    if(!f.blocks[b])continue;const auto r=*f.blocks[b];Need(r.value<f.regions.size() && f.regions[r.value] && !raw.iterations->view.close_blocks[b]);
    const auto& route=*f.regions[r.value];const auto& block=raw.blocks[b];
    for(std::uint32_t n=0;n<block.op_count;++n){const auto o=block.first_op.value+n;const auto& op=raw.operations[o];if(op.life!=ValueLife::kLive)continue;
      Need(f.operations[o]==r && !terminal[b] && (op.normal==LanguageEffect::kNone || op.scope_pop) && op.before_throw==LanguageEffect::kNone);
      if(op.forwarding_throw){Need(op.use_count==1 && op.exceptional==ExceptionalCompletion::kAlwaysThrow && exits[o]);const auto& use=raw.uses[op.first_use.value];const auto* value=std::get_if<ValueId>(&use.operand);
        Need(value && use.role==OperandRole::kThrownValue && raw.CanonicalValues()[value->value]==route.payload && raw.exceptional_exits[*exits[o]].handler==route.destination);terminal[b]=1;
      }else Need(op.exceptional==ExceptionalCompletion::kImpossible);
    }
  }
  for(std::size_t o=0;o<raw.operations.size();++o){Need(raw.operations[o].block.value<f.blocks.size() && f.operations[o]==f.blocks[raw.operations[o].block.value]);}
  std::pmr::vector<std::uint8_t> incoming(raw.exceptional_exits.size(),0,&memory);
  const auto relay_count = relay_targets.empty() && forwarding_targets.empty() ? 0 : f.regions.size();
  std::pmr::vector<RelayExits> relay_exits(relay_count, {}, &memory);
  for(const auto& edge:raw.edges){const auto a=f.blocks[edge.source.value],b=f.blocks[edge.target.value];if(!a&&!b)continue;
    if(edge.kind==FlowEdgeKind::kException){
      if(a && !b) {
        Need(terminal[edge.source.value] && f.regions[a->value]->destination && f.regions[a->value]->destination->entry==edge.target);
        if (relay_count) {
          const CompletionEdge dispatch{raw.phases[edge.source.value].input, edge.successor};
          const auto gate = std::lower_bound(ports->relay_gates.begin(), ports->relay_gates.end(), dispatch,
              [&](const auto& item, auto key) { return item.guard.dispatch < key; });
          std::optional<RelayTarget> closed;
          if (gate != ports->relay_gates.end() && gate->guard.dispatch == dispatch) {
            const auto target = relay_targets[gate - ports->relay_gates.begin()];
            if (target) closed = RelayTarget{gate->guard.selector, gate->guard.catcher, *target};
          }
          // A handler can rethrow from more than one site. The alternate
          // destination must follow from the same premise on every path.
          auto& summary = relay_exits[a->value];
          if (!forwarding_targets.empty() && raw.iterations->view.close_blocks[edge.target.value]) {
            const auto op = raw.phases[edge.source.value].operation;
            Need(op && exits[op->value]);
            const auto target = forwarding_targets[*exits[op->value]];
            // Every terminal dispatch of this handler must agree, even
            // when only some edges have already closed the iterator.
            Need(!summary.seen || summary.destination == target);
            summary.destination = target;
          }
          summary.Add(closed);
        }
        continue; // Original same-payload terminal dispatch to an ordinary catch.
      }
      Need(b);const auto o=raw.phases[edge.source.value].operation;Need(o && exits[o->value] && f.exits[*exits[o->value]]);const auto& exit=raw.exceptional_exits[*exits[o->value]];Need(exit.handler && exit.handler->entry==edge.target && !incoming[*exits[o->value]]);incoming[*exits[o->value]]=1;continue;}
    Need(a && b && !terminal[edge.source.value] && f.regions[a->value]==f.regions[b->value]);++pending[edge.source.value];++offset[edge.target.value+1];
  }
  for(std::size_t e=0;e<f.exits.size();++e){Need(!f.exits[e] || incoming[e]);}
  for(std::size_t i=1;i<offset.size();++i){offset[i]+=offset[i-1];}
  auto cursor=std::pmr::vector<std::uint32_t>(offset,&memory);
  for(const auto& e:raw.edges){if(e.kind!=FlowEdgeKind::kException && f.blocks[e.source.value])pred[cursor[e.target.value]++]=e.source;}
  for(std::uint32_t b=0;b<raw.blocks.size();++b){if(f.blocks[b] && !pending[b]){Need(terminal[b]);good[b]=1;queue.push_back({b});}}
  for(std::size_t i=0;i<queue.size();++i)for(auto p=offset[queue[i].value];p<offset[queue[i].value+1];++p){auto b=pred[p].value;Need(pending[b]);if(!--pending[b]){good[b]=1;queue.push_back({b});}}
  // Resolve the enclosing transparent routes independently. Each rethrow keeps
  // its incoming payload even though the next Catch has a different SSA id.
  std::pmr::vector<std::optional<TryId>> handlers(raw.blocks.size(),{},&memory);
  std::pmr::vector<std::optional<TryId>> owners(relay_count, {}, &memory);
  for(std::uint32_t e=0;e<raw.exceptional_exits.size();++e){if(!f.exits[e])continue;const auto r=*f.exits[e];Need(r.value<f.regions.size() && f.regions[r.value]);const auto& exit=raw.exceptional_exits[e];Need(exit.handler);const auto h=exit.handler->entry;Need(h.value<f.blocks.size() && f.blocks[h.value] && f.regions[f.blocks[h.value]->value]==f.regions[r.value]);
    Need(f.regions[r.value]->payload.value<raw.values.size());const auto& payload=raw.values[f.regions[r.value]->payload.value];const auto* caught=std::get_if<CatchDefinition>(&payload.origin);Need(caught && caught->block==h);handlers[h.value]=r;
    if (relay_count) {
      Need(!owners[r.value] || owners[r.value] == f.blocks[h.value]);
      owners[r.value] = f.blocks[h.value];
    }
  }
  std::pmr::vector<std::optional<FlowPoint>> ordinary(raw.blocks.size(),{},&memory),targets(f.regions.size(),{},&memory);
  std::pmr::vector<std::optional<RelayTarget>> closed_targets(relay_count, {}, &memory);
  for(const auto& c:raw.catches){if(c && !f.blocks[c->handler.value]){
    Need(c->handler.value<ordinary.size());
    // Only a catch reached by a forwarded route must supply a port here.
    // Independent ordinary catches keep their own correspondence obligations.
    ordinary[c->handler.value]=FindOriginalPhase(flow,c->handler,ExceptionPhase::kCatch);
  }}
  std::pmr::vector<std::uint32_t> degrees(f.regions.size(),0,&memory),parents(f.regions.size()+1,0,&memory),children(f.regions.size(),0,&memory),ready(&memory);ready.reserve(f.regions.size());
  for(std::uint32_t r=0;r<f.regions.size();++r){if(!f.regions[r])continue;
    if(const auto d=f.regions[r]->destination){Need(d->entry.value<handlers.size());
      if(handlers[d->entry.value]){degrees[r]=1;++parents[handlers[d->entry.value]->value+1];}
      else if(raw.iterations->view.close_blocks[d->entry.value]) {
        // A cleanup forward ending in a for-of body wrapper: the pending throw
        // enters that loop's throw close (its entry coverage is certified).
        const auto* member = raw.CloseMemberAt(d->entry);
        Need(member);
        const auto owner = member->protocol;
        Need(owner.value<raw.iterations->statements.size());const auto statement=raw.iterations->statements[owner.value];
        Need(statement.value<flow.iterations.size() && flow.iterations[statement.value]);const auto& port=*flow.iterations[statement.value];
        Need(port.throw_close<flow.iteration_closes.size());targets[r]=flow.iteration_closes[port.throw_close].entry;ready.push_back(r);
        if (relay_count && owners[r]) {
          const auto& summary = relay_exits[owners[r]->value];
          if (summary.destination) targets[r] = summary.destination;
          closed_targets[r] = summary.closed;
        }
      }
      else {Need(ordinary[d->entry.value]);targets[r]=ordinary[d->entry.value];ready.push_back(r);}
    }else {targets[r]=flow.terminal;ready.push_back(r);}}

  for(std::size_t r=1;r<parents.size();++r){parents[r]+=parents[r-1];}
  auto insert=std::pmr::vector<std::uint32_t>(parents,&memory);
  for(std::uint32_t r=0;r<f.regions.size();++r){if(f.regions[r] && f.regions[r]->destination && handlers[f.regions[r]->destination->entry.value])children[insert[handlers[f.regions[r]->destination->entry.value]->value]++]=r;}
  for(std::size_t i=0;i<ready.size();++i)for(auto p=parents[ready[i]];p<parents[ready[i]+1];++p){degrees[children[p]]=0;targets[children[p]]=targets[ready[i]];
    if (relay_count) closed_targets[children[p]] = closed_targets[ready[i]];
    ready.push_back(children[p]);}
  for(auto d:degrees){Need(!d);}
  for(std::uint32_t b=0;b<raw.blocks.size();++b){if(!f.blocks[b])continue;Need(good[b]);flow.original_phases[b]=FlowForwardedTryPhase{*f.blocks[b],WorkBlockId{b}};if(raw.phases[b].phase==ExceptionPhase::kCatch)flow.original_handlers[b]=FlowOriginalRouteCoverage::kComplete;}
  auto closed_dispatch = f.closed_dispatches.begin();
  for(std::uint32_t e=0;e<raw.exceptional_exits.size();++e){const auto& exit=raw.exceptional_exits[e];
    const auto stage_target = forwarding_targets.empty() || f.operations[exit.op.value] ? std::nullopt : forwarding_targets[e];
    Need(!stage_target || (f.exits[e] && !f.operations[exit.op.value]));
    const bool composed = closed_dispatch != f.closed_dispatches.end() && closed_dispatch->original_exit == e;
    if (composed) {
      Need(f.exits[e] && !f.operations[exit.op.value] && relay_count);
      ++closed_dispatch;
    }
    if (flow.original_exceptions[e] && std::holds_alternative<FlowExcludedCloseFailure>(*flow.original_exceptions[e])) {
      // Forwarding proves where a raw edge would lead. The close-outcome
      // proof already ruled out its arrival, so it has no source action.
      Need(!f.operations[exit.op.value]);
      continue;
    }
    if(f.operations[exit.op.value]){const auto r=*f.operations[exit.op.value];Need(raw.operations[exit.op.value].forwarding_throw);flow.original_exceptions[e]=FlowForwardedTryDispatch{e,r};}
    else if(f.exits[e]) {
      const auto r=*f.exits[e];Need(exit.handler && targets[r.value]);
      const auto block=raw.operations[exit.op.value].block;
      const auto* close = raw.CloseMemberAt(block);
      if(close && raw.iterations->view.completion_ports && flow.original_exceptions[e]) {
        // ForOfRecovery already checked the qualified completion route. A
        // bare handler lookup here would restart the destination iterator.
        const auto* failure=std::get_if<FlowIterationException>(&*flow.original_exceptions[e]);
        Need(failure && failure->protocol==close->protocol && failure->original_exit==e);
        continue;
      }
      auto target = *targets[r.value];
      if (composed) {
        // The original-edge proof establishes the bypass on every
        // forwarding branch. The replay above must also map all of the
        // resulting qualified roots to the same source destination.
        Need(closed_targets[r.value]);
        target = closed_targets[r.value]->target;
      }
      else if (relay_count && closed_targets[r.value]) {
        const auto& qualified = *closed_targets[r.value];
        const auto handler = exit.handler->entry;
        if (raw.phases[handler.value].input == qualified.catcher) {
          const auto& source = raw.blocks[block.value];
          for (std::uint32_t i = 0; i < source.edge_count; ++i) {
            const auto& arc = raw.edges[source.first_edge.value + i];
            if (arc.kind != FlowEdgeKind::kException || arc.target != handler) continue;
            const ClosedGateArrival arm{qualified.selector, {raw.phases[block.value].input, arc.successor}};
            if (std::binary_search(ports->closed_gate_arrivals.begin(), ports->closed_gate_arrivals.end(), arm,
                [&](const auto& left, const auto& right) { return left < right; }))
              // The gate alone proves only the first bypass. On a fresh
              // edge its verified root also carries the enclosing guards
              // selected by this same exception through the bypass.
              target = stage_target.value_or(qualified.target);
          }
        }
      }
      if (RecoverForwardedExclusion(flow, e, target)) continue;
      // Snapshot transport belongs to the independently qualified incoming
      // edge. A closed dispatch can select a different source continuation.
      Need(!stage_target || *stage_target == target);
      FlowPoint before;
      if (flow.original_actions[exit.op.value]) {
        // ProjectOriginal already binds native enumeration ports here. The
        // enumeration verifier consumes this checked forwarding route later.
        const auto& a=*flow.original_actions[exit.op.value];
        Need(a.exceptions.thrown==target && !a.exceptions.finalizer);before=a.before;
      } else if (FindOriginalActionRegion(raw, exit.op)) {
        // A guarded read has one native action for all original members.
        // Use the independently checked action, including its catch target.
        const auto id = *raw.action_region_members[exit.op.value];
        const auto& action = flow.original_regions[id.value];
        Need(action && action->exceptions.thrown == target && !action->exceptions.finalizer);
        before = action->before;
      } else {
        const auto action = FindClassMemberExceptionAction(flow, exit.op);
        Need(action && action->exceptions.thrown == target && !action->exceptions.finalizer);
        before = action->before;
      }
      flow.original_exceptions[e]=FlowForwardedException{before,target,ForInExceptionExitId{e},exit.handler->entry,f.regions[r.value]->payload};
      flow.original_exception_evaluations[e]=before;
    }
  }
  Need(closed_dispatch == f.closed_dispatches.end());
}
}
