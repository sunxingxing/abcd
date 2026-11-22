#include "for_of_emission.h"
#include "assignment_values.h"
#include "completion_ports.h"
#include "iterator_continuation.h"
#include "edge_copy_index.h"
#include "method_timing.h"
#include "../analysis/idf_scratch.h"
#include "../analysis/value_phi.h"
#include <stdexcept>
namespace abcd::source {
namespace {
using namespace analysis;
using Error=ForOfIterationError;
struct Quota {
  detail::IdfScratch memory;std::uint64_t initial,left;
  ForOfIterationFailure witness{Error::kCorrespondence};
  explicit Quota(SemanticBudget b):memory(b.bytes),initial(b.work),left(b.work){}
  [[noreturn]] void Fail(Error e){witness.kind=e;throw witness;}
  void Step(std::uint64_t n=1){MethodTiming::Poll();if(n>left)Fail(Error::kWorkLimit);left-=n;}
  template<class T>void Require(const T& v,Error e=Error::kCorrespondence){if(!v)Fail(e);}
  SemanticBudget Remaining()const{return {memory.Available(),left};}
  template<class T>void Array(std::vector<T>& v,std::size_t n){Require(n<=UINT32_MAX && n<=memory.Available()/sizeof(T),Error::kResourceLimit);Step(n);memory.Retain(n*sizeof(T));v.resize(n);memory.Retain((v.capacity()-n)*sizeof(T));}
};
void IndexPrivateThrowRoutes(const ValueProgram& graph,
    std::span<const std::optional<WorkBlockId>> raw_blocks, ForOfEmissionView& view, Quota& quota) {
  if (view.completion_ports) return;
  const auto handler = [&](const PendingCompletion& pending) -> std::optional<WorkBlockId> {
    const auto* node = std::get_if<ExceptionNodeId>(&pending.target);
    if (!node) return {};
    quota.Require(node->value < raw_blocks.size() && raw_blocks[node->value]);
    return raw_blocks[node->value];
  };
  bool relay = false;
  for (const auto& port : view.ports) {
    quota.Step();
    if (port.outcome.pending.kind != PendingCompletionKind::kThrow) continue;
    const auto target = handler(port.outcome.pending);
    if (target && view.close_blocks[target->value]) { relay = true; break; }
  }
  if (!relay) return;

  // The local close relation is already verified. Keep its exact edge and
  // every possible outcome while resolving adjacent private throw handlers.
  // In particular, sharing an iterator identity alone supplies no terminal
  // handler or proof that the second region's observable events are skipped.
  struct Entry {
    std::uint32_t unresolved = 0;
    std::optional<std::uint32_t> predecessors;
    std::optional<ForOfThrowRoute> terminal;
  };
  struct Predecessor { ControlId unit; std::optional<std::uint32_t> next; };
  std::pmr::vector<Entry> entries(view.closes.size(), {}, &quota.memory);
  std::pmr::vector<Predecessor> predecessors(view.ports.size(), {}, &quota.memory);
  std::pmr::vector<std::optional<ControlId>> by_edge(graph.edges.size(), {}, &quota.memory);
  std::pmr::vector<ControlId> ready(&quota.memory);
  quota.Array(view.throw_routes, view.ports.size());
  for (std::uint32_t i = 0; i < view.closes.size(); ++i) {
    quota.Step();
    if (!view.closes[i] || view.closes[i]->pending.kind != PendingCompletionKind::kThrow) continue;
    const auto edge = view.closes[i]->edge;
    quota.Require(!by_edge[edge.value]);
    by_edge[edge.value] = ControlId{i};
  }
  const auto join = [&](ControlId unit, const ForOfThrowRoute& route) {
    if (view.closes[unit.value]->pending.kind != PendingCompletionKind::kThrow) return;
    auto& target = entries[unit.value].terminal;
    quota.Require(!target || target->handler == route.handler);
    target = ForOfThrowRoute{{}, route.handler};
  };
  for (std::uint32_t i = 0; i < view.ports.size(); ++i) {
    quota.Step();
    const auto& port = view.ports[i];
    if (port.outcome.pending.kind != PendingCompletionKind::kThrow) continue;
    const ControlId unit{port.unit.value};
    const auto target = handler(port.outcome.pending);
    if (!target || !view.close_blocks[target->value]) {
      view.throw_routes[i] = ForOfThrowRoute{{}, target};
      join(unit, *view.throw_routes[i]);
      continue;
    }
    const auto* cut = std::get_if<CompletionEdge>(&port.outcome.exit);
    quota.Require(cut && cut->source.value < raw_blocks.size() && raw_blocks[cut->source.value]);
    const auto& block = graph.blocks[raw_blocks[cut->source.value]->value];
    std::optional<ControlId> next;
    for (std::uint32_t j = 0; j < block.edge_count; ++j) {
      quota.Step();
      const auto edge = block.first_edge.value + j;
      const auto& original = graph.edges[edge];
      if (original.successor == cut->successor && original.kind == FlowEdgeKind::kException &&
          original.target == *target) next = by_edge[edge];
    }
    quota.Require(next && view.closes[next->value]->entry == *cut &&
        view.closes[next->value]->protocol == port.protocol);
    auto& child = entries[next->value];
    predecessors[i] = {unit, child.predecessors};
    child.predecessors = i;
    view.throw_routes[i] = ForOfThrowRoute{next, {}};
    ++entries[unit.value].unresolved;
  }
  for (std::uint32_t i = 0; i < entries.size(); ++i) {
    quota.Step();
    const auto& entry = entries[i];
    if (!entry.unresolved && entry.predecessors) ready.push_back(ControlId{i});
  }
  while (!ready.empty()) {
    quota.Step();
    const auto unit = ready.back();
    ready.pop_back();
    const auto& entry = entries[unit.value];
    quota.Require(entry.terminal);
    for (auto port = entry.predecessors; port; port = predecessors[*port].next) {
      quota.Step();
      const auto owner = predecessors[*port].unit;
      auto& route = *view.throw_routes[*port];
      route.handler = entry.terminal->handler;
      join(owner, route);
      auto& previous = entries[owner.value];
      if (!--previous.unresolved && previous.predecessors) ready.push_back(owner);
    }
  }
  for (const auto& entry : entries) { quota.Step(); quota.Require(!entry.unresolved); }
}
void IndexExitCopies(const ValueProgram& graph, const ForOfEvaluationInput& source,
    const EvaluationPlan& evaluation, std::span<const std::optional<WorkBlockId>> raw_blocks,
    ForOfEmissionView& view, Quota& quota) {
  if (!evaluation.phis) return;
  const auto& phis = *evaluation.phis;
  const auto normal_boundary = [&](EdgeId id) {
    const auto& edge = graph.edges[id.value];
    return (edge.kind == FlowEdgeKind::kTaken || edge.kind == FlowEdgeKind::kFallthrough) &&
        view.close_blocks[edge.source.value] &&
        !view.close_blocks[edge.target.value];
  };
  const auto staged_throw = [&](std::size_t bundle, EdgeId id) {
    const auto& edge = graph.edges[id.value];
    if (!evaluation.exceptions || edge.kind != FlowEdgeKind::kException ||
        !view.close_blocks[edge.source.value]) return false;
    // This pass projects individual edge stages. A shared prefix or an
    // earlier result save owns a separate coverage relation.
    if (!evaluation.exception_emission.bundles.empty() &&
        evaluation.exception_emission.bundles[bundle]) return false;
    const auto& copies = phis.bundles[bundle];
    bool local_stage = false;
    for (std::size_t i = copies.first; i < std::size_t(copies.first) + copies.count; ++i) {
      quota.Step();
      const auto slot = evaluation.exceptions->staging[i];
      if (!slot) continue;
      if (evaluation.result_saved &&
          evaluation.result_saved->stages.slots[slot->value] == ExceptionResultStageStatus::kProven)
        return false;
      local_stage = true;
    }
    return local_stage;
  };
  bool has_copies = false;
  bool has_throw_copies = false;
  for (std::size_t i = 0; i < phis.bundles.size(); ++i) {
    quota.Step();
    const auto& bundle = phis.bundles[i];
    const auto* edge = std::get_if<EdgeId>(&bundle.incoming);
    if (!edge) continue;
    if (!has_copies) has_copies = !bundle.schedule.steps.empty() && normal_boundary(*edge);
    if (!has_throw_copies) has_throw_copies = staged_throw(i, *edge);
    if (has_copies && has_throw_copies) break;
  }
  if (!has_copies && !has_throw_copies) return;
  auto& result = view.exit_copies;
  const auto& control = source.control;
  if (has_copies) quota.Array(result.edges, graph.edges.size());
  std::pmr::vector<const PhiBundle*> bundles(graph.edges.size(), nullptr, &quota.memory);
  for (const auto& bundle : phis.bundles) {
    quota.Step();
    if (const auto* edge = std::get_if<EdgeId>(&bundle.incoming)) bundles[edge->value] = &bundle;
  }
  const auto original_edge = [&](CompletionEdge edge) -> std::optional<EdgeId> {
    quota.Step();
    if (edge.source.value >= raw_blocks.size() || !raw_blocks[edge.source.value]) return {};
    const auto& block = graph.blocks[raw_blocks[edge.source.value]->value];
    for (std::uint32_t i = 0; i < block.edge_count; ++i) {
      quota.Step();
      const EdgeId id{block.first_edge.value + i};
      if (graph.edges[id.value].successor == edge.successor) return id;
    }
    return {};
  };

  // A syntactic boundary edge can be absent from the complete close
  // relation. Check every region which mentions the edge before omitting it.
  enum class RawExit : std::uint8_t { kUnproved, kCovered, kPossible };
  std::pmr::vector<RawExit> raw(graph.edges.size(), RawExit::kUnproved, &quota.memory);
  const auto mark_possible = [&](const CloseOutcomeLeaving& outcome) {
    if (const auto* exit = std::get_if<CompletionEdge>(&outcome.exit))
      if (const auto id = original_edge(*exit)) raw[id->value] = RawExit::kPossible;
  };
  for (const auto& region : source.ownership.Summary().regions) {
    quota.Step();
    const auto* proof = region.boundary ? &*region.boundary : nullptr;
    const bool complete = proof && proof->entry_coverage == CloseProofState::kVerified &&
        proof->port_coverage == CloseProofState::kVerified;
    for (const auto& edge : region.edges) if (const auto id = original_edge(edge)) {
      if (graph.edges[id->value].kind == FlowEdgeKind::kException) continue;
      if (!complete) raw[id->value] = RawExit::kPossible;
      else if (raw[id->value] == RawExit::kUnproved) raw[id->value] = RawExit::kCovered;
    }
    // An exception inside a close can enter another close's handler. A
    // boundary test alone misses it. Use every region's proof of the actual
    // Before event, and retain any edge with a possible original outcome.
    if (has_throw_copies) for (const auto& member : region.members) {
      quota.Step();
      if (!raw_blocks[member.node.value]) continue;
      const auto& block = graph.blocks[raw_blocks[member.node.value]->value];
      for (std::uint32_t i = 0; i < block.edge_count; ++i) {
        quota.Step(); const auto edge = block.first_edge.value + i;
        if (graph.edges[edge].kind != FlowEdgeKind::kException || raw[edge] == RawExit::kPossible) continue;
        const bool excluded = complete && (member.role == CloseMemberRole::kComparison ||
            member.role == CloseMemberRole::kInfeasible);
        raw[edge] = excluded ? RawExit::kCovered : RawExit::kPossible;
      }
    }
    if (proof) for (const auto& port : proof->ports) { quota.Step(); mark_possible(port); }
    if (region.outcomes)
      for (const auto& port : region.outcomes->leaving) { quota.Step(); mark_possible(port); }
  }
  for (const auto& port : view.ports) { quota.Step(); mark_possible(port.outcome); }
  if (view.completion_ports) {
    for (const auto& port : view.completion_ports->exits) {
      quota.Step(); mark_possible(port.original);
    }
    for (const auto& port : view.completion_ports->resumes) {
      quota.Step();
      if (const auto id = original_edge(port.original)) raw[id->value] = RawExit::kPossible;
    }
  }
  for (std::size_t e = 0; e < bundles.size(); ++e) {
    quota.Step();
    if (!bundles[e] || raw[e] != RawExit::kCovered) continue;
    const EdgeId id{static_cast<std::uint32_t>(e)};
    if ((!bundles[e]->schedule.steps.empty() && normal_boundary(id)) ||
        staged_throw(static_cast<std::size_t>(bundles[e] - phis.bundles.data()), id)) {
      if (result.edges.empty()) quota.Array(result.edges, graph.edges.size());
      result.edges[e] = ForOfCopyPlacement::kUnreachable;
    }
  }
  if (!has_copies) return;
  quota.Array(result.offsets, view.loops.size() + 1);
  quota.Array(result.transfers, control.skeleton.nodes.size());

  std::optional<ValueIdentities> identities;
  const auto canonical = [&](ValueOperand operand) -> ValueOperand {
    operand = ResolveEvaluationOperand(evaluation, operand);
    const auto* value = std::get_if<ValueId>(&operand);
    return value ? ValueOperand{identities->canonical[value->value]} : operand;
  };
  struct CopyRange { std::size_t first, count; };
  std::pmr::vector<std::optional<CopyRange>> programs(&quota.memory);
  std::pmr::vector<ParallelCopy> copies(&quota.memory);
  const auto normalize = [&](EdgeId id) -> std::optional<CopyRange> {
    auto& program = programs[id.value];
    if (program) return program;
    const auto& bundle = *bundles[id.value];
    if (bundle.expression_input && AssignmentProducer(evaluation, *bundle.expression_input))
      return std::nullopt;
    const auto first = copies.size();
    for (std::size_t i = bundle.first; i < std::size_t(bundle.first) + bundle.count; ++i) {
      quota.Step();
      if (phis.projection[i] != PhiCopyUse::kRetained) continue;
      auto copy = phis.copies[i];
      copy.source = canonical(copy.source);
      if (!SameCopyValue(copy.source, ValueOperand{copy.destination})) copies.push_back(copy);
    }
    std::sort(copies.begin() + first, copies.end(), [&](const auto& a, const auto& b) {
      quota.Step();
      return a.destination < b.destination;
    });
    program = CopyRange{first, copies.size() - first};
    return program;
  };
  const auto equivalent = [&](EdgeId a, EdgeId b) {
    if (a == b) return true;
    const auto* x = bundles[a.value];
    const auto* y = bundles[b.value];
    if (!x || !y || x->schedule.steps.empty() || y->schedule.steps.empty() ||
        graph.edges[a.value].target != graph.edges[b.value].target)
      return false;
    if (!identities) {
      auto indexed = AnalyzeValueIdentities(graph, quota.Remaining());
      if (const auto* failure = std::get_if<ValueSimplifyError>(&indexed))
        quota.Fail(*failure == ValueSimplifyError::kWorkLimit ? Error::kWorkLimit :
            *failure == ValueSimplifyError::kResourceLimit ? Error::kResourceLimit : Error::kCorrespondence);
      identities = std::get<ValueIdentities>(std::move(indexed));
      quota.memory.Retain(identities->allocated_bytes);
      quota.Step(identities->work);
      quota.Step(graph.edges.size());
      programs.resize(graph.edges.size());
    }
    const auto first = normalize(a), second = normalize(b);
    if (!first || !second || first->count != second->count) return false;
    quota.Step(first->count);
    return std::equal(copies.begin() + first->first, copies.begin() + first->first + first->count,
        copies.begin() + second->first, [](const auto& p, const auto& q) {
      return p.destination == q.destination && SameCopyValue(p.source, q.source);
    });
  };

  // Resolve the projected break, including administrative try-exit ports.
  // Cache suffixes so many entries can share an arbitrarily long corridor.
  struct BreakTarget { std::optional<ControlId> transfer; bool resolved = false; };
  std::pmr::vector<BreakTarget> targets(control.skeleton.nodes.size(), {}, &quota.memory);
  std::pmr::vector<ControlId> path(&quota.memory);
  const auto break_transfer = [&](ControlId close, const ForOfEmissionClose& entry) {
    if (view.single_pass && view.single_pass->scopes[entry.protocol.value]) {
      const auto& scope = *view.single_pass->scopes[entry.protocol.value];
      if (const auto* target = std::get_if<ExceptionNodeId>(&entry.pending.target);
          target && (*target == scope.exit || *target == scope.continuation))
        return std::optional{close};
    }
    path.clear();
    auto cursor = control.skeleton.nodes[close.value].next;
    std::optional<ControlId> transfer;
    while (cursor) {
      quota.Step();
      auto& cached = targets[cursor->value];
      if (cached.resolved) { transfer = cached.transfer; break; }
      cached.resolved = true;
      const auto& node = control.skeleton.nodes[cursor->value];
      if (const auto* jump = std::get_if<LoopTransfer>(&node.synthetic)) {
        if (jump->kind == LoopTransferKind::kBreak) cached.transfer = transfer = cursor;
        break;
      }
      if (cursor->value >= control.units.size() ||
          !std::holds_alternative<TryExitUnit>(control.units[cursor->value])) break;
      path.push_back(*cursor);
      cursor = node.next;
    }
    for (const auto id : path) { quota.Step(); targets[id.value].transfer = transfer; }
    if (transfer) {
      const auto& jump = std::get<LoopTransfer>(control.skeleton.nodes[transfer->value].synthetic);
      if (view.wrappers[jump.loop.value] != entry.protocol.value) return std::optional<ControlId>{};
    }
    return transfer;
  };
  struct Route { std::uint32_t protocol; ForOfBreakCopies copies; };
  std::pmr::vector<Route> routes(&quota.memory);
  std::pmr::vector<EdgeId> outcomes(&quota.memory);
  std::pmr::vector<std::uint8_t> empty_breaks(result.transfers.size(), 0, &quota.memory);
  std::pmr::vector<std::optional<EdgeId>> represented(graph.edges.size(), {}, &quota.memory);
  for (std::uint32_t c = 0; c < view.closes.size(); ++c) {
    quota.Step();
    const auto& close = view.closes[c];
    if (!close || close->pending.kind != PendingCompletionKind::kBreak) continue;
    outcomes.clear();
    std::optional<EdgeId> representative;
    bool modeled = true;
    for (std::uint32_t p = 0; p < close->port_count; ++p) {
      quota.Step();
      const auto& port = view.ports[close->first_port + p].outcome;
      if (port.pending != close->pending) continue;
      const auto* exit = std::get_if<CompletionEdge>(&port.exit);
      const auto id = exit ? original_edge(*exit) : std::nullopt;
      if (!id || !normal_boundary(*id) || (port.outcome.kind != CloseOutcomeKind::kMissingOrNullish &&
          port.outcome.kind != CloseOutcomeKind::kSuccessObject)) { modeled = false; continue; }
      outcomes.push_back(*id);
      if (bundles[id->value] && !bundles[id->value]->schedule.steps.empty() &&
          (!representative || *id < *representative)) representative = id;
    }
    const auto transfer = break_transfer(ControlId{c}, *close);
    if (!representative) {
      if (transfer) {
        quota.Require(!result.transfers[transfer->value]);
        empty_breaks[transfer->value] = 1;
      }
      continue;
    }
    quota.Require(modeled && transfer && !empty_breaks[transfer->value]);
    auto& index = result.transfers[transfer->value];
    if (index) representative = routes[*index].copies.edge;
    const auto input = bundles[representative->value]->expression_input;
    quota.Require(!input || !AssignmentProducer(evaluation, *input));
    for (const auto edge : outcomes) {
      quota.Step();
      auto& previous = represented[edge.value];
      if (previous) {
        quota.Require(previous == representative);
        continue;
      }
      quota.Require(equivalent(*representative, edge));
      previous = representative;
      auto& placement = result.edges[edge.value];
      const auto expected = edge == *representative ? ForOfCopyPlacement::kAfterClose :
          ForOfCopyPlacement::kEquivalentExit;
      quota.Require(placement == ForOfCopyPlacement::kOriginal || placement == expected);
      placement = expected;
    }
    if (index) continue;
    index = static_cast<std::uint32_t>(routes.size());
    routes.push_back({close->protocol.value, {*transfer, *representative}});
    ++result.offsets[close->protocol.value + 1];
  }
  quota.Array(result.routes, routes.size());
  for (std::size_t i = 1; i < result.offsets.size(); ++i) {
    quota.Step(); result.offsets[i] += result.offsets[i - 1];
  }
  std::pmr::vector<std::uint32_t> next(result.offsets.begin(), result.offsets.end(), &quota.memory);
  std::pmr::vector<std::uint32_t> ordered(routes.size(), 0, &quota.memory);
  for (std::uint32_t r = 0; r < routes.size(); ++r) {
    quota.Step();
    const auto& route = routes[r];
    const auto index = next[route.protocol]++;
    result.routes[index] = route.copies;
    ordered[r] = index;
  }
  for (auto& index : result.transfers) { quota.Step(); if (index) index = ordered[*index]; }
}
ForOfEmissionView Build(const ValueProgram& g,const ForOfEvaluationInput& source,
    const ForOfEvaluationPlan& plan,Quota& q,const EvaluationPlan* evaluation) {
  // Re-derive all protocol identity, original edges, close priority and ownership
  // before interpreting the immutable ControlPlan. No builder flag is a proof.
  q.memory.Observe(q.memory.Available());
  const auto checked=VerifyForOfEvaluationPlan(g,source,plan,q.Remaining());
  if(const auto* f=std::get_if<ForOfIterationFailure>(&checked))throw *f;
  q.Step(std::get<std::uint64_t>(checked));
  const auto& control=source.control;ForOfEmissionView out;
  out.completion_ports=source.ownership.Summary().completion_ports;
  out.continuations=source.control.continuations;
  out.single_pass=source.control.single_pass;
  if (out.continuations) q.Require(CheckIteratorContinuationInputs(ContinuationInput(g),
      *out.continuations,[&](std::uint64_t n){q.Step(n);}));
  const auto copy=[&](auto& to,const auto& from){q.Array(to,from.size());std::copy(from.begin(),from.end(),to.begin());};
  const auto& f=source.ownership.Forwarding();copy(out.forwarding.regions,f.regions);copy(out.forwarding.blocks,f.blocks);copy(out.forwarding.operations,f.operations);copy(out.forwarding.exits,f.exits);
  q.Array(out.loops,plan.identity.loops.size());q.Array(out.wrappers,control.skeleton.loops.size());
  q.Array(out.closes,control.units.size());q.Array(out.ports,plan.events.ports.size());q.Array(out.close_blocks,g.blocks.size());
  std::pmr::vector<std::optional<WorkBlockId>> raw_blocks(source.input.flow.nodes.size(),{},&q.memory);
  for(std::uint32_t b=0;b<g.phases.size();++b){q.Step();const auto r=g.phases[b].input;q.Require(r.value<raw_blocks.size() && !raw_blocks[r.value]);raw_blocks[r.value]=WorkBlockId{b};}
  std::pmr::vector<std::optional<ControlId>> nodes(g.blocks.size(),{},&q.memory);
  std::pmr::vector<std::optional<ControlId>> raw(source.input.flow.nodes.size(),{},&q.memory);
  std::pmr::vector<std::optional<LoopId>> headers(control.units.size(),{},&q.memory);
  std::pmr::vector<std::uint8_t> close_raw(source.input.flow.nodes.size(),0,&q.memory);
  for(const auto& r:source.ownership.Summary().regions)for(const auto& member:r.members){q.Step();q.Require(member.node.value<close_raw.size());close_raw[member.node.value]=1;}
  for(std::uint32_t b=0;b<g.phases.size();++b){q.Step();q.Require(g.phases[b].input.value<close_raw.size());out.close_blocks[b]=close_raw[g.phases[b].input.value];}
  for(std::uint32_t n=0;n<control.units.size();++n){q.Step();if(const auto* p=std::get_if<PhaseControlUnit>(&control.units[n])){q.Require(p->block.value<nodes.size() && !nodes[p->block.value]);nodes[p->block.value]=ControlId{n};const auto r=g.phases[p->block.value].input;q.Require(r.value<raw.size() && !raw[r.value]);raw[r.value]=ControlId{n};}}
  for(std::uint32_t l=0;l<control.skeleton.loops.size();++l){q.Step();const auto h=control.skeleton.loops[l].header.value;q.Require(h<headers.size() && !headers[h]);headers[h]=LoopId{l};}
  std::pmr::vector<std::optional<WorkBlockId>> commits(g.ops.size(),{},&q.memory);
  for(const auto& e:plan.events.events){q.Step();q.Require(e.operation.value<commits.size() && !commits[e.operation.value]);commits[e.operation.value]=e.commit;}
  std::pmr::vector<std::uint8_t> breaks(out.single_pass?out.loops.size():0,0,&q.memory);
  if(out.single_pass)for(const auto& cut:out.single_pass->cuts){q.Step();const auto& single=out.single_pass->scopes[cut.protocol.value];if(single && cut.pending.kind==PendingCompletionKind::kBreak)if(const auto* target=std::get_if<ExceptionNodeId>(&cut.pending.target);target && (*target==single->exit||*target==single->continuation))breaks[cut.protocol.value]=1;}
  for(std::uint32_t i=0;i<out.loops.size();++i) {
    const auto& loop=plan.identity.loops[i];q.witness={Error::kCorrespondence,loop.protocol,loop.acquisition};
    q.Require(loop.protocol.value==i && nodes[g.ops[loop.advance.value].block.value]);
    std::optional<ControlId> header;
    if(loop.header){q.Step();q.Require(loop.header->value<raw.size());header=raw[loop.header->value];}
    const auto* single=out.single_pass && out.single_pass->scopes[i] ? &*out.single_pass->scopes[i] : nullptr;
    std::optional<LoopId> id;
    if(single) {q.Require(nodes[g.ops[loop.advance.value].block.value],Error::kAdvance);header=*nodes[g.ops[loop.advance.value].block.value];}
    else {
      if(!header || !headers[header->value]) {
        if(!loop.header)q.witness.scope=ForOfScopeWitness{ForOfScopeWitnessKind::kMissingNaturalLoop,Error::kAdvance,loop.protocol,loop.acquisition,loop.advance,{}};q.Fail(Error::kAdvance);
      }
      id=*headers[header->value];q.Require(!out.wrappers[id->value]);out.wrappers[id->value]=i;
    }
    q.Require(commits[loop.decision.value] && nodes[commits[loop.decision.value]->value],Error::kDone);
    const auto decision=*nodes[commits[loop.decision.value]->value];const auto& node=control.skeleton.nodes[decision.value];
    q.Require(node.arms && !node.decision,Error::kDone);
    std::optional<EdgeId> success,exhausted;
    const auto& block=g.blocks[commits[loop.decision.value]->value];
    for(std::uint32_t e=0;e<block.edge_count;++e){q.Step();const EdgeId edge{block.first_edge.value+e};const auto& original=g.edges[edge.value];
      if(original.successor==loop.exhausted.successor){q.Require(!exhausted);exhausted=edge;}
      else if(g.phases[original.target.value].input==loop.success){q.Require(!success);success=edge;}}
    q.Require(success && exhausted,Error::kDone);
    const auto arm=g.edges[success->value].kind==FlowEdgeKind::kTaken?node.arms->taken:node.arms->fallthrough;
    q.Require(arm || node.next,Error::kEntry);
    const auto& acquire=g.ops[loop.acquisition.value];q.Require(acquire.use_count==1);
    out.loops[i]={loop.protocol,id,*header,decision,arm?*arm:*node.next,*success,*exhausted,acquire.first_use,loop.key};
    out.loops[i].scope=single?ForOfScope{*single}:ForOfScope{NaturalLoopScope{*id}};
    if(single)out.loops[i].exhaustion_only=!breaks[i];
  }
  if(out.single_pass) {
    q.Require(out.single_pass->parents.size()==out.loops.size());
    for(auto& loop:out.loops){q.Step();loop.enclosing=out.single_pass->parents[loop.protocol.value];}
  } else if(out.completion_ports || out.continuations) {
    std::pmr::vector<std::uint8_t> ready(control.skeleton.loops.size(),0,&q.memory);
    std::pmr::vector<std::optional<IteratorProtocolId>> nearest(control.skeleton.loops.size(),{},&q.memory);
    std::pmr::vector<LoopId> path(&q.memory);
    for(std::uint32_t l=0;l<nearest.size();++l) {
      if(ready[l])continue;std::optional<LoopId> current=LoopId{l};path.clear();
      while(current) {
        q.Step();q.Require(current->value<nearest.size());if(ready[current->value])break;
        q.Require(path.size()<nearest.size());
        path.push_back(*current);current=control.skeleton.loops[current->value].parent;
      }
      auto parent=current?nearest[current->value]:std::nullopt;
      for(auto p=path.size();p!=0;--p) {
        q.Step();const auto id=path[p-1].value;
        if(out.wrappers[id])parent=IteratorProtocolId{*out.wrappers[id]};
        nearest[id]=parent;ready[id]=1;
      }
    }
    for(auto& loop:out.loops) {
      q.Step();const auto parent=control.skeleton.loops[loop.loop->value].parent;
      loop.enclosing=parent?nearest[parent->value]:std::nullopt;
    }
  }
  for(const auto& node:control.skeleton.nodes) {
    q.Step();const auto* transfer=std::get_if<LoopTransfer>(&node.synthetic);
    if(!transfer || transfer->kind!=LoopTransferKind::kBreak || !out.wrappers[transfer->loop.value])continue;
    const auto i=*out.wrappers[transfer->loop.value];const auto* edge=std::get_if<EdgeId>(&transfer->source);
    if(!edge || edge->value>=control.arcs.size() || control.arcs[edge->value].edge!=out.loops[i].exhausted)out.loops[i].exhaustion_only=false;
  }
  // A single indexed port census, not a scan of the full table per entry.
  std::uint32_t count=0;
  for(std::uint32_t n=0;n<control.units.size();++n) {
    q.Step();const auto* unit=std::get_if<ProtocolCloseUnit>(&control.units[n]);if(!unit)continue;
    q.Require(unit->protocol.value<out.loops.size());
    const auto first=count;
    for(std::uint32_t p=0;p<unit->port_count;++p){q.Step();q.Require(count<out.ports.size());const auto& port=plan.events.ports[count];q.Require(port.unit==ControlNodeId{n} && port.protocol==unit->protocol && port.entry==unit->entry && port.pending==unit->pending);out.ports[count++]=port;}
    q.Require(count>first);
    q.Require(unit->entry.source.value<raw_blocks.size() && raw_blocks[unit->entry.source.value]);
    const auto& block=g.blocks[raw_blocks[unit->entry.source.value]->value];std::optional<EdgeId> edge;
    for(std::uint32_t e=0;e<block.edge_count;++e){q.Step();const EdgeId id{block.first_edge.value+e};if(g.edges[id.value].successor==unit->entry.successor){q.Require(!edge);edge=id;}}
    q.Require(edge);std::optional<ForOfExitPayload> payload;
    if(const auto* v=std::get_if<SsaValueId>(&unit->pending.payload)){q.Require(v->value<g.input.values.size());payload=g.input.values[v->value];}
    else if(unit->pending.kind==PendingCompletionKind::kReturn && std::holds_alternative<std::monostate>(unit->pending.payload))payload=ForOfUndefined{};
    out.closes[n]=ForOfEmissionClose{unit->protocol,unit->entry,unit->pending,first,count-first,*edge,payload};
  }
  q.Require(count==out.ports.size());
  IndexPrivateThrowRoutes(g, raw_blocks, out, q);
  if (evaluation) IndexExitCopies(g, source, *evaluation, raw_blocks, out, q);
  out.allocated_bytes=out.loops.capacity()*sizeof(ForOfEmissionLoop)+out.wrappers.capacity()*sizeof(out.wrappers[0])+out.closes.capacity()*sizeof(out.closes[0])+out.ports.capacity()*sizeof(ForOfClosePort)+out.close_blocks.capacity()+out.forwarding.regions.capacity()*sizeof(out.forwarding.regions[0])+(out.forwarding.blocks.capacity()+out.forwarding.operations.capacity()+out.forwarding.exits.capacity())*sizeof(std::optional<TryId>);
  out.allocated_bytes += out.throw_routes.capacity() * sizeof(out.throw_routes[0]) +
      out.exit_copies.offsets.capacity() * sizeof(std::uint32_t) +
      out.exit_copies.routes.capacity() * sizeof(ForOfBreakCopies) +
      out.exit_copies.transfers.capacity() * sizeof(out.exit_copies.transfers[0]) +
      out.exit_copies.edges.capacity() * sizeof(ForOfCopyPlacement);
  out.peak_bytes=q.memory.Peak();out.work=q.initial-q.left;return out;
}
}
std::variant<ForOfEmissionView,ForOfIterationFailure> BuildForOfEmissionView(
    const analysis::ValueProgram& g,const ForOfEvaluationInput& i,const ForOfEvaluationPlan& p,
    analysis::SemanticBudget b, const EvaluationPlan* evaluation) {
  Quota q(b);try{return Build(g,i,p,q,evaluation);}catch(const ForOfIterationFailure& f){return f;}
  catch(const std::bad_alloc&){return ForOfIterationFailure{Error::kResourceLimit};}
  catch(const std::length_error&){return ForOfIterationFailure{Error::kResourceLimit};}
}
std::variant<std::uint64_t,ForOfIterationFailure> VerifyForOfEmissionView(
    const analysis::ValueProgram& g,const ForOfEvaluationInput& i,const ForOfEvaluationPlan& p,
    const ForOfEmissionView& view,analysis::SemanticBudget b, const EvaluationPlan* evaluation) {
  auto built=BuildForOfEmissionView(g,i,p,b,evaluation);if(const auto* f=std::get_if<ForOfIterationFailure>(&built))return *f;
  const auto& actual=std::get<ForOfEmissionView>(built);const auto cost=view.loops.size()+view.wrappers.size()+view.closes.size()+view.ports.size()+view.close_blocks.size()+view.throw_routes.size()+view.forwarding.regions.size()+view.forwarding.blocks.size()+view.forwarding.operations.size()+view.forwarding.exits.size();
  const auto& copies = view.exit_copies;
  // Lexical lifetime verification checks the control view with no phi plan.
  // Copy placement is checked only against its additional evaluation input.
  const auto copy_cost = evaluation ? copies.offsets.size() + copies.routes.size() +
      copies.transfers.size() + copies.edges.size() : 0;
  if(cost>b.work-actual.work || copy_cost>b.work-actual.work-cost)return ForOfIterationFailure{Error::kWorkLimit};
  if(actual.single_pass!=view.single_pass || actual.continuations!=view.continuations || actual.completion_ports!=view.completion_ports || !(actual.forwarding==view.forwarding) || actual.loops!=view.loops || actual.wrappers!=view.wrappers || actual.closes!=view.closes || actual.ports!=view.ports || actual.close_blocks!=view.close_blocks || actual.throw_routes!=view.throw_routes || (evaluation && actual.exit_copies!=copies))return ForOfIterationFailure{Error::kCorrespondence};
  return actual.work+cost+copy_cost;
}
}
