// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <memory_resource>
#include "exception_forwarding.h"
#include "close_completion.h"
#include "completion_ports.h"
#include "evaluation_aliases.h"
#include "for_in_checks.h"
#include "../analysis/value_phi.h"
#include <algorithm>
#include <new>
#include <stdexcept>

namespace abcd::source {
using namespace analysis;
namespace {
// Leaving a lexical scope on the exception path is not a source effect: cell
// identities are resolved statically and the pending value is unchanged, so a
// cleanup handler (`poplexenv; throw`) forwards exactly like an empty one.
bool ScopePop(const ValueOp& op) {
  return std::holds_alternative<ValueEnvironmentPop>(op.operation) &&
      op.exceptional == ExceptionalCompletion::kImpossible &&
      op.before_throw == LanguageEffect::kNone;
}

// A varying phi private to a close needs no source save. A retained catch
// with varying inputs does. Consult the verified close relation to identify
// the original entries that can deliver a throw to that catch.
void IndexCloseCatchStorage(const ValueProgram& graph, const ExceptionPlan& plan,
    const CloseCompletionSummary& summary, std::span<const ExceptionNode> original_nodes,
    std::span<const std::uint8_t> entered,
    std::span<const std::uint8_t> varying, std::span<std::uint8_t> terminal,
    detail::ForInChecks& quota) {
  std::pmr::vector<ExceptionNodeId> nodes(&quota.memory);
  for (std::uint32_t b = 0; b < terminal.size(); ++b) {
    if (terminal[b] && varying[b]) nodes.push_back(graph.phases[b].input);
  }
  if (nodes.empty()) return;
  const auto less = [&](auto a, auto b) { return a < b; };
  std::sort(nodes.begin(), nodes.end(), less);
  const auto external_catch = [&](const PendingCompletion& pending) {
    if (pending.kind != PendingCompletionKind::kThrow) return false;
    const auto* target = std::get_if<ExceptionNodeId>(&pending.target);
    return target && std::binary_search(nodes.begin(), nodes.end(), *target, less);
  };
  const auto mark_entered = [&](auto& catchers, bool needs_varying_input) {
    std::sort(catchers.begin(), catchers.end(), less);
    for (std::uint32_t i = 0; i < entered.size(); ++i) {
      if (!entered[i] || !plan.regions[i].binding) continue;
      const auto block = plan.regions[i].binding->block;
      if ((!needs_varying_input || varying[block.value]) &&
          std::binary_search(catchers.begin(), catchers.end(), graph.phases[block.value].input, less))
        terminal[block.value] = 1;
    }
  };
  if (!summary.completion_ports) {
    // The flat proof verifies throw priority and destination per original
    // entry. Its CompletionEdge indexes the same exception adjacency used
    // to construct the phased graph. A normal arc does not enter a Catch.
    std::pmr::vector<ExceptionNodeId> catchers(&quota.memory);
    for (const auto& entry : summary.entries) {
      if (!external_catch(entry.pending)) continue;
      const auto edge = entry.source;
      quota.Require(edge.source.value < original_nodes.size(), ForInError::kCatchState);
      const auto& node = original_nodes[edge.source.value];
      quota.Require(edge.successor < node.successor_count, ForInError::kCatchState);
      const auto& arc = node.successors[edge.successor];
      if (arc.kind == ExceptionArcKind::kException) catchers.push_back(arc.target);
    }
    if (!catchers.empty()) mark_entered(catchers, false);
    return;
  }
  const auto& ports = *summary.completion_ports;
  std::pmr::vector<std::uint8_t> demand(ports.qualified.size(), 0, &quota.memory);
  for (auto i = ports.order.rbegin(); i != ports.order.rend(); ++i) {
    const auto& state = ports.qualified[*i];
    if (const auto* block = std::get_if<WorkBlockId>(&state.position); block && terminal[block->value]) {
      demand[*i] = varying[block->value];
      continue;
    }
    for (const auto& arc : std::span{ports.transitions}.subspan(state.first, state.count)) {
      if (arc.next) demand[*i] |= demand[*arc.next];
      else if (const auto exit = arc.CloseExit()) demand[*i] |= external_catch(ports.exits[*exit].original.pending);
      else if (const auto* edge = std::get_if<CompletionEdge>(&arc.origin)) {
        // A transparent handler can end the path on a raw dispatch edge.
        const auto* block = std::get_if<WorkBlockId>(&state.position);
        quota.Require(block && graph.phases[block->value].input == edge->source, ForInError::kCatchState);
        const auto& source = graph.blocks[block->value];
        for (const auto& raw : std::span{graph.edges}.subspan(source.first_edge.value, source.edge_count)) {
          if (raw.successor == edge->successor && raw.kind == FlowEdgeKind::kException)
            demand[*i] |= terminal[raw.target.value] && varying[raw.target.value];
        }
      }
    }
  }
  nodes.clear();
  for (std::size_t i = 0; i < ports.entries.size(); ++i) {
    if (ports.roots[i] && demand[*ports.roots[i]] && ports.entries[i].catcher)
      nodes.push_back(*ports.entries[i].catcher);
  }
  mark_entered(nodes, true);
}
}  // namespace
std::optional<ForwardedException> ExceptionForwarding::ForCatch(
    CatchBinding binding, std::span<const ValueId> canonical) const {
  if (binding.block.value >= blocks.size() || binding.value.value >= canonical.size()) return {};
  const auto& route = blocks[binding.block.value];
  if (route && route->payload == canonical[binding.value.value]) return route;
  return {};
}
std::variant<ExceptionForwarding, ForInFailure> AnalyzeExceptionForwarding(
    const ValueProgram& graph, std::span<const ValueId> canonical,
    ForwardingFrames frames, ForwardingReturns returns) {
  detail::ForInChecks quota;
  try {
    std::optional<ValueIdentities> owned;
    if (canonical.empty()) {
      auto indexed = AnalyzeValueIdentities(graph);
      if (const auto* error = std::get_if<ValueSimplifyError>(&indexed))
        quota.Fail(*error == ValueSimplifyError::kWorkLimit ? ForInError::kWorkLimit :
            *error == ValueSimplifyError::kResourceLimit ? ForInError::kResourceLimit : ForInError::kIdentity);
      owned.emplace(std::get<ValueIdentities>(std::move(indexed)));
      canonical = owned->canonical;
    }
    quota.Require(canonical.size() == graph.values.size(), ForInError::kIdentity);
    const auto count = graph.blocks.size();
    ExceptionForwarding result;
    quota.Reserve(result.blocks, count); result.blocks.resize(count);
    const bool track_returns = returns == ForwardingReturns::kReceiverChecks;
    std::pmr::vector<std::optional<OpId>> returned(&quota.memory);
    if (track_returns) {
      quota.Require(graph.phases.size() == count);
      returned.resize(count);
    }
    struct Pops {
      std::uint32_t local = 0;
      std::optional<std::uint32_t> tail;
      bool varying = false;
    };
    const bool count_frames = frames == ForwardingFrames::kCountPops;
    std::pmr::vector<Pops> pops(&quota.memory);
    if (count_frames) {
      result.frame_pops.resize(count);
      pops.resize(count);
    }
    const auto finish_pops = [&](std::uint32_t block) {
      if (!count_frames || !result.blocks[block]) return;
      const auto& count = pops[block];
      const auto tail = count.tail.value_or(0);
      if (!count.varying && tail <= UINT32_MAX - count.local)
        result.frame_pops[block] = count.local + tail;
    };
    std::pmr::vector<std::optional<ValueExceptionalExit>> exits(graph.ops.size(), {}, &quota.memory);
    std::pmr::vector<std::uint32_t> pending(count, 0, &quota.memory), offsets(count + 1, 0, &quota.memory);
    std::pmr::vector<WorkBlockId> predecessors(graph.edges.size(), {}, &quota.memory), queue(&quota.memory);
    std::pmr::vector<std::uint8_t> possible(count, 1, &quota.memory), terminal(count, 0, &quota.memory);
    queue.reserve(count);
    for (const auto& exit : graph.exceptional_exits) {
      quota.Require(exit.op.value < exits.size() && !exits[exit.op.value]);
      exits[exit.op.value] = exit;
    }
    for (const auto& edge : graph.edges) {
      quota.Require(edge.source.value < count && edge.target.value < count);
      if (edge.kind == FlowEdgeKind::kException) continue;
      ++pending[edge.source.value]; ++offsets[edge.target.value + 1];
    }
    for (std::size_t b = 1; b < offsets.size(); ++b) { offsets[b] += offsets[b - 1]; }
    auto cursor = std::pmr::vector<std::uint32_t>{offsets, &quota.memory};
    for (const auto& edge : graph.edges) {
      if (edge.kind != FlowEdgeKind::kException) predecessors[cursor[edge.target.value]++] = edge.source;
    }
    std::size_t receiver_checks = 0;
    for (std::uint32_t b = 0; b < count; ++b) {
      const auto& block = graph.blocks[b];
      quota.Require(block.first_op.value <= graph.ops.size() && block.op_count <= graph.ops.size() - block.first_op.value);
      for (std::uint32_t n = 0; n < block.op_count; ++n) {
        const OpId id{block.first_op.value + n}; const auto& op = graph.ops[id.value];
        if (op.life == ValueLife::kRemoved) continue;
        receiver_checks += track_returns && std::holds_alternative<ValueSuperCheck>(op.operation);
        if (const auto* thrown=std::get_if<ValueThrow>(&op.operation);thrown&&thrown->kind==ThrowKind::kValue) {
          quota.Require(op.use_count == 1 && op.first_use.value < graph.uses.size());
          const auto& use = graph.uses[op.first_use.value];
          const auto* value = std::get_if<ValueId>(&use.operand);
          if (value && value->value < canonical.size() && exits[id.value] && use.role == OperandRole::kThrownValue &&
              op.exceptional == ExceptionalCompletion::kAlwaysThrow &&
              op.normal == LanguageEffect::kNone && op.before_throw == LanguageEffect::kNone && !terminal[b]) {
            result.blocks[b] = ForwardedException{canonical[value->value], exits[id.value]->handler};
            terminal[b] = 1;
          } else possible[b] = 0;
        } else if (track_returns && std::holds_alternative<ValueReturn>(op.operation)) {
          if (terminal[b] || op.exceptional != ExceptionalCompletion::kImpossible ||
              op.normal != LanguageEffect::kNone || op.before_throw != LanguageEffect::kNone) possible[b] = 0;
          else { returned[b] = id; terminal[b] = 1; }
        } else if (!(detail::Inert(op) || ScopePop(op)) || terminal[b]) possible[b] = 0;
        else if (count_frames && ScopePop(op)) ++pops[b].local;
      }
      if (!possible[b]) {
        result.blocks[b].reset();
        if (track_returns) returned[b].reset();
      }
      if (terminal[b] || pending[b] == 0) {
        finish_pops(b);
        queue.push_back({b});
      }
    }
    // Reverse Kahn: a cycle never acquires a terminating summary. No repeated
    // handler walks; each ordinary arc participates once, including joins.
    for (std::size_t at = 0; at < queue.size(); ++at) {
      const auto b = queue[at].value;
      for (auto p = offsets[b]; p < offsets[b + 1]; ++p) {
        const auto pred = predecessors[p].value;
        if (terminal[pred]) continue;
        quota.Require(pending[pred] != 0);
        if (track_returns && returned[b]) {
          if (result.blocks[pred] || (returned[pred] && returned[pred] != returned[b])) possible[pred] = 0;
          else returned[pred] = returned[b];
        } else if (!result.blocks[b] || (track_returns && returned[pred])) possible[pred] = 0;
        else if (result.blocks[pred] && result.blocks[pred] != result.blocks[b]) possible[pred] = 0;
        else result.blocks[pred] = result.blocks[b];
        if (count_frames) {
          const auto tail = result.frame_pops[b];
          auto& summary = pops[pred];
          if (!tail || (summary.tail && summary.tail != tail)) summary.varying = true;
          else summary.tail = tail;
        }
        if (--pending[pred] == 0) {
          if (!possible[pred]) {
            result.blocks[pred].reset();
            if (track_returns) returned[pred].reset();
          }
          finish_pops(pred);
          queue.push_back({pred});
        }
      }
    }
    for (std::size_t b = 0; b < count; ++b) {
      if (pending[b] && !terminal[b]) {
        result.blocks[b].reset();
        if (track_returns) returned[b].reset();
      }
    }
    if (track_returns) {
      // Count live ingress into each terminating suffix, including any
      // exception edges. A return shared with a bypass does not belong to
      // the guard. Reuse the completed successor census for the counts.
      std::fill(pending.begin(), pending.end(), 0);
      if (!returned.empty() && returned[0]) ++pending[graph.ops[returned[0]->value].block.value];
      for (const auto& edge : graph.edges) {
        if (graph.phases[edge.source.value].reachability != PhaseReachability::kReachable) continue;
        const auto completion = returned[edge.target.value];
        if (completion && (completion != returned[edge.source.value] || edge.kind == FlowEdgeKind::kException))
          ++pending[graph.ops[completion->value].block.value];
      }
      const auto operand = [&](const ValueOp& op, OperandRole role) -> std::optional<ValueId> {
        if (op.use_count != 1 || op.first_use.value >= graph.uses.size()) return {};
        const auto& input = graph.uses[op.first_use.value];
        const auto* value = std::get_if<ValueId>(&input.operand);
        if (input.role != role || input.life != ValueLife::kLive || !value || value->value >= canonical.size()) return {};
        return canonical[value->value];
      };
      quota.Reserve(result.receiver_returns, receiver_checks);
      for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
        const auto& guard = graph.ops[i];
        const auto* check = std::get_if<ValueSuperCheck>(&guard.operation);
        if (guard.life != ValueLife::kLive || !check || check->kind != SuperCheckKind::kRequireInitialized ||
            guard.exceptional != ExceptionalCompletion::kMayThrow || !exits[i]) continue;
        const auto value = operand(guard, OperandRole::kGuardValue);
        if (!value) continue;
        const auto& block = graph.blocks[guard.block.value];
        for (const auto& edge : std::span{graph.edges}.subspan(block.first_edge.value, block.edge_count)) {
          if (edge.kind == FlowEdgeKind::kException) continue;
          if (const auto completion = returned[edge.target.value]) {
            const auto& ret = graph.ops[completion->value];
            if (pending[ret.block.value] == 1 && operand(ret, OperandRole::kReturnValue) == value)
              result.receiver_returns.push_back({{i}, *completion});
          }
        }
      }
    }
    return result;
  } catch (const ForInFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { quota.witness.kind = ForInError::kResourceLimit; return quota.witness;
  } catch (const std::length_error&) { quota.witness.kind = ForInError::kResourceLimit; return quota.witness; }
}
std::variant<ProtocolForwarding, ForInFailure> AnalyzeProtocolForwarding(
    const ValueProgram& g,const ExceptionPlan& plan,std::span<const ExceptionNode> original_nodes,
    std::span<const std::uint8_t> owned,
    std::span<const std::uint8_t> close,std::span<const std::uint8_t> retained,
    std::span<const std::uint8_t> entered, std::span<const TryId> loop_bodies,
    const CloseCompletionSummary* verified_closes) {
  detail::ForInChecks q;
  try {
    q.Require(owned.size()==plan.regions.size() && close.size()==g.blocks.size());
    q.Require(retained.empty() || retained.size()==plan.regions.size());
    q.Require(entered.empty() || entered.size()==plan.regions.size());
    std::pmr::vector<std::uint8_t> allowed_overlap(&q.memory);
    if (verified_closes)
      q.Require(verified_closes->revision == g.revision && verified_closes->cfg_revision == g.cfg_revision);
    if (verified_closes && verified_closes->completion_ports) {
      allowed_overlap.resize(plan.regions.size());
      for (const auto& region:verified_closes->regions) {
        q.Require(region.boundary && !region.boundary->missing);
        for (const auto id:region.boundary->forwarding_enclosures) {
          q.Require(id.value<allowed_overlap.size() && !owned[id.value]);
          allowed_overlap[id.value]=true;
        }
      }
    }
    auto identity=AnalyzeValueIdentities(g);
    if(const auto* e=std::get_if<ValueSimplifyError>(&identity))q.Fail(*e==ValueSimplifyError::kWorkLimit?ForInError::kWorkLimit:*e==ValueSimplifyError::kResourceLimit?ForInError::kResourceLimit:ForInError::kIdentity);
    const auto& ids=std::get<ValueIdentities>(identity);
    auto analyzed=AnalyzeExceptionForwarding(g,ids.canonical);
    if(const auto* f=std::get_if<ForInFailure>(&analyzed))return *f;
    const auto& summary=std::get<ExceptionForwarding>(analyzed);
    ProtocolForwarding out;
    const auto size=[&](auto& v,std::size_t n){q.Reserve(v,n);v.resize(n);};
    size(out.regions,plan.regions.size());size(out.blocks,g.blocks.size());size(out.operations,g.ops.size());size(out.exits,g.exceptional_exits.size());
    std::pmr::vector<std::optional<TryId>> handlers(g.blocks.size(),{},&q.memory);
    std::pmr::vector<std::uint8_t> terminal(g.blocks.size(),0,&q.memory);
    bool has_ordinary_catch = false;
    for (std::uint32_t r = 0; r < retained.size(); ++r) {
      if (!retained[r]) continue;
      const auto& binding = plan.regions[r].binding;
      q.Require(owned[r] && binding && binding->block.value < terminal.size());
      terminal[binding->block.value] = 1;
      has_ordinary_catch = true;
    }
    std::pmr::vector<WorkBlockId> queue(&q.memory);queue.reserve(g.blocks.size());
    // A try wholly inside a protocol loop body (body and handler) may remain an
    // ordinary user try when its handler is not a transparent forward. Merged
    // wrapper intervals (nested bodies collapse) and binary search keep this
    // O((W+R) log W).
    std::pmr::vector<std::pair<std::uint32_t,std::uint32_t>> bodies(&q.memory);bodies.reserve(loop_bodies.size());
    for(const auto t:loop_bodies){q.Require(t.value<plan.layout.regions.size());const auto& range=plan.layout.regions[t.value].body;bodies.push_back({range.begin.value,range.end.value});}
    std::sort(bodies.begin(),bodies.end(),[&](const auto& a,const auto& b){return a<b;});
    std::size_t merged=0;
    for(const auto& b:bodies){if(merged && b.first<bodies[merged-1].second)bodies[merged-1].second=std::max(bodies[merged-1].second,b.second);else bodies[merged++]=b;}
    bodies.resize(merged);
    const auto nested=[&](std::uint32_t r) {
      const auto& layout=plan.layout.regions[r];
      const auto begin=std::min(layout.body.begin.value,layout.handler.begin.value),end=std::max(layout.body.end.value,layout.handler.end.value);
      auto it=std::upper_bound(bodies.begin(),bodies.end(),std::pair{begin,UINT32_MAX},[&](const auto& a,const auto& b){return a<b;});
      if(it==bodies.begin())return false;--it;return it->first<=begin && end<=it->second;
    };
    // A preserved ordinary try can coexist with a checked loop protocol.
    // Prove that its two ranges do not contain a projected close operation by
    // indexing close occurrences once. Partial overlaps still need their own
    // enclosing/loop-body ownership proof.
    std::pmr::vector<std::uint32_t> overlap(plan.layout.scopes.size()+1,0,&q.memory);
    for(std::size_t b=0;b<close.size();++b){if(close[b]){const auto i=g.phases[b].instruction.value;q.Require(i+1<overlap.size());++overlap[i+1];}}
    for(std::size_t i=1;i<overlap.size();++i){overlap[i]+=overlap[i-1];}
    const auto disjoint = [&](InstructionRange range) {
      q.Require(range.begin.value <= range.end.value && range.end.value < overlap.size());
      return overlap[range.begin.value] == overlap[range.end.value];
    };
    for(std::uint32_t r=0;r<plan.regions.size();++r) {
      if(owned[r] || plan.layout.regions[r].inactive)continue;
      const auto& region=plan.regions[r];q.witness.block=region.handler;
      const auto& layout = plan.layout.regions[r];
      const auto route=region.binding?summary.ForCatch(*region.binding,ids.canonical):std::nullopt;
      // A catch does not protect its own instructions. A sealed close may
      // execute there under ordinary catch ownership. Keep an effectful
      // handler for the ordinary control builder, which proves its entry
      // and projects the close ports inside the catch.
      if (!route && (nested(r) || (disjoint(layout.body) &&
          (disjoint(layout.handler) || verified_closes)))) {
        if (region.binding) {
          q.Require(region.binding->block.value < terminal.size());
          terminal[region.binding->block.value] = 1;
          has_ordinary_catch = true;
        }
        continue;
      }
      q.Require(region.binding && route,ForInError::kExceptionCorrespondence);
      if (route->destination) q.Require(route->destination->entry.value < g.blocks.size());
      out.regions[r] = route;
    }
    if (has_ordinary_catch) {
      const auto can_retain = [&](std::uint32_t region) {
        const auto& layout = plan.layout.regions[region];
        return !(region < allowed_overlap.size() && allowed_overlap[region]) &&
            disjoint(layout.body) && disjoint(layout.handler);
      };
      // A transparent rethrow can still carry live register state to the
      // enclosing handler. A single incoming edge or a pure copy may alias
      // that state to a varying phi owned by the forwarding Catch. Retain
      // that Catch when an original use consumes its value outside the handler.
      for (std::uint32_t r = 0; r < out.regions.size(); ++r) {
        if (!out.regions[r] || !can_retain(r)) continue;
        handlers[plan.regions[r].binding->block.value] = TryId{r};
      }
      std::pmr::vector<std::uint8_t> varying(g.blocks.size(), 0, &q.memory);
      std::pmr::vector<std::uint8_t> needs_snapshot(g.blocks.size(), 0, &q.memory);
      const auto instruction = [&](WorkBlockId block) {
        const auto input = g.phases[block.value].input;
        q.Require(input.value < original_nodes.size());
        return original_nodes[input.value].instruction;
      };
      const auto escapes = [&](const auto& value, InstructionRange range) {
        for (auto at = value.first_use; at; at = g.uses[at->value].next) {
          const auto& use = g.uses[at->value];
          if (use.life != ValueLife::kLive) continue;
          WorkBlockId consumer;
          if (const auto* op = std::get_if<OpId>(&use.owner)) {
            consumer = g.ops[op->value].block;
          } else {
            const auto join = std::get<ValueId>(use.owner);
            // A projected join reads its stable source directly. The relay
            // copy is not consumed when every arm has that same identity.
            if (SourcePhiAlias(g, ids.canonical, join)) continue;
            consumer = std::get<PhiDefinition>(g.values[join.value].origin).block;
          }
          const auto site = instruction(consumer);
          if (site < range.begin || site >= range.end) {
            return true;
          }
        }
        return false;
      };
      for (std::uint32_t v = 0; v < g.values.size(); ++v) {
        const auto& value = g.values[v];
        if (value.life != ValueLife::kLive) continue;
        const auto root = ids.canonical[v];
        // A relay may pass a register to its destination without any
        // join. Its local definition must survive if an ordinary handler
        // reads it, even when the canonical value predates the relay.
        if (const auto* result = std::get_if<OpResult>(&value.origin)) {
          const auto block = g.ops[result->op.value].block;
          const auto site = instruction(block);
          q.Require(site.value < plan.layout.scopes.size());
          const auto scope = plan.layout.scopes[site.value];
          if (scope && scope->part == CatchPart::kHandler && out.regions[scope->region.value] &&
              escapes(value, plan.layout.regions[scope->region.value].handler))
            needs_snapshot[plan.regions[scope->region.value].binding->block.value] = 1;
        }
        // A common SSA root can still need its own source binding. A Phi
        // rooted in another Catch or join cannot borrow that binding here
        // without the later activation/scope proof. Keep an independent
        // rethrow with its original snapshot when its destination is ordinary.
        if (const auto* input = std::get_if<PhiDefinition>(&value.origin)) {
          q.Require(input->block.value < g.phases.size());
          if (g.phases[input->block.value].phase == ExceptionPhase::kCatch &&
              !SourcePhiAlias(g, ids.canonical, ValueId{v}))
            needs_snapshot[input->block.value] = 1;
        }
        const auto* phi = std::get_if<PhiDefinition>(&g.values[root.value].origin);
        if (!phi) continue;
        const auto block = phi->block.value;
        q.Require(block < varying.size());
        if (root == ValueId{v}) varying[block] = 1;
        if (!handlers[block] || terminal[block]) continue;
        const auto range = plan.layout.regions[handlers[block]->value].handler;
        if (escapes(value, range)) terminal[block] = 1;
      }
      for (std::uint32_t r = 0; r < out.regions.size(); ++r) {
        if (!out.regions[r] || !can_retain(r)) continue;
        const auto block = plan.regions[r].binding->block.value;
        if (terminal[block]) out.regions[r].reset();
        handlers[block].reset();
      }
      // A rethrow into a retained catch with its own inputs owns their
      // original Before snapshot. Reverse links propagate retention through
      // successive handlers without depending on try-table order.
      std::pmr::vector<std::optional<TryId>> incoming(g.blocks.size(), {}, &q.memory),
          next(plan.regions.size(), {}, &q.memory);
      bool reaches_entered_close = false;
      for (std::uint32_t r = 0; r < out.regions.size(); ++r) {
        const auto& route = out.regions[r];
        if (!route || !route->destination) continue;
        const auto target = route->destination->entry.value;
        const bool flat_close = verified_closes && !verified_closes->completion_ports && close[target];
        // A relay can own a snapshot even when the receiving handler
        // has no phi. Its commit still needs the original catch scope.
        const auto source = plan.regions[r].binding->block.value;
        const bool snapshot = varying[target] ||
            (!close[target] && (needs_snapshot[target] || needs_snapshot[source]));
        if ((!snapshot && !flat_close) || !can_retain(r)) continue;
        next[r] = incoming[target];
        incoming[target] = TryId{r};
        reaches_entered_close |= close[target] != 0;
      }
      if (reaches_entered_close && verified_closes && !entered.empty())
        IndexCloseCatchStorage(g, plan, *verified_closes, original_nodes, entered, varying, terminal, q);
      for (std::uint32_t b = 0; b < terminal.size(); ++b) {
        if (terminal[b] && incoming[b]) queue.push_back({b});
      }
      for (std::size_t i = 0; i < queue.size(); ++i) {
        for (auto route = incoming[queue[i].value]; route; route = next[route->value]) {
          out.regions[route->value].reset();
          const auto handler = plan.regions[route->value].binding->block;
          q.Require(handler.value < terminal.size());
          if (!terminal[handler.value] && incoming[handler.value]) queue.push_back(handler);
          terminal[handler.value] = 1;
        }
      }
      queue.clear();
    }
    // An entered close handler's port proof owns the incoming state.
    for (std::uint32_t r = 0; r < entered.size(); ++r) {
      if (!entered[r] || !plan.regions[r].binding) continue;
      const auto block = plan.regions[r].binding->block;
      q.Require(owned[r] && block.value < terminal.size());
      terminal[block.value] = 1;
    }
    for (std::uint32_t r = 0; r < out.regions.size(); ++r) {
      if (!out.regions[r]) continue;
      const auto& region = plan.regions[r];
      q.witness.block = region.handler;
      const auto handler = region.binding->block;
      q.Require(handler.value < handlers.size() && !terminal[handler.value], ForInError::kCatchState);
      if(!handlers[handler.value]){handlers[handler.value]=TryId{r};out.blocks[handler.value]=TryId{r};queue.push_back(handler);}
      else q.Require(out.regions[handlers[handler.value]->value]==out.regions[r],ForInError::kExceptionCorrespondence);
    }
    // The forwarder owns its handler only. A verified close may separately
    // own effects inside its protected range; its physical exits remain in
    // the completion-port proof. The handler itself must always be disjoint.
    for(std::size_t r=0;r<out.regions.size();++r) {
      const bool shared=r<allowed_overlap.size() && allowed_overlap[r];
      if (!out.regions[r] && !shared) continue;
      q.witness.block=plan.regions[r].handler;
      const auto& layout=plan.layout.regions[r];
      q.Require(out.regions[r] && disjoint(layout.handler) &&
          (shared || disjoint(layout.body)),ForInError::kCatchState);
      if (shared) {
        if (out.close_enclosures.size() == out.close_enclosures.capacity())
          q.Reserve(out.close_enclosures, out.close_enclosures.empty() ? 1 : 2 * out.close_enclosures.size());
        out.close_enclosures.push_back({static_cast<std::uint32_t>(r)});
      }
    }
    // Walk a shared handler only once. The summary already proved universal
    // termination and inertness; this census proves disjointness and entries.
    for(std::size_t i=0;i<queue.size();++i) {
      const auto b=queue[i];q.witness.block=b;const auto r=*out.blocks[b.value];
      q.Require(!close[b.value] && summary.blocks[b.value]==out.regions[r.value],ForInError::kCatchState);
      const auto& block=g.blocks[b.value];
      for(std::uint32_t o=0;o<block.op_count;++o){out.operations[block.first_op.value+o]=r;}
      for(std::uint32_t e=0;e<block.edge_count;++e){const auto& edge=g.edges[block.first_edge.value+e];
        // The terminal throw's dispatch edge belongs to its enclosing route,
        // not to the normal forwarding path summarized above.
        if(edge.kind==FlowEdgeKind::kException)continue;
        if(out.blocks[edge.target.value])q.Require(out.regions[out.blocks[edge.target.value]->value]==out.regions[r.value],ForInError::kExceptionCorrespondence);
        else {out.blocks[edge.target.value]=r;queue.push_back(edge.target);}
      }
    }
    // Enclosing transparent handlers may forward again. Resolve the finite
    // route forest by reverse Kahn; a cycle never authorizes erasure.
    std::pmr::vector<std::uint32_t> pending(plan.regions.size(),0,&q.memory),offset(plan.regions.size()+1,0,&q.memory),pred(plan.regions.size(),0,&q.memory),ready(&q.memory);
    ready.reserve(plan.regions.size());
    for(std::uint32_t r=0;r<out.regions.size();++r){if(!out.regions[r])continue;
      if(const auto dest=out.regions[r]->destination){q.Require(dest->entry.value<handlers.size() && (handlers[dest->entry.value] || terminal[dest->entry.value]),ForInError::kCatchState);
        if(terminal[dest->entry.value])ready.push_back(r);
        else {const auto parent=*handlers[dest->entry.value];pending[r]=1;++offset[parent.value+1];}}
      else ready.push_back(r);
    }
    for(std::size_t r=1;r<offset.size();++r){offset[r]+=offset[r-1];}
    auto cursor=std::pmr::vector<std::uint32_t>(offset,&q.memory);
    for(std::uint32_t r=0;r<out.regions.size();++r){if(out.regions[r] && out.regions[r]->destination && !terminal[out.regions[r]->destination->entry.value])pred[cursor[handlers[out.regions[r]->destination->entry.value]->value]++]=r;}
    for(std::size_t i=0;i<ready.size();++i)for(auto p=offset[ready[i]];p<offset[ready[i]+1];++p){pending[pred[p]]=0;ready.push_back(pred[p]);}
    for(std::uint32_t r=0;r<out.regions.size();++r){q.Require(!pending[r],ForInError::kExceptionCorrespondence);}
    struct ClosedRoute {
      IteratorProtocolId protocol;
      std::optional<ClosedGateArrival::Premise> premise;
      bool composed = false;
    };
    const auto* ports = verified_closes ? verified_closes->completion_ports.get() : nullptr;
    std::pmr::vector<std::optional<ClosedRoute>> closed_routes(&q.memory);
    const auto arrival = [&](auto premise, CompletionEdge edge) -> const ClosedGateArrival* {
      const auto key = std::pair{premise.selector, edge};
      const auto& arrivals = ports->closed_gate_arrivals;
      const auto found = std::lower_bound(arrivals.begin(), arrivals.end(), key,
          [&](const auto& arm, auto key) { return std::pair{arm.selector, arm.edge} < key; });
      return found != arrivals.end() && std::pair{found->selector, found->edge} == key ? &*found : nullptr;
    };
    if (ports && !ports->relay_gates.empty() &&
        std::any_of(ports->closed_gate_arrivals.begin(), ports->closed_gate_arrivals.end(),
            [&](const auto& arm) { return arm.premise.has_value(); })) {
      // The forwarding census already proved universal termination with the
      // original exception value. Process its handlers destination-first.
      // Each terminal edge must select the same closed route and premise.
      struct Dispatch {
        const WorkEdge* edge;
        std::optional<std::size_t> next;
      };
      std::pmr::vector<Dispatch> dispatches(&q.memory);
      std::pmr::vector<std::optional<std::size_t>> heads(out.regions.size(), {}, &q.memory);
      closed_routes.resize(out.regions.size());
      for (const auto& edge : g.edges) {
        if (edge.kind != FlowEdgeKind::kException || !out.blocks[edge.source.value]) continue;
        const auto owner = out.blocks[edge.source.value]->value;
        dispatches.push_back({&edge, heads[owner]});
        heads[owner] = dispatches.size() - 1;
      }
      const auto on_dispatch = [&](const WorkEdge& edge,
          ExceptionNodeId catcher) -> std::optional<ClosedRoute> {
        const CompletionEdge key{g.phases[edge.source.value].input, edge.successor};
        if (const auto parent = handlers[edge.target.value]) {
          auto route = closed_routes[parent->value];
          if (!route) return {};
          route->composed = true;
          if (!route->premise) return route;
          if (route->premise->catcher != g.phases[edge.target.value].input) return {};
          const auto* arm = arrival(*route->premise, key);
          if (!arm || (arm->premise && arm->premise->catcher != catcher)) return {};
          route->premise = arm->premise;
          return route;
        }
        const auto& gates = ports->relay_gates;
        const auto found = std::lower_bound(gates.begin(), gates.end(), key,
            [&](const auto& gate, auto key) { return gate.guard.dispatch < key; });
        if (found == gates.end() || found->guard.dispatch != key || found->guard.catcher != catcher)
          return {};
        q.Require(found->root < ports->qualified.size(), ForInError::kExceptionCorrespondence);
        const auto& root = ports->qualified[found->root];
        const auto* entry = std::get_if<CompletionEntryIndex>(&root.position);
        q.Require(entry && entry->value < ports->entries.size(), ForInError::kExceptionCorrespondence);
        if (root.executes) return {};
        return ClosedRoute{ports->entries[entry->value].protocol,
            ClosedGateArrival::Premise{found->guard.selector, catcher}};
      };
      for (const auto r : ready) {
        const auto head = heads[r];
        if (!head) continue;
        const auto catcher = g.phases[plan.regions[r].binding->block.value].input;
        auto route = on_dispatch(*dispatches[*head].edge, catcher);
        if (!route) continue;
        bool agrees = true;
        for (auto at = dispatches[*head].next; at; at = dispatches[*at].next) {
          const auto next = on_dispatch(*dispatches[*at].edge, catcher);
          if (!next || (route->premise && next->premise && route->premise != next->premise) ||
              route->protocol != next->protocol) {
            agrees = false;
            break;
          }
          if (next->premise) route->premise = next->premise;
        }
        if (agrees) closed_routes[r] = route;
      }
    }
    for(std::uint32_t x=0;x<g.exceptional_exits.size();++x){const auto& exit=g.exceptional_exits[x];if(!exit.handler)continue;
      const auto h=exit.handler->entry;q.Require(h.value<handlers.size());if(handlers[h.value])out.exits[x]=handlers[h.value];
    }
    std::pmr::vector<std::optional<std::uint32_t>> exit_by_op(g.ops.size(),{},&q.memory);
    std::pmr::vector<std::uint8_t> incoming(g.exceptional_exits.size(),0,&q.memory);
    for(std::uint32_t e=0;e<g.exceptional_exits.size();++e){const auto op=g.exceptional_exits[e].op;q.Require(op.value<exit_by_op.size() && !exit_by_op[op.value]);exit_by_op[op.value]=e;}
    for(const auto& edge:g.edges){if(!out.blocks[edge.target.value])continue;
      if(edge.kind==FlowEdgeKind::kException){q.Require(handlers[edge.target.value],ForInError::kExceptionCorrespondence);const auto& phase=g.phases[edge.source.value];q.Require(phase.operation && exit_by_op[phase.operation->value],ForInError::kExceptionCorrespondence);
        const auto e=*exit_by_op[phase.operation->value];q.Require(out.exits[e] && !incoming[e] && g.exceptional_exits[e].handler && g.exceptional_exits[e].handler->entry==edge.target,ForInError::kExceptionCorrespondence);incoming[e]=1;
        if (closed_routes.empty() || out.blocks[edge.source.value]) continue;
        const auto& route = closed_routes[handlers[edge.target.value]->value];
        if (!route || !route->composed) continue;
        if (route->premise) {
          const auto* arm = arrival(*route->premise, {phase.input, edge.successor});
          if (!arm || arm->premise) continue;
        }
        if (out.closed_dispatches.size() == out.closed_dispatches.capacity())
          q.Reserve(out.closed_dispatches, std::max(std::size_t{1}, 2 * out.closed_dispatches.capacity()));
        out.closed_dispatches.push_back({e});
      }
      else q.Require(out.blocks[edge.source.value] && out.regions[out.blocks[edge.source.value]->value]==out.regions[out.blocks[edge.target.value]->value],ForInError::kExceptionCorrespondence);
    }
    for(std::size_t e=0;e<out.exits.size();++e){q.Require(!out.exits[e] || incoming[e],ForInError::kExceptionCorrespondence);}
    std::sort(out.closed_dispatches.begin(), out.closed_dispatches.end(), [&](auto left, auto right) {
      return left < right;
    });
    return out;
  }catch (const ForInFailure& f){return f;}catch(const std::bad_alloc&){return ForInFailure{ForInError::kResourceLimit};}catch(const std::length_error&){return ForInFailure{ForInError::kResourceLimit};}
}
}  // namespace abcd::source
