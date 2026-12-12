// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "for_of_derivation.h"
#include "for_of_evaluation.h"
#include "completion_ports.h"
#include "abcd/analysis/coroutine.h"
#include "abcd/analysis/detail/prepaid_shared.h"
#include "../analysis/idf_scratch.h"
#include "../analysis/value_edits.h"
#include <deque>
#include <stdexcept>
namespace abcd::source {
namespace {
using namespace analysis;
using Error=ForOfIterationError;
struct Quota {
  analysis::detail::IdfScratch memory;std::uint64_t initial,left;
  explicit Quota(SemanticBudget b):memory(b.bytes),initial(b.work),left(b.work){}
  void Step(std::uint64_t n=1){if(n>left)throw ForOfIterationFailure{Error::kWorkLimit};left-=n;}
  void Require(bool b){if(!b)throw ForOfIterationFailure{Error::kCorrespondence};}
  SemanticBudget Remaining()const{return {memory.Available(),left};}
  void Retain(std::size_t n){memory.Retain(n);}
  template<class T>void Array(std::vector<T>& v,std::size_t n){if(n>UINT32_MAX || n>memory.Available()/sizeof(T))throw ForOfIterationFailure{Error::kResourceLimit};Step(n);Retain(n*sizeof(T));v.resize(n);Retain((v.capacity()-n)*sizeof(T));}
};
std::optional<std::int32_t> ResumeInteger(const ValueProgram& graph, const ForOfIdentityIndex& identity,
    const ValueOperand& operand) {
  if (const auto* integer = std::get_if<analysis::IntegerLiteral>(&operand)) return integer->value;
  const auto* value = std::get_if<ValueId>(&operand);
  if (!value) return {};
  const auto* definition = std::get_if<OpResult>(&graph.values[identity.canonical[value->value].value].origin);
  if (!definition) return {};
  const auto constant = ImmediateCopyOperand(graph, definition->op);
  const auto* integer = constant ? std::get_if<analysis::IntegerLiteral>(&*constant) : nullptr;
  return integer ? std::optional{integer->value} : std::nullopt;
}

void IndexDelegateReturns(const ValueProgram& graph, const ForOfEvaluationInput& input,
    ForOfEvaluationPlan& plan, Quota& quota) {
  quota.Step(input.input.flow.yields.size());
  const auto count = std::ranges::count_if(input.input.flow.yields, [](const auto& site) {
    return site.origin.return_iterator.has_value();
  });
  if (!count) return;
  std::pmr::vector<std::pair<abc::CodeOffset, IteratorProtocolId>> acquisitions(&quota.memory);
  acquisitions.reserve(plan.identity.loops.size());
  for (const auto& loop : plan.identity.loops) {
    quota.Step();
    if (!loop.await) continue;
    const auto& origin = graph.origins[graph.ops[loop.acquisition.value].origin.value];
    acquisitions.emplace_back(origin.original.value_or(origin.pc), loop.protocol);
  }
  std::ranges::sort(acquisitions, [&](const auto& left, const auto& right) {
    quota.Step();
    return left < right;
  });
  quota.Array(plan.delegate_returns, count);
  std::size_t next = 0;
  for (std::uint32_t index = 0; index < graph.ops.size(); ++index) {
    quota.Step();
    const auto* yield = std::get_if<ValueYield>(&graph.ops[index].operation);
    if (!yield || !yield->origin.return_iterator) continue;
    const auto pc = *yield->origin.return_iterator;
    const auto owner = std::lower_bound(acquisitions.begin(), acquisitions.end(), pc,
        [&](const auto& entry, abc::CodeOffset offset) {
          quota.Step();
          return entry.first < offset;
        });
    quota.Require(owner != acquisitions.end() && owner->first == pc &&
        (std::next(owner) == acquisitions.end() || std::next(owner)->first != pc) &&
        next < plan.delegate_returns.size());
    plan.delegate_returns[next++] = {{index}, owner->second};
  }
  quota.Require(next == plan.delegate_returns.size());
}

bool PreservesAwaitedYieldReturn(const ExceptionFlow& flow, const YieldRegion& yield,
    const ProtocolCloseUnit& action, std::span<const CloseOutcomeLeaving> ports, Quota& quota) {
  if (yield.execution != YieldExecution::kAsynchronous || !yield.return_route || !yield.return_route->completion ||
      !std::holds_alternative<std::monostate>(action.pending.payload)) return false;
  // Generator normalization proves the awaited payload and replaces its VM
  // settlement operand with undefined. Only the close's verified exits to
  // that exact terminal can inherit the native yield's pending payload.
  const auto completion = *yield.return_route->completion;
  bool preserves = false;
  for (const auto& port : ports) {
    quota.Step();
    if (port.pending.kind == PendingCompletionKind::kThrow) continue;
    const auto* exit = std::get_if<CompletionCallerExit>(&port.exit);
    if (port.pending != action.pending || !exit || exit->source.value >= flow.nodes.size()) return false;
    const auto& node = flow.nodes[exit->source.value];
    if (node.phase != ExceptionPhase::kCommit || node.instruction.value >= flow.instructions.size()) return false;
    const auto& terminal = flow.instructions[node.instruction.value];
    if (!std::holds_alternative<ReturnOperation>(terminal.operation) ||
        terminal.origin.value_or(terminal.pc) != completion) return false;
    preserves = true;
  }
  return preserves;
}

void IndexYieldReturns(const ValueProgram& graph, const ForOfEvaluationInput& input,
    ForOfEvaluationPlan& plan, Quota& quota) {
  if (!plan.completion_ports || input.input.flow.yields.empty()) return;
  struct Site { abc::CodeOffset branch; OpId yield; };
  std::pmr::vector<Site> sites(&quota.memory);
  const auto original_pc = [&](OpId id) {
    const auto& origin = graph.origins[graph.ops[id.value].origin.value];
    return origin.original.value_or(origin.pc);
  };
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    quota.Step(); const auto& op = graph.ops[i];
    if (const auto* yield = std::get_if<ValueYield>(&op.operation); yield && op.result &&
        yield->origin.return_route && yield->origin.return_route->completion)
      sites.push_back({yield->origin.return_route->branch, {i}});
  }
  if (sites.empty()) return;
  std::ranges::sort(sites, [&](auto a, auto b) { quota.Step(); return a.branch < b.branch; });
  const auto& control = input.control;
  for (std::uint32_t index = 0; index < control.units.size(); ++index) {
    quota.Step();
    const auto* unit = std::get_if<PhaseControlUnit>(&control.units[index]);
    const auto& layout = control.skeleton.nodes[index];
    if (!unit || !layout.arms || layout.decision || !layout.arms->fallthrough) continue;
    const auto& phase = graph.phases[unit->block.value];
    if (phase.phase != ExceptionPhase::kCommit || !phase.operation) continue;
    const auto branch = *phase.operation;
    const auto& dispatch = graph.ops[branch.value];
    const auto* test = std::get_if<ValueBranch>(&dispatch.operation);
    if (!test || test->predicate != UnaryOperator::kFalseOrZero || dispatch.use_count != 1) continue;
    const auto pc = original_pc(branch);
    const auto site = std::ranges::lower_bound(sites, pc,
        [&](auto a, auto b) { quota.Step(); return a < b; }, &Site::branch);
    if (site == sites.end() || site->branch != pc) continue;
    const auto return_arm = *layout.arms->fallthrough;
    auto close = return_arm;
    const auto& yield = graph.ops[site->yield.value];
    const auto& origin = std::get<ValueYield>(yield.operation).origin;
    std::optional<OpId> preparation;
    std::optional<EdgeId> preparation_commit, close_entry;
    std::optional<WorkBlockId> return_block;
    if (const auto* first = std::get_if<PhaseControlUnit>(&control.units[return_arm.value])) {
      // O0 can preserve the normalized RETURN test as a local scalar write.
      // Its Before and Commit belong to this completion, with the same
      // reachability and invariant Boolean certified by generator preparation.
      const auto& capture = graph.phases[first->block.value];
      const auto& first_node = control.skeleton.nodes[return_arm.value];
      if (capture.phase != ExceptionPhase::kBefore || !capture.operation || !first_node.next || first_node.arms) continue;
      const auto& sites = input.input.flow.yields;
      const auto yield_pc = graph.origins[yield.origin.value].pc;
      const auto normalized = std::ranges::lower_bound(sites, yield_pc,
          [&](auto a, auto b) { quota.Step(); return a < b; }, &YieldSite::pc);
      if (normalized == sites.end() || normalized->pc != yield_pc ||
          normalized->return_test_capture != graph.origins[graph.ops[capture.operation->value].origin.value].pc) continue;
      const auto stored = ImmediateCopyOperand(graph, *capture.operation);
      const auto* truth = stored ? std::get_if<SpecialValue>(&*stored) : nullptr;
      if (!truth || *truth != SpecialValue::kTrue) continue;
      const auto commit_id = *first_node.next;
      const auto* commit_unit = std::get_if<PhaseControlUnit>(&control.units[commit_id.value]);
      const auto& commit_node = control.skeleton.nodes[commit_id.value];
      if (!commit_unit || !commit_node.next || commit_node.arms) continue;
      const auto& commit = graph.phases[commit_unit->block.value];
      if (commit.phase != ExceptionPhase::kCommit || commit.operation != capture.operation) continue;
      const auto& before = graph.blocks[first->block.value];
      const auto& after = graph.blocks[commit_unit->block.value];
      if (before.edge_count != 1 || after.edge_count != 1 ||
          graph.edges[before.first_edge.value].target != commit_unit->block) continue;
      close = *commit_node.next;
      preparation = capture.operation;
      preparation_commit = before.first_edge;
      close_entry = after.first_edge;
      return_block = first->block;
    }
    const auto* action = std::get_if<ProtocolCloseUnit>(&control.units[close.value]);
    if (!action || action->pending.kind != PendingCompletionKind::kReturn ||
        action->continuation != CloseContinuationPlacement::kOrdinary || control.skeleton.nodes[close.value].next ||
        !std::holds_alternative<CompletionCaller>(action->pending.target)) continue;
    if (close_entry) {
      const auto& original = graph.edges[close_entry->value];
      if (action->entry != CompletionEdge{graph.phases[original.source.value].input, original.successor}) continue;
    }
    const auto continuation = layout.arms->taken ? layout.arms->taken : layout.next;
    if (!continuation || (layout.arms->taken && layout.next) || continuation->value >= control.skeleton.nodes.size()) continue;
    const auto* next_phase = continuation->value < control.units.size()
        ? std::get_if<PhaseControlUnit>(&control.units[continuation->value]) : nullptr;
    const auto& synthetic = control.skeleton.nodes[continuation->value].synthetic;
    const auto* loop = std::get_if<LoopTransfer>(&synthetic);
    const auto* region = std::get_if<RegionTransfer>(&synthetic);
    const auto* arc = loop ? std::get_if<EdgeId>(&loop->source)
        : region ? std::get_if<EdgeId>(&region->source) : nullptr;
    std::optional<EdgeId> next, returned;
    const auto& block = graph.blocks[unit->block.value];
    for (std::uint32_t offset = 0; offset < block.edge_count; ++offset) {
      quota.Step(); const EdgeId edge{block.first_edge.value + offset};
      const auto& original = graph.edges[edge.value];
      if (original.kind == FlowEdgeKind::kTaken) {
        const auto destination = graph.phases[original.target.value].operation;
        if (!destination || original_pc(*destination) != origin.continuation) continue;
        // In a structured loop or labelled region the original NEXT edge
        // can own a transfer instead of a separate destination statement.
        // Keep that verified transfer and its original edge copies.
        if ((next_phase && original.target == next_phase->block) ||
            (arc && arc->value < control.arcs.size() && arc->value < control.skeleton.edges.size() &&
             control.arcs[arc->value].edge == edge && control.skeleton.edges[arc->value].owner == ControlId{index} &&
             control.skeleton.edges[arc->value].placement == EdgePlacement::kTaken)) next = edge;
      }
      if (original.kind == FlowEdgeKind::kFallthrough && (return_block ?
          original.target == *return_block : action->entry == CompletionEdge{phase.input, original.successor})) returned = edge;
    }
    if (!next || !returned) continue;
    const auto* condition = std::get_if<ValueId>(&graph.uses[dispatch.first_use.value].operand);
    const auto* definition = condition ? std::get_if<OpResult>(&graph.values[condition->value].origin) : nullptr;
    if (!definition || !graph.values[condition->value].first_use ||
        *graph.values[condition->value].first_use != dispatch.first_use || graph.uses[dispatch.first_use.value].next) continue;
    const auto& predicate = graph.ops[definition->op.value];
    const auto* equal = std::get_if<ValueBinary>(&predicate.operation);
    if (!equal || equal->op != BinaryOperator::kEqual || predicate.use_count != 2) continue;
    const auto lhs = ResumeInteger(graph, plan.identity, graph.uses[predicate.first_use.value].operand);
    const auto rhs = ResumeInteger(graph, plan.identity, graph.uses[predicate.first_use.value + 1].operand);
    if (lhs != static_cast<std::int32_t>(CoroutineResumeMode::kNext) ||
        rhs != static_cast<std::int32_t>(CoroutineResumeMode::kReturn)) continue;
    const auto* payload = std::get_if<SsaValueId>(&action->pending.payload);
    const bool same_payload = payload && payload->value < graph.input.values.size() &&
        plan.identity.canonical[graph.input.values[payload->value].value] == plan.identity.canonical[yield.result->value];
    if (!same_payload && (action->first_port > control.protocol_ports.size() ||
        action->port_count > control.protocol_ports.size() - action->first_port ||
        !PreservesAwaitedYieldReturn(input.input.flow, origin, *action,
            std::span(control.protocol_ports).subspan(action->first_port, action->port_count), quota))) continue;
    // Mode is the normalized NEXT constant. This comparison cannot invoke
    // numeric coercion or write an external slot. Its sole source read is the
    // dispatch; the independently checked close owns the other completion.
    if (plan.yield_returns.empty()) {
      quota.Array(plan.yield_returns, sites.size());
      plan.yield_returns.clear();
    }
    quota.Require(plan.yield_returns.size() < plan.yield_returns.capacity());
    plan.yield_returns.push_back({site->yield, definition->op, branch, action->protocol,
        close, *continuation, *next, *returned, preparation, preparation_commit, close_entry});
  }
  std::ranges::sort(plan.yield_returns, [&](auto a, auto b) { quota.Step(); return a < b; },
      &ForOfYieldReturn::branch);
  quota.Require(std::ranges::is_sorted(plan.yield_returns, [&](auto a, auto b) { quota.Step(); return a < b; },
      &ForOfYieldReturn::yield));
}
// absorb_copies: without a port graph, also absorb plain register copies of
// private close state from the loop body. Optimized code spills that state
// into handler registers; it is tried only after the stricter plan refuses.
void Index(const ValueProgram& g,const ForOfEvaluationInput& source,ForOfEvaluationPlan& p,Quota& q,bool absorb_copies) {
  q.Array(p.operations,g.ops.size());q.Array(p.values,g.values.size());q.Array(p.uses,g.uses.size());
  for(std::size_t o=0;o<p.operations.size();++o){q.Step();p.operations[o]=p.identity.operations[o];}
  for (const auto& route : p.yield_returns) for (const auto op : {route.predicate, route.branch}) {
    q.Step(); q.Require(!p.operations[op.value]);
    p.operations[op.value] = ForOfMember{route.protocol, ForOfRole::kYieldReturnDispatch};
  }
  for (const auto& route : p.yield_returns) if (route.preparation) {
    q.Step(); q.Require(!p.operations[route.preparation->value]);
    p.operations[route.preparation->value] = ForOfMember{route.protocol, ForOfRole::kYieldReturnDispatch};
  }
  std::pmr::vector<std::uint8_t> ordinary(g.values.size(),0,&q.memory);
  std::pmr::deque<ValueId> pending(&q.memory);
  std::pmr::vector<std::uint8_t> body_nodes(source.input.flow.nodes.size(),0,&q.memory);
  const auto* ports=source.ownership.Summary().completion_ports.get();
  bool inline_closes=ports!=nullptr;
  for(const auto& region:source.ownership.Summary().regions)for(const auto& range:region.boundary->protected_ranges){q.Step();if(range.role==ProtectedRangeRole::kLoopBody){inline_closes|=!range.protocol.empty();for(const auto node:range.ordinary){q.Step();q.Require(node.value<body_nodes.size());body_nodes[node.value]=1;}}}

  const auto keep=[&](ValueId v){q.Step();if(!ordinary[v.value]){ordinary[v.value]=1;pending.push_back(v);}};
  // Observable ordinary uses are roots; pure transport is followed backwards,
  // not promoted to an observation of dead VM state. The success value is an explicit protocol output,
  // not an internal iterator value, including its real body copies/phis.
  for(const auto& d:p.iteration.definitions){q.Step();keep(d.value);}
  // A handler no protocol owns is the user's catch: its payload is a source
  // parameter even when its body holds an inline close copy.
  {
    std::pmr::vector<std::uint8_t> owned(source.regions.regions.size(),0,&q.memory);
    for(const auto& region:source.ownership.Summary().regions)if(region.boundary)
      for(const auto id:region.boundary->regions){q.Step();if(id.value<owned.size())owned[id.value]=1;}
    for(std::size_t r=0;r<owned.size();++r){q.Step();
      if(!owned[r] && source.regions.regions[r].binding && (source.ownership.Forwarding().regions.empty() || !source.ownership.Forwarding().regions[r]))
        keep(source.regions.regions[r].binding->value);}
  }
  if(ports)for(const auto& loop:p.identity.loops) {
    const auto& acquire=g.ops[loop.acquisition.value];
    for(std::uint32_t u=0;u<acquire.use_count;++u) {
      q.Step();if(const auto* value=std::get_if<ValueId>(&g.uses[acquire.first_use.value+u].operand))keep(*value);
    }
  }
  if(ports)for(const auto& entry:ports->entries) {
    q.Step();if(entry.original.pending.kind==PendingCompletionKind::kReturn)
      if(const auto* value=std::get_if<SsaValueId>(&entry.original.pending.payload)) {
        q.Require(value->value<g.input.values.size());keep(g.input.values[value->value]);
      }
  }
  for(const auto& use:g.uses){q.Step();if(use.life!=ValueLife::kLive)continue;const auto* v=std::get_if<ValueId>(&use.operand);if(!v)continue;
    if(const auto* o=std::get_if<OpId>(&use.owner);o && !p.operations[o->value] &&
        (!inline_closes || !CanErasePureOp(g.ops[o->value])) &&
        (source.ownership.Forwarding().operations.empty() || !source.ownership.Forwarding().operations[o->value]))keep(*v);
  }
  {
    std::pmr::vector<SsaValueId> payloads(&q.memory);
    if (ports) for (const auto& entry : ports->entries) {
      q.Step();
      if (entry.disposition != CompletionPortDisposition::kAction ||
          entry.original.pending.kind != PendingCompletionKind::kReturn) continue;
      if (const auto* payload = std::get_if<SsaValueId>(&entry.original.pending.payload)) payloads.push_back(*payload);
    }
    std::pmr::vector<std::uint8_t> close_nodes(&q.memory);
    for (const auto& item : source.control.units) {
      q.Step(); const auto* unit = std::get_if<ProtocolCloseUnit>(&item);
      if (!unit) continue;
      const auto* payload = std::get_if<SsaValueId>(&unit->pending.payload);
      if (!payload) continue;
      if (close_nodes.empty()) {
        q.Step(source.input.flow.nodes.size()); close_nodes.resize(source.input.flow.nodes.size());
        for (const auto& region : source.ownership.Summary().regions) for (const auto& member : region.members) {
          q.Step(); q.Require(member.node.value < close_nodes.size()); close_nodes[member.node.value] = 1;
        }
      }
      q.Require(unit->entry.source.value < close_nodes.size());
      const auto& entry = source.input.flow.nodes[unit->entry.source.value];
      q.Require(unit->entry.successor < entry.successor_count);
      if (HasExplicitForOfPayload(unit->pending.kind,
          entry.successors[unit->entry.successor].kind == ExceptionArcKind::kException,
          close_nodes[unit->entry.source.value])) payloads.push_back(*payload);
    }
    if (!payloads.empty()) {
      // Bind each native payload to an original occurrence. The source use
      // survives even when the VM occurrence only transports private state.
      q.Step(2 * g.values.size());
      std::pmr::vector<std::optional<UseId>> first_use(g.values.size(), {}, &q.memory);
      std::pmr::vector<std::uint8_t> selected(g.values.size(), 0, &q.memory);
      for (std::uint32_t i = 0; i < g.uses.size(); ++i) {
        q.Step(); const auto& use = g.uses[i];
        if (use.life != ValueLife::kLive) continue;
        if (const auto* value = std::get_if<ValueId>(&use.operand); value && !first_use[value->value])
          first_use[value->value] = UseId{i};
      }
      q.Retain(payloads.size() * sizeof(ForOfNativeOutput));
      p.outputs.reserve(payloads.size());
      q.Retain((p.outputs.capacity() - payloads.size()) * sizeof(ForOfNativeOutput));
      for (const auto payload : payloads) {
        q.Step(); q.Require(payload.value < g.input.values.size());
        const auto value = g.input.values[payload.value];
        if (selected[value.value]) continue;
        q.Require(first_use[value.value].has_value());
        p.outputs.push_back({value, *first_use[value.value]});
        keep(value);
        selected[value.value] = 1;
      }
    }
  }
  // Backwards ordinary liveness stops at protocol events. These boundaries
  // deliver a value once; they never replay their iterator dependencies.
  std::pmr::vector<std::optional<UseId>> first(g.values.size(),{},&q.memory),next(g.uses.size(),{},&q.memory);
  for(std::uint32_t u=0;u<g.uses.size();++u){q.Step();const auto& use=g.uses[u];if(use.life==ValueLife::kLive)if(const auto* v=std::get_if<ValueId>(&use.owner)){next[u]=first[v->value];first[v->value]=UseId{u};}}
  std::pmr::vector<ValueId> close_moves(&q.memory);
  std::size_t move = 0;
  while (!pending.empty() || move < close_moves.size()) {
    q.Step();
    if (pending.empty()) {
      // A close can own the move while an ordinary phi owns its result.
      // Reuse an already retained, equal SSA value where one exists. Otherwise
      // keep the original source live, including all inputs of a varying phi.
      const auto input = close_moves[move++];
      if (!ordinary[p.identity.canonical[input.value].value]) keep(input);
      continue;
    }
    const auto value = pending.front();
    pending.pop_front();
    const auto& origin = g.values[value.value].origin;
    if (std::holds_alternative<PhiDefinition>(origin)) {
      for (auto use = first[value.value]; use; use = next[use->value]) {
        q.Step();
        if (const auto* input = std::get_if<ValueId>(&g.uses[use->value].operand)) keep(*input);
      }
    } else if (const auto* def = std::get_if<OpResult>(&origin)) {
      const auto& op = g.ops[def->op.value];
      const bool owned = p.identity.operations[def->op.value].has_value();
      if (owned && !CanErasePureOp(op)) continue;
      if (owned && !ports && !std::holds_alternative<ValueCopy>(op.operation)) continue;
      for (std::uint32_t n = 0; n < op.use_count; ++n) {
        q.Step();
        const auto* input = std::get_if<ValueId>(&g.uses[op.first_use.value + n].operand);
        if (!input) continue;
        if (owned && !ports) close_moves.push_back(*input);
        else keep(*input);
      }
    }
  }
  const auto& forwarding=source.ownership.Forwarding();
  if(!forwarding.operations.empty())for(std::uint32_t o=0;o<g.ops.size();++o){q.Step();if(forwarding.operations[o]){if(p.operations[o]){q.Require(p.operations[o]->role==ForOfRole::kClose || p.operations[o]->role==ForOfRole::kTransport);continue;}p.operations[o]=ForOfMember{IteratorProtocolId{0},ForOfRole::kForwarded};}}
  // Closed scalar dependencies of close code can be transported without a
  // source variable. Expand only erasure-safe pure definitions/phis; getters,
  // calls and all ordinary body events are never absorbed by this closure.
  std::pmr::deque<std::pair<ValueId,IteratorProtocolId>> queue(&q.memory);
  const auto private_transport=[&](ValueId v) {
    if(ordinary[v.value] || p.identity.values[v.value]) return false;
    const auto& origin=g.values[v.value].origin;
    if(std::holds_alternative<PhiDefinition>(origin)) return true;
    const auto* def=std::get_if<OpResult>(&origin);
    return def && CanErasePureOp(g.ops[def->op.value]);
  };
  const auto claim=[&](ValueId v,IteratorProtocolId protocol,std::optional<ValueId> phi_neighbor={}) {
    q.Step();if(ordinary[v.value])return;
    const auto& origin=g.values[v.value].origin;
    if(std::holds_alternative<EntryDefinition>(origin))return;
    if(const auto* def=std::get_if<OpResult>(&origin);def && !p.operations[def->op.value]) {
      const auto& op=g.ops[def->op.value];
      if(!CanErasePureOp(op) || (!ports && !(absorb_copies && std::holds_alternative<ValueCopy>(op.operation)) &&
          body_nodes[g.phases[op.block.value].input.value]))return;
    }
    // A phi input joins private storage across an original edge. Sharing a
    // representative does not merge protocol identities or move any effects.
    // Without completion ports, only a proved pure/dead phi relation can share
    // this storage; executable consumers still own their original accesses.
    if(p.values[v.value]){q.Require(p.values[v.value]->protocol==protocol ||
        (p.values[v.value]->role==ForOfRole::kClose &&
         (ports || (phi_neighbor && private_transport(v) && private_transport(*phi_neighbor)))) ||
        p.identity.values[v.value].has_value());return;}
    p.values[v.value]=ForOfMember{protocol,ForOfRole::kClose};queue.push_back({v,protocol});};
  for(std::uint32_t v=0;v<g.values.size();++v){q.Step();if(p.identity.values[v]){q.Require(!ordinary[v]);p.values[v]=p.identity.values[v];}}
  const auto inputs=[&](OpId id,IteratorProtocolId protocol){const auto& o=g.ops[id.value];for(std::uint32_t n=0;n<o.use_count;++n){q.Step();if(const auto* v=std::get_if<ValueId>(&g.uses[o.first_use.value+n].operand))claim(*v,protocol);}};
  for(std::uint32_t o=0;o<g.ops.size();++o){q.Step();if(p.operations[o]){
    if(g.ops[o].result)claim(*g.ops[o].result,p.operations[o]->protocol);
    if(p.operations[o]->role!=ForOfRole::kAcquisition)inputs({o},p.operations[o]->protocol);
  }}
  // A protocol handler may discard its pending exception outright (the
  // optimizer drops the dead catch store); that catch value is still private.
  for(const auto& r:source.ownership.Scan().regions) {
    q.Step();q.Require(r.region.value<source.regions.regions.size());
    if(const auto& b=source.regions.regions[r.region.value].binding)claim(b->value,r.protocol);
  }
  while(!queue.empty()){q.Step();const auto [v,protocol]=queue.front();queue.pop_front();const auto& origin=g.values[v.value].origin;
    // Close state can join after an abrupt copy without being read again.
    // Such a phi is private only when the shared backwards liveness proved
    // no ordinary observation. Claim the correlated phi and ALL its inputs;
    // never leave an edge copy from an internal guard into a source symbol.
    for(auto u=inline_closes?g.values[v.value].first_use:std::nullopt;u;u=g.uses[u->value].next) {
      q.Step();const auto& use=g.uses[u->value];
      if(use.life!=ValueLife::kLive)continue;
      if(const auto* phi=std::get_if<ValueId>(&use.owner))claim(*phi,protocol,v);
      else if(const auto* owner=std::get_if<OpId>(&use.owner);
          owner && !p.operations[owner->value] && CanErasePureOp(g.ops[owner->value]) &&
          (ports || (absorb_copies && std::holds_alternative<ValueCopy>(g.ops[owner->value].operation)))) {
        const auto& op=g.ops[owner->value];
        // No observable root can depend on this value: backwards liveness
        // would have reached it. Account for the complete dead pure closure,
        // including harmless body copies, instead of leaking private VM state.
        q.Require(!op.result || !ordinary[op.result->value]);
        p.operations[owner->value]=ForOfMember{protocol,ForOfRole::kTransport};
        inputs(*owner,protocol);if(op.result)claim(*op.result,protocol);
      }
    }
    if(const auto* def=std::get_if<OpResult>(&origin)){
      const auto& op=g.ops[def->op.value];if(!p.operations[def->op.value]){q.Require(CanErasePureOp(op));p.operations[def->op.value]=ForOfMember{protocol,ForOfRole::kTransport};inputs(def->op,protocol);}
    }else if(std::holds_alternative<PhiDefinition>(origin)){for(auto u=first[v.value];u;u=next[u->value]){q.Step();if(const auto* value=std::get_if<ValueId>(&g.uses[u->value].operand))claim(*value,protocol,v);}}
  }
  for (const auto& route : p.yield_returns) if (route.preparation) {
    q.Step(); const auto result = g.ops[route.preparation->value].result;
    q.Require(result && !ordinary[result->value]);
  }
  for(std::uint32_t u=0;u<g.uses.size();++u){q.Step();const auto& use=g.uses[u];if(use.life!=ValueLife::kLive)continue;const auto* v=std::get_if<ValueId>(&use.operand);
    if(const auto* target=std::get_if<ValueId>(&use.owner);target && p.values[target->value]) {
      const auto member=*p.values[target->value];
      if(v && p.values[v->value])q.Require(p.values[v->value]->protocol==member.protocol ||
          (p.values[v->value]->role==ForOfRole::kClose && member.role==ForOfRole::kClose &&
           (ports || (private_transport(*v) && private_transport(*target)))));
      p.uses[u].protocol=member.protocol;continue;
    }
    if(ports)if(const auto* owner=std::get_if<OpId>(&use.owner);
        owner && p.operations[owner->value] && p.operations[owner->value]->role==ForOfRole::kTransport) {
      // Dead transport consumes no source value, even when its input was
      // produced by an observable call. The call stays an ordinary root.
      p.uses[u].protocol=p.operations[owner->value]->protocol;continue;
    }
    if(!v || !p.values[v->value])continue;const auto member=*p.values[v->value];
    if(const auto* owner=std::get_if<OpId>(&use.owner)) {
      const auto placement = p.operations[owner->value];
      q.Require(placement.has_value());
      const auto& operation = g.ops[owner->value];
      const bool close_copy = placement->role == ForOfRole::kClose || placement->role == ForOfRole::kTransport;
      // The forwarding certificate owns its handler, independently of any
      // iterator. It may relay an erased copy of a private close value when
      // the existing backwards census excludes an ordinary consumer.
      const bool forwarded_copy = ports && placement->role == ForOfRole::kForwarded &&
          operation.result && !ordinary[operation.result->value] &&
          std::holds_alternative<ValueCopy>(operation.operation) && CanErasePureOp(operation) &&
          p.identity.canonical[operation.result->value] == p.identity.canonical[v->value];
      q.Require(placement->protocol == member.protocol || forwarded_copy ||
          (close_copy && ((ports && member.role == ForOfRole::kClose) ||
           (p.identity.values[v->value] && std::holds_alternative<ValueCopy>(operation.operation)))));
    }
    else {const auto target=std::get<ValueId>(use.owner);q.Require(p.values[target.value] &&
        (p.values[target.value]->protocol==member.protocol || (ports && member.role==ForOfRole::kClose && p.values[target.value]->role==ForOfRole::kClose)));}
    p.uses[u].protocol=member.protocol;
  }
}
std::optional<UseId> TransportInput(const ValueProgram& graph,
    const ForOfEvaluationPlan& plan, ValueId value) {
  if (plan.values[value.value] || plan.bindings[value.value] ||
      !graph.values[value.value].domain.IsLanguage()) return {};
  const auto* origin = std::get_if<OpResult>(&graph.values[value.value].origin);
  if (!origin) return {};
  const auto& op = graph.ops[origin->op.value];
  if (op.life != ValueLife::kLive || op.result != value || op.use_count != 1 ||
      !std::holds_alternative<ValueCopy>(op.operation) || !CanErasePureOp(op)) return {};
  const auto& input = graph.uses[op.first_use.value];
  if (input.life != ValueLife::kLive || input.role != OperandRole::kInput ||
      input.purpose != ReadPurpose::kOperand) return {};
  if (const auto* from = std::get_if<ValueId>(&input.operand);
      from && (!graph.values[from->value].domain.IsLanguage() ||
          graph.values[from->value].domain.Join(graph.values[value.value].domain) != graph.values[value.value].domain)) return {};
  return op.first_use;
}
void IndexImplicitClose(const ValueProgram& graph, const ForOfEvaluationInput& source,
    ForOfEvaluationPlan& plan, Quota& quota) {
  const auto& regions = source.ownership.Summary().regions;
  if (regions.empty()) return;
  constexpr std::uint8_t kCloseMember = 1U << kMaxNormalSuccessors;
  std::pmr::vector<std::uint8_t> close(source.input.flow.nodes.size(), 0, &quota.memory);
  quota.Step(close.size());
  for (const auto& region : regions) for (const auto& member : region.members) {
    quota.Step(); quota.Require(member.node.value < close.size()); close[member.node.value] = kCloseMember;
  }
  // A normal edge retained by the source control can store the entry phi
  // before the native close. Only copies without that placement are private
  // to the close. Reuse the raw-node flags to mark the retained successors.
  for (const auto& arc : source.control.arcs) {
    quota.Step();
    if (!arc.edge) continue;
    quota.Require(arc.edge->value < graph.edges.size());
    const auto& edge = graph.edges[arc.edge->value];
    if (edge.kind == FlowEdgeKind::kException) continue;
    quota.Require(edge.source.value < graph.phases.size() && edge.target.value < graph.phases.size() &&
        edge.successor < kMaxNormalSuccessors);
    const auto from = graph.phases[edge.source.value].input;
    const auto to = graph.phases[edge.target.value].input;
    quota.Require(from.value < close.size() && to.value < close.size());
    if (!(close[from.value] & kCloseMember) && (close[to.value] & kCloseMember))
      close[from.value] |= 1U << edge.successor;
  }
  for (std::uint32_t i = 0; i < graph.uses.size(); ++i) {
    quota.Step();
    const auto& use = graph.uses[i];
    const auto* destination = std::get_if<ValueId>(&use.owner);
    if (use.life != ValueLife::kLive || use.role != OperandRole::kPhiInput || !destination) continue;
    const auto* phi = std::get_if<PhiDefinition>(&graph.values[destination->value].origin);
    quota.Require(phi && phi->block.value < graph.phases.size());
    const auto node = graph.phases[phi->block.value].input;
    quota.Require(node.value < close.size());
    if (close[node.value] & kCloseMember) {
      plan.uses[i].implicit_close = true;
      if (const auto* incoming = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr) {
        quota.Require(incoming->value < graph.edges.size());
        const auto& edge = graph.edges[incoming->value];
        if (edge.kind != FlowEdgeKind::kException) {
          quota.Require(edge.target == phi->block && edge.source.value < graph.phases.size() &&
              edge.successor < kMaxNormalSuccessors);
          const auto from = graph.phases[edge.source.value].input;
          quota.Require(from.value < close.size());
          plan.uses[i].implicit_close = !(close[from.value] & (1U << edge.successor));
        }
      }
    }
  }
}
}  // namespace
std::variant<std::uint64_t, ForOfIterationFailure> IndexForOfCopySources(
    const ValueProgram& graph, ForOfEvaluationPlan& plan, SemanticBudget budget) try {
  Quota quota(budget);
  quota.Require(plan.uses.size() == graph.uses.size() && plan.operations.size() == graph.ops.size() &&
      plan.bindings.size() == graph.values.size() && plan.values.size() == graph.values.size());
  struct Resolution {
    std::optional<UseId> source;
    bool checked = false;
  };
  std::pmr::vector<Resolution> resolved(&quota.memory);
  std::pmr::vector<ValueId> path(&quota.memory);
  for (std::uint32_t i = 0; i < graph.uses.size(); ++i) {
    quota.Step();
    const auto& use = graph.uses[i];
    plan.uses[i].transport_source.reset();
    if (use.life != ValueLife::kLive || use.role != OperandRole::kPhiInput || plan.uses[i].protocol) continue;
    const auto* value = std::get_if<ValueId>(&use.operand);
    if (!value) continue;
    auto input = TransportInput(graph, plan, *value);
    if (!input) continue;
    if (resolved.empty()) { quota.Step(graph.values.size()); resolved.resize(graph.values.size()); }
    auto cursor = *value;
    // Evaluation can alias ordinary register moves after an erased event.
    // Expose the same source before parallel scheduling, including cycles.
    // Cache misses too: many phi inputs can share an ordinary copy chain.
    std::optional<UseId> source;
    for (;;) {
      quota.Step();
      if (resolved[cursor.value].checked) { source = resolved[cursor.value].source; break; }
      quota.Require(path.size() < graph.values.size());
      path.push_back(cursor);
      const auto* next = std::get_if<ValueId>(&graph.uses[input->value].operand);
      if (!next) break;
      const auto next_source = TransportInput(graph, plan, *next);
      if (!next_source) break;
      cursor = *next;
      input = next_source;
    }
    // Stop at the input of the earliest erased move. An ordinary snapshot
    // before it may hold a mutable phi or a handler-local exception.
    while (!path.empty()) {
      quota.Step();
      const auto copy = path.back();
      path.pop_back();
      const auto op = std::get<OpResult>(graph.values[copy.value].origin).op;
      if (!source && plan.operations[op.value]) source = graph.ops[op.value].first_use;
      resolved[copy.value] = {source, true};
    }
    if (!source) continue;
    // A private alias can only supply a retained copy through ordinary storage.
    if (const auto* root = std::get_if<ValueId>(&graph.uses[source->value].operand);
        root && plan.values[root->value]) {
      quota.Require(root->value < plan.identity.canonical.size());
      const auto anchor = plan.identity.canonical[root->value];
      quota.Require(anchor.value < plan.values.size() && !plan.values[anchor.value]);
    }
    plan.uses[i].transport_source = source;
  }
  return quota.initial - quota.left;
} catch (const ForOfIterationFailure& failure) {
  return failure;
} catch (const std::bad_alloc&) {
  return ForOfIterationFailure{Error::kResourceLimit};
} catch (const std::length_error&) {
  return ForOfIterationFailure{Error::kResourceLimit};
}
std::variant<ForOfEvaluationPlan,ForOfIterationFailure> BuildForOfEvaluationPlan(
    const ValueProgram& g,const ForOfEvaluationInput& i,SemanticBudget budget) {
  try{
    Quota q(budget);ForOfEvaluationPlan p;p.completion_ports=i.ownership.Summary().completion_ports;
    auto x=IndexForOfIdentities(i.body,g,i.input,i.regions,i.control,i.ownership,i.contract,q.Remaining());
    if(const auto* f=std::get_if<ForOfIdentityFailure>(&x))return ForOfIterationFailure{f->kind==ForOfIdentityError::kResourceLimit?Error::kResourceLimit:f->kind==ForOfIdentityError::kWorkLimit?Error::kWorkLimit:f->kind==ForOfIdentityError::kAcquisitionSemantics?Error::kAcquisitionSemantics:Error::kIdentity,{},f->operation};
    p.identity=std::get<ForOfIdentityIndex>(std::move(x));q.Retain(p.identity.allocated_bytes);q.Step(p.identity.work);
    const ForOfEvaluationProofs proofs(g, i, p.identity);
    auto y=proofs.ProveIterations(q.Remaining());if(const auto* f=std::get_if<ForOfIterationFailure>(&y))return *f;
    p.iteration=std::get<ForOfIterationProof>(std::move(y));q.Retain(p.iteration.allocated_bytes);q.Step(p.iteration.work);
    auto z=proofs.BuildEvents(p.iteration,q.Remaining());if(const auto* f=std::get_if<ForOfIterationFailure>(&z))return *f;
    p.events=std::get<ForOfEvents>(std::move(z));q.Retain(p.events.allocated_bytes);q.Step(p.events.work);
    IndexDelegateReturns(g,i,p,q);
    IndexYieldReturns(g,i,p,q);
    try{Index(g,i,p,q,false);}
    catch(const ForOfIterationFailure& f) {
      if(f.kind!=Error::kCorrespondence || p.completion_ports)throw;
      p.operations.clear();p.values.clear();p.uses.clear();p.outputs.clear();
      Index(g,i,p,q,true);
    }
    q.Array(p.bindings,g.values.size());
    for(const auto& definition:p.iteration.definitions) {
      q.Step();q.Require(definition.value.value<p.bindings.size());
      auto& owner=p.bindings[definition.value.value];
      q.Require(!owner || *owner==definition.protocol);owner=definition.protocol;
    }
    IndexImplicitClose(g,i,p,q);
    const auto copies = IndexForOfCopySources(g, p, q.Remaining());
    if (const auto* failure = std::get_if<ForOfIterationFailure>(&copies)) return *failure;
    q.Step(std::get<std::uint64_t>(copies));
    p.allocated_bytes=p.identity.allocated_bytes+p.iteration.allocated_bytes+p.events.allocated_bytes+(p.operations.capacity()+p.values.capacity())*sizeof(std::optional<ForOfMember>)+p.uses.capacity()*sizeof(ForOfUseDisposition)+p.bindings.capacity()*sizeof(std::optional<IteratorProtocolId>)+p.outputs.capacity()*sizeof(ForOfNativeOutput)+p.yield_returns.capacity()*sizeof(ForOfYieldReturn)+p.delegate_returns.capacity()*sizeof(ForOfDelegateReturn);p.work=q.initial-q.left;return p;
  }catch(const ForOfIterationFailure& f){return f;}catch(const std::bad_alloc&){return ForOfIterationFailure{Error::kResourceLimit};}catch(const std::length_error&){return ForOfIterationFailure{Error::kResourceLimit};}
}
class ForOfEvaluationPublication {
 public:
  static bool Eligible(const ValueProgram& graph, const ForOfEvaluationInput& input) {
    // The retained completion graph keeps the preparation identity alive.
    // No reuse for proposals with caller-supplied (possibly edited) control.
    return input.HasPreparedControl() && input.ownership.Summary().completion_ports &&
        input.contract == input.ownership.Contract() &&
        input.ownership.MatchesPrepared(input.body, graph, input.input, input.regions);
  }
  static bool Matches(const ValueProgram& graph, const ForOfEvaluationInput& input,
      const ForOfEvaluationPlan& plan) {
    if (plan.sealed_ != &plan || plan.graph_ != &graph || plan.control_ != &input.control ||
        plan.ownership_ != &input.ownership ||
        plan.completion_ports != input.ownership.Summary().completion_ports) return false;
    if (input.ownership.CheckedEvaluation().get() != &plan) return Eligible(graph, input);
    return input.HasPreparedControl() && input.contract == input.ownership.Contract() &&
        input.ownership.MatchesCheckedControl(input.body, graph, input.input, input.regions, input.control);
  }
  static std::shared_ptr<const ForOfEvaluationPlan> Publish(const ValueProgram& graph,
      const ForOfEvaluationInput& input, ForOfEvaluationPlan plan, std::size_t bytes, bool checked) {
    analysis::detail::IdfScratch memory(bytes);
    std::size_t shared_bytes = 0;
    auto frozen = std::allocate_shared<ForOfEvaluationPlan>(
        analysis::detail::PrepaidSharedAllocator<ForOfEvaluationPlan>{memory, shared_bytes}, std::move(plan));
    frozen->allocated_bytes += shared_bytes;
    if (checked) {
      frozen->sealed_ = frozen.get();
      frozen->graph_ = &graph;
      frozen->control_ = &input.control;
      frozen->ownership_ = &input.ownership;
    }
    return frozen;
  }
};
std::variant<std::uint64_t,ForOfIterationFailure> VerifyForOfEvaluationPlan(
    const ValueProgram& g,const ForOfEvaluationInput& i,const ForOfEvaluationPlan& p,SemanticBudget budget){
  // During one tree build the complete evaluation check already verified
  // this exact iterator plan. Emission and lifetime validation still check
  // their own placements without solving its original control again.
  if (i.MatchesTreeIteration(g, p) || ForOfEvaluationPublication::Matches(g, i, p)) {
    if (!budget.work) return ForOfIterationFailure{Error::kWorkLimit};
    return std::uint64_t{1};
  }
  auto built=BuildForOfEvaluationPlan(g,i,budget);if(const auto* f=std::get_if<ForOfIterationFailure>(&built))return *f;const auto& e=std::get<ForOfEvaluationPlan>(built);
  const auto cost=e.outputs.size()+e.operations.size()+e.values.size()+e.uses.size()+e.bindings.size()+e.events.events.size()+e.events.commits.size()+e.events.ports.size()+e.identity.loops.size()+e.iteration.definitions.size()+e.iteration.phis.size()+e.iteration.references.size()+e.iteration.iterations.size()+e.identity.operations.size()+e.identity.values.size()+e.identity.uses.size()+e.identity.canonical.size()+e.yield_returns.size()+e.delegate_returns.size()+1;
  if(cost>budget.work-e.work)return ForOfIterationFailure{Error::kWorkLimit};
  if(p.identity.canonical!=e.identity.canonical)return ForOfIterationFailure{Error::kCorrespondence};
  if(p.yield_returns!=e.yield_returns || p.delegate_returns!=e.delegate_returns)return ForOfIterationFailure{Error::kCorrespondence};
  if(p.completion_ports!=e.completion_ports || p.outputs!=e.outputs || p.bindings!=e.bindings || p.operations!=e.operations || p.values!=e.values || p.uses!=e.uses || p.identity.loops!=e.identity.loops || p.identity.operations!=e.identity.operations || p.identity.values!=e.identity.values || p.identity.uses!=e.identity.uses || p.identity.revision!=g.revision || p.identity.cfg_revision!=g.cfg_revision || p.iteration.revision!=g.revision || p.iteration.cfg_revision!=g.cfg_revision || p.iteration.iterations!=e.iteration.iterations || p.iteration.definitions!=e.iteration.definitions || p.iteration.phis!=e.iteration.phis || p.iteration.references!=e.iteration.references || p.events.revision!=g.revision || p.events.cfg_revision!=g.cfg_revision || p.events.events!=e.events.events || p.events.commits!=e.events.commits || p.events.ports!=e.events.ports)return ForOfIterationFailure{Error::kCorrespondence};
  return e.work+cost;
}
EvaluationFailure ForOfEvaluationFailure(const ValueProgram& g,ForOfIterationFailure f,const CompletionPorts* ports){EvaluationFailure e{f.kind==Error::kResourceLimit?EvaluationError::kResourceLimit:f.kind==Error::kWorkLimit?EvaluationError::kWorkLimit:EvaluationError::kProtocolOperand};e.evaluation.for_of=f.kind;if(ports)e.evaluation.protocol_region=ports->activation;if(f.operation)e.evaluation.location=OperationLocation(g,*f.operation);return e;}
bool IsForOfTransport(const ValueProgram& graph, const EvaluationPlan& plan, OpId id) {
  return ForOfOperation(plan, id) && plan.for_of->operations[id.value]->role == ForOfRole::kTransport &&
      CanErasePureOp(graph.ops[id.value]);
}
bool IsForOfProjectedUse(const ValueProgram& graph, const EvaluationPlan& plan, UseId id) {
  if (!plan.for_of) return false;
  const auto& protocol = *plan.for_of;
  if (protocol.completion_ports && protocol.uses[id.value].protocol) return true;
  const auto* owner = std::get_if<OpId>(&graph.uses[id.value].owner);
  if (!owner || !ForOfOperation(plan, *owner)) return false;
  const auto& op = graph.ops[owner->value];
  // With completion ports, ordinary uses of projected copies survive at
  // their retained phi inputs or certified completion payloads. The raw
  // copies themselves never add source reads. Without ports only private
  // copies have that coverage.
  return op.result && (protocol.completion_ports || ForOfValue(plan, *op.result)) &&
      std::holds_alternative<ValueCopy>(op.operation) && CanErasePureOp(op);
}
std::optional<EvaluationFailure> BuildForOfEvaluation(const ValueProgram& graph,
    const ForOfEvaluationInput& input, EvaluationPlan& plan, SemanticBudget& left,
    std::shared_ptr<const ForOfEvaluationPlan>* reuse) {
  const auto* ports = input.ownership.Summary().completion_ports.get();
  if (const auto& prepared = input.ownership.CheckedEvaluation();
      prepared && ForOfEvaluationPublication::Matches(graph, input, *prepared)) {
    if (!left.work) return EvaluationError::kWorkLimit;
    --left.work;
    // This allocation is charged to the PhasedBody that owns the receipt.
    plan.for_of = prepared;
    return {};
  }
  if (reuse && *reuse && ForOfEvaluationPublication::Matches(graph, input, **reuse)) {
    if ((*reuse)->allocated_bytes > left.bytes) return EvaluationError::kResourceLimit;
    plan.for_of = *reuse;
    left.bytes -= plan.for_of->allocated_bytes;
    return {};
  }
  auto built = BuildForOfEvaluationPlan(graph, input, left);
  if (const auto* failure = std::get_if<ForOfIterationFailure>(&built))
    return ForOfEvaluationFailure(graph, *failure, ports);
  auto proof = std::get<ForOfEvaluationPlan>(std::move(built));
  auto work = proof.work;
  const auto available = left.bytes - proof.allocated_bytes;
  const bool prepared = ForOfEvaluationPublication::Eligible(graph, input);
  if (prepared) {
    // Check the original proposal by the same independent reconstruction used
    // for untrusted plans. Both copies are budgeted until the comparison ends.
    const auto verified = VerifyForOfEvaluationPlan(graph, input, proof, {available, left.work - work});
    if (const auto* failure = std::get_if<ForOfIterationFailure>(&verified))
      return ForOfEvaluationFailure(graph, *failure, ports);
    work += std::get<std::uint64_t>(verified);
  }
  plan.for_of = ForOfEvaluationPublication::Publish(graph, input, std::move(proof), available, prepared);
  left.bytes -= plan.for_of->allocated_bytes;
  left.work -= work;
  if (prepared && reuse) *reuse = plan.for_of;
  return {};
}
std::variant<std::uint64_t,EvaluationFailure> VerifyForOfEvaluation(const ValueProgram& g,const ForOfEvaluationInput* i,const EvaluationPlan& p,SemanticBudget budget){
  if (bool(i) != bool(p.for_of)) {
    EvaluationEvidence evidence;
    evidence.obligation = EvaluationObligation::kProtocolContext;
    evidence.protocol_context = i ? ProtocolContextCheck::kMissingPlan : ProtocolContextCheck::kMissingInput;
    // The mismatch owns the protocol acquisition, not an invented operand use.
    // Map its real origin even when a caller omitted the immutable proof input.
    for (std::uint32_t op = 0; op < g.ops.size(); ++op) {
      if (op >= budget.work) return EvaluationError::kWorkLimit;
      if (g.ops[op].life == ValueLife::kLive &&
          IsSyncIteratorAcquire(g.ops[op].operation)) {
        evidence.location = OperationLocation(g, OpId{op});
        evidence.value = g.ops[op].result;
        break;
      }
    }
    return EvaluationFailure{EvaluationError::kOwnership, evidence};
  }if(!i)return std::uint64_t{0};auto checked=VerifyForOfEvaluationPlan(g,*i,*p.for_of,budget);if(const auto* f=std::get_if<ForOfIterationFailure>(&checked))return ForOfEvaluationFailure(g,*f);return std::get<std::uint64_t>(checked);
}
}
