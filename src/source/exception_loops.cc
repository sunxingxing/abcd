// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "exception_topology.h"
#include "post_close_control.h"
#include "completion_ports.h"
#include "iterator_continuation.h"

#include <algorithm>
#include <limits>

namespace abcd::source {
namespace {
using namespace analysis;
using Error = ExceptionControlError;
void Require(bool valid, Error error = Error::kStructure) { if (!valid) throw error; }
struct Interval { std::size_t begin = 0, end = 0; };
struct Visit { LoopId loop; bool leave; };

// Try summaries participate in ordinary dominance/loop discovery. Their
// alternatives are ordering summaries. Actual body/handler exits carry each
// transfer. A wrapper has at most one implicit continuation.
class Composition {
 public:
  Composition(ExceptionTopology& topology, TryLoopLayout regions,
      const ValueProgram& graph, TryExitMode mode)
      : t_(topology), regions_(regions), graph_(graph), mode_(mode) {}
  void Run() {
    Discover();
    Inherit();
    IndexLoops();
    if (t_.mapping.loop_scope) VerifyLoopScopeDemand(t_);
    Route(); Compact();
  }
 private:
  void Discover() {
    std::size_t extra_nodes = 0, extra_arcs = 0;
    for (const auto& ports : t_.ports) {
      if (ports.size() > 2) extra_nodes += ports.size() - 2;
      extra_arcs += ports.size() < 2 ? ports.size() : 2 * (ports.size() - 1);
    }
    constexpr auto kMaxId = std::numeric_limits<std::uint32_t>::max();
    Require(extra_nodes < kMaxId - t_.blocks.size() &&
        extra_arcs < kMaxId - t_.edges.size(), Error::kResourceLimit);
    std::vector<ControlVertex> nodes;
    std::vector<ControlLink> arcs;
    std::vector<ControlNodeId> roots;
    nodes.resize(t_.blocks.size() + extra_nodes);
    arcs.resize(t_.edges.size() + extra_arcs);
    roots.resize(t_.entries.size());
    // Temporary adjacency slots allow fanout nodes to be appended without
    // changing the phase/wrapper prefix or depending on PC order.
    struct Successors { std::optional<ControlNodeId> first, second; };
    std::vector<Successors> summaries;
    summaries.resize(nodes.size());
    std::uint32_t next = static_cast<std::uint32_t>(t_.blocks.size());
    for (std::size_t r = 0; r < t_.ports.size(); ++r) {
      if (!t_.mapping.regions[r]) { Require(t_.ports[r].empty(), Error::kRegion); continue; }
      auto source = t_.mapping.regions[r]->wrapper.value;
      const auto& ports = t_.ports[r];
      for (std::size_t p = 0; p < ports.size(); ++p) {
        summaries[source].first = ports[p].destination;
        if (p + 1 == ports.size()) break;
        if (p + 2 == ports.size()) {
          summaries[source].second = ports[++p].destination;
        } else {
          summaries[source].second = ControlNodeId{next}; source = next++;
        }
      }
    }
    Require(next == nodes.size());
    std::uint32_t edge = 0;
    for (std::uint32_t n = 0; n < nodes.size(); ++n) {
      if (n < t_.blocks.size()) nodes[n] = t_.blocks[n];
      nodes[n].first_arc = {edge};
      nodes[n].arc_count = 0;
      const auto add = [&](ControlNodeId target, FlowEdgeKind kind) {
        Require(edge < arcs.size());
        arcs[edge++] = {{n}, target, kind, nodes[n].arc_count++};
      };
      if (n < t_.blocks.size()) {
        const auto& block = t_.blocks[n];
        // Discovery adds try summaries, not new completion semantics. Preserve
        // abrupt terminals so shared exit-arm ownership includes return/throw.
        if (const auto* wrapper = std::get_if<TryControlUnit>(&t_.mapping.units[n]);
            wrapper && t_.ports[wrapper->region.value].empty()) {
          // A wrapper without a normal port ends this exit corridor. Allow the
          // loop that owns its only entry to adopt it with both arms intact.
          // The published control and each original completion keep their
          // existing classifications.
          nodes[n].termination = ControlTermination::kAbrupt;
        }
        for (std::uint8_t e = 0; e < block.arc_count; ++e) {
          const auto& original = t_.edges[block.first_arc.value + e];
          add(original.target, original.kind);
        }
      }
      if (summaries[n].first) add(*summaries[n].first, FlowEdgeKind::kTaken);
      if (summaries[n].second) add(*summaries[n].second, FlowEdgeKind::kFallthrough);
    }
    Require(edge == arcs.size());
    for (std::size_t i = 0; i < roots.size(); ++i) roots[i] = {t_.entries[i].value};
    // With no protected-region ports, discovery uses the same ordinary
    // edges as the control projection. Compact discards this tree if routing
    // later replaces any of those edges or remaps a node.
    auto found = BuildLoopForest(ControlGraphView{ControlProjection{
        graph_.revision, graph_.cfg_revision, nodes, arcs}}, roots,
        t_.ports.empty() ? &t_.loops.dominance : nullptr);
    if (const auto* error = std::get_if<LoopError>(&found)) {
      switch (*error) {
        case LoopError::kResourceLimit: throw Error::kResourceLimit;
        case LoopError::kWorkLimit: throw Error::kWorkLimit;
        case LoopError::kInvalidGraph: case LoopError::kUnreachable:
        case LoopError::kIrreducible: throw Error::kStructure;
      }
    }
    auto forest = std::get<LoopForest>(std::move(found));
    if (forest.loops.empty()) t_.loops.dominance = {};
    for (const auto& loop : forest.loops) {
      Require(loop.header.value < t_.blocks.size());
    }
    t_.loops.loops = std::move(forest.loops);
    t_.loops.owners = std::move(forest.owners);
    // Both endpoints are real phases, whose node IDs survive compaction.
    if (t_.mapping.continuations) t_.loop_exit_constraints = IteratorContinuationConstraints(
        graph_, t_.mapping, *t_.mapping.continuations);
    const auto& scope = t_.mapping.loop_scope;
    if (scope && scope->outside)
      t_.loops.boundary = LoopExitBoundary{scope->header, ProjectedPhaseUnit(t_.mapping, scope->access)};
    ExtendLoopExitCorridors(ControlGraphView{ControlProjection{
        graph_.revision, graph_.cfg_revision, nodes, arcs}}, roots, t_.loops, t_.loop_exit_constraints, {}, nullptr, scope && !scope->outside ? std::optional{scope->header} : std::nullopt);
    t_.loops.owners.resize(t_.blocks.size());
  }
  void Inherit() {
    inherited_.resize(t_.ports.size());
    for (const auto region : regions_.order) {
      const auto wrapper = t_.mapping.regions[region.value]->wrapper;
      inherited_[region.value] = t_.loops.owners[wrapper.value];
      if (!inherited_[region.value]) {
        const auto parent = regions_.regions[region.value].parent;
        if (parent) inherited_[region.value] = inherited_[parent->region.value];
      }
    }

    auto moved = ReanchorClosedTails(t_, graph_, inherited_);
    for (auto& loop : t_.loops.loops) {
      if (!loop.parent && t_.owners[loop.header.value])
        loop.parent = inherited_[t_.owners[loop.header.value]->value];
    }
    for (std::size_t n = 0; n < t_.loops.owners.size(); ++n) {
      if ((moved.empty() || !moved[n]) && !t_.loops.owners[n] && t_.owners[n])
        t_.loops.owners[n] = inherited_[t_.owners[n]->value];
    }
    std::vector<std::uint8_t>{}.swap(moved);
    // A contained arm's loops were discovered at independent roots. Restore
    // child-before-parent IDs once, in O(L), after lexical parent composition.
    const auto remap = OrderLoopParents(t_.loops);
    for (auto& owner : inherited_) { if (owner) owner = remap[owner->value]; }
    t_.scoped_entries.resize(t_.entries.size());
    for (std::size_t i = 0; i < t_.entries.size(); ++i) {
      const auto node = t_.entries[i];
      const auto region = t_.owners[node.value];
      t_.scoped_entries[i] = {{node.value}, region ? inherited_[region->value] : std::nullopt};
    }
  }
  void IndexLoops() {
    const auto count = t_.loops.loops.size();
    std::vector<std::optional<LoopId>> heads, siblings;
    std::vector<Visit> visits;
    intervals_.resize(count); headers_.resize(t_.blocks.size());
    heads.resize(count + 1); siblings.resize(count); visits.resize(2 * count);
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto& loop = t_.loops.loops[i];
      const auto parent = loop.parent ? loop.parent->value : count;
      siblings[i] = heads[parent]; heads[parent] = LoopId{i}; headers_[loop.header.value] = LoopId{i};
    }
    std::size_t pending = 0, stamp = 0;
    for (auto id = heads[count]; id; id = siblings[id->value]) visits[pending++] = {*id, false};
    while (pending != 0) {
      const auto visit = visits[--pending]; auto& interval = intervals_[visit.loop.value];
      if (visit.leave) { interval.end = stamp; continue; }
      interval.begin = stamp++; visits[pending++] = {visit.loop, true};
      for (auto id = heads[visit.loop.value]; id; id = siblings[id->value]) {
        Require(pending < visits.size()); visits[pending++] = {*id, false};
      }
    }
  }
  bool Contains(LoopId outer, std::optional<LoopId> inner) const {
    return inner && intervals_[outer.value].begin <= intervals_[inner->value].begin &&
        intervals_[inner->value].begin < intervals_[outer.value].end;
  }
  std::size_t Port(TryId region, WorkBlockId target) {
    const auto& ports = t_.ports[region.value];
    const auto found = std::lower_bound(ports.begin(), ports.end(), target,
        [&](const auto& port, auto key) { return port.target < key; });
    Require(found != ports.end() && found->target == target);
    return static_cast<std::size_t>(found - ports.begin());
  }
  [[noreturn]] void MultipleExits(TryId region, WorkBlockId first, WorkBlockId second) {
    ExceptionControlRegionFailure failure{Error::kMultipleExits,region,{}};
    std::array<bool,2> found{};
    const std::array targets{first,second};
    // Failure-only linear census: select an actual incoming exit occurrence
    // for each distinct continuation, never manufacture a CFG edge for a try.
    for(const auto& unit:t_.mapping.units) {
      const auto* exit=std::get_if<TryExitUnit>(&unit);
      if(!exit||exit->region!=region)continue;
      for(std::size_t i=0;i<targets.size();++i) {
        if(found[i]||exit->target!=targets[i])continue;
        auto& evidence=failure.exits[i];evidence.source=exit->source;evidence.continuation=targets[i];
        if(const auto* edge=std::get_if<EdgeId>(&exit->source)) {
          Require(edge->value<graph_.edges.size());const auto& raw=graph_.edges[edge->value];
          evidence.from=raw.source;evidence.target=raw.target;
        } else evidence.target=targets[i];
        found[i]=true;
      }
    }
    Require(found[0]&&found[1]);throw failure;
  }
  void Route() {
    destinations_.resize(t_.blocks.size());
    origins_.resize(t_.blocks.size());
    normal_aliases_.resize(t_.blocks.size());
    std::vector<std::optional<ControlNodeId>> incoming_source;
    incoming_source.resize(t_.blocks.size());
    for (const auto& edge : t_.edges) {
      const auto* port = std::get_if<TryExitUnit>(&t_.mapping.units[edge.target.value]);
      if (!port || !std::holds_alternative<EdgeId>(port->source)) continue;
      auto& source = incoming_source[edge.target.value];
      Require(!source);
      source = edge.source;
    }
    struct PortRoute {
      ControlNodeId continuation;
      std::optional<ControlNodeId> normal_boundary;
      bool abrupt;
    };
    std::vector<std::vector<PortRoute>> routes;
    std::vector<std::uint8_t> multiple, boundary_targets;
    routes.resize(t_.ports.size());
    multiple.resize(t_.ports.size());
    // Resolve a summary leaving nested tries using its parent's indexed port,
    // not an ancestor walk per CFG edge. Parent summaries precede children.
    for (const auto region : regions_.order) {
      const auto& ports = t_.ports[region.value];
      auto& routing = routes[region.value];
      routing.resize(ports.size());
      const auto scope = inherited_[region.value];
      auto& planned = *t_.mapping.regions[region.value];
      for (std::size_t p = 0; p < ports.size(); ++p) {
        const auto& port = ports[p];
        const auto immediate = port.destination;
        auto continuation = immediate;
        std::optional<ControlNodeId> normal_boundary;
        if (const auto* exit = std::get_if<TryExitUnit>(&t_.mapping.units[immediate.value])) {
          const auto& parent = routes[exit->region.value][Port(exit->region, port.target)];
          continuation = parent.continuation;
          // Leaving a loop still reaches the enclosing try's ordinary port.
          // That port either continues through the try wrapper or dispatches
          // its own label. Skipping it would jump across the protected arm.
          if (parent.abrupt) normal_boundary = parent.normal_boundary;
          else normal_boundary = immediate;
        }
        Require(!std::holds_alternative<TryExitUnit>(t_.mapping.units[continuation.value]));
        const auto header = headers_[continuation.value];
        const bool transfer = scope && ((header && Contains(*header, scope)) ||
            !Contains(*scope, t_.loops.owners[continuation.value]));
        routing[p] = {continuation, normal_boundary, transfer};
        if (transfer && normal_boundary) {
          if (boundary_targets.empty()) boundary_targets.resize(t_.blocks.size());
          const auto& boundary = std::get<TryExitUnit>(t_.mapping.units[normal_boundary->value]);
          auto& target = t_.ports[boundary.region.value][Port(boundary.region, boundary.target)];
          auto& representative = target.normal_exits[boundary.part == CatchPart::kProtected ? 0 : 1];
          if (!representative) representative = normal_boundary;
          boundary_targets[representative->value] = 1;
        }
        if (!transfer) {
          if (planned.exit) {
            if (mode_ == TryExitMode::kSingleContinuation) MultipleExits(region,*planned.exit,port.target);
            multiple[region.value] = 1;
          } else {
            planned.exit = port.target;
            destinations_[planned.wrapper.value] = immediate;
          }
        }
      }
      if (multiple[region.value]) {
        planned.exit.reset();
        destinations_[planned.wrapper.value].reset();
        t_.blocks[planned.wrapper.value].termination = ControlTermination::kExitless;
        if (nested_destinations_.empty()) nested_destinations_.resize(t_.blocks.size());
      }
    }
    for (std::size_t n = 0; n < t_.mapping.units.size(); ++n) {
      if (t_.blocks[n].completion == ControlCompletion::kAfterClose) {
        SeparateCloseExit(static_cast<std::uint32_t>(n));
        continue;
      }
      const auto* exit = std::get_if<TryExitUnit>(&t_.mapping.units[n]);
      if (!exit) continue;
      const auto port = Port(exit->region, exit->target);
      auto& completion = t_.ports[exit->region.value][port];
      const auto& route = routes[exit->region.value][port];
      if (!route.abrupt) {
        auto source = incoming_source[n];
        if (const auto* child = std::get_if<TryId>(&exit->source)) {
          const auto wrapper = t_.mapping.regions[child->value]->wrapper;
          if (multiple[exit->region.value] ||
              destinations_[wrapper.value] == ControlNodeId{static_cast<std::uint32_t>(n)})
            source = ControlNodeId{wrapper.value};
        }
        if (multiple[exit->region.value]) {
          // Preserve the immediate parent port. It may re-route the exit at
          // its own lexical boundary. An inner loop leaves via this label,
          // rather than acquiring a synthetic ordinary loop continuation.
          Require(source.has_value());
          t_.loops.owners[n] = t_.loops.owners[source->value];
          nested_destinations_[n] = completion.destination;
          continue;
        }
        const auto owner = source ? t_.loops.owners[source->value] : std::nullopt;
        auto& representative = completion.normal_exits[exit->part == CatchPart::kProtected ? 0 : 1];
        const bool from_child_transfer = representative && !boundary_targets.empty() &&
            boundary_targets[representative->value];
        if (!from_child_transfer && (!owner || Contains(*owner, t_.loops.owners[n]))) continue;
        if (representative) {
          Require(t_.loops.owners[n] == t_.loops.owners[representative->value]);
        } else representative = ControlNodeId{static_cast<std::uint32_t>(n)};
        continue;
      }
      destinations_[n] = route.normal_boundary.value_or(route.continuation);
      // Preserve the actual source loop for an exit inside a nested arm loop.
      // Normal ports remain arm terminals; abrupt ports become shared transfers.
      if (const auto* edge = std::get_if<EdgeId>(&exit->source)) {
        origins_[n] = *edge;
        const auto source = incoming_source[n];
        Require(source.has_value());
        t_.loops.owners[n] = t_.loops.owners[source->value];
      } else {
        const auto wrapper = t_.mapping.regions[std::get<TryId>(exit->source).value]->wrapper;
        t_.loops.owners[n] = t_.loops.owners[wrapper.value];
      }
    }
    // Once an arm's ordinary continuation is used by a loop exit, all its
    // empty ports with that same ownership represent one boundary. A copy
    // corridor on another incoming edge can become loop-owned after this
    // projection. Keep every original edge and phase before the boundary.
    for (std::size_t n = 0; n < t_.mapping.units.size(); ++n) {
      const auto* exit = std::get_if<TryExitUnit>(&t_.mapping.units[n]);
      if (!exit || multiple[exit->region.value]) continue;
      const auto port = Port(exit->region, exit->target);
      if (routes[exit->region.value][port].abrupt) continue;
      const auto& completion = t_.ports[exit->region.value][port];
      const auto representative = completion.normal_exits[exit->part == CatchPart::kProtected ? 0 : 1];
      if (!representative || representative->value == n ||
          t_.loops.owners[n] != t_.loops.owners[representative->value]) continue;
      normal_aliases_[n] = representative;
      std::get<TryExitUnit>(t_.mapping.units[representative->value]).source = exit->region;
    }
  }
  ControlNodeId CloseHeader(std::uint32_t n) const {
    const auto* close = std::get_if<ProtocolCloseUnit>(&t_.mapping.units[n]);
    Require(close != nullptr);
    Require(close->protocol.value < t_.close_headers.size(), Error::kCrossEntry);
    const auto header = t_.close_headers[close->protocol.value];
    Require(header && header->value < headers_.size() && headers_[header->value], Error::kCrossEntry);
    return *header;
  }
  bool RetainsReanchoredDispatch(OpId op, std::optional<TryId> protection) {
    if (!protection || protection->value >= regions_.regions.size() ||
        protection->value >= t_.mapping.regions.size()) return false;
    const auto& retained = t_.mapping.regions[protection->value];
    if (!retained) return false;
    const auto instruction = graph_.phases[graph_.ops[op.value].block.value].instruction;
    const auto& body = regions_.regions[protection->value].body;
    if (instruction.value < body.begin.value || instruction.value >= body.end.value) return false;
    const auto* catch_phase = std::get_if<PhaseControlUnit>(&t_.mapping.units[retained->handler.value]);
    if (!catch_phase) return false;

    // Phase import and its replay check the sorted op-to-exit correspondence.
    const auto& exits = graph_.exceptional_exits;
    const auto exit = std::lower_bound(exits.begin(), exits.end(), op,
        [&](const auto& edge, auto key) { return edge.op < key; });
    if (exit == exits.end() || exit->op != op || !exit->handler) return false;
    if (exit->handler->dispatch.region == *protection && exit->handler->entry == catch_phase->block)
      return true;

    // An exception after the iterator is closed can still enter its physical
    // close handler. The qualified entry proves it bypasses the close action;
    // VerifyForOfRecovery checks the resulting dispatch against the source.
    const auto* ports = regions_.completion_ports;
    if (!ports) return false;
    if (const auto* forwarding = regions_.forwarding; forwarding && !forwarding->closed_dispatches.empty()) {
      const auto index = static_cast<std::uint32_t>(exit - exits.begin());
      const auto& dispatches = forwarding->closed_dispatches;
      const auto found = std::lower_bound(dispatches.begin(), dispatches.end(), index,
          [&](const auto& dispatch, auto key) { return dispatch.original_exit < key; });
      if (found != dispatches.end() && found->original_exit == index) return true;
    }
    const auto block = graph_.ops[op.value].block;
    const auto& source = graph_.blocks[block.value];
    for (const auto& edge : std::span(graph_.edges).subspan(source.first_edge.value, source.edge_count)) {
      if (edge.kind != FlowEdgeKind::kException || edge.target != exit->handler->entry) continue;
      const CompletionEdge key{graph_.phases[block.value].input, edge.successor};
      const auto entry = std::lower_bound(ports->entries.begin(), ports->entries.end(), key,
          [&](const auto& row, auto k) { return row.original.edge < k; });
      if (entry == ports->entries.end() || entry->original.edge != key ||
          entry->disposition != CompletionPortDisposition::kClosedThrow) return false;
      const auto index = static_cast<std::size_t>(entry - ports->entries.begin());
      Require(index < ports->roots.size());
      const auto root = ports->roots[index];
      return root && *root < ports->qualified.size() && !ports->qualified[*root].executes;
    }
    return false;
  }
  void CheckReanchoredContinuation(ControlNodeId target) {
    if (close_reviewed_.empty()) {
      close_reviewed_.resize(t_.blocks.size());
      close_pending_.resize(t_.blocks.size());
    }
    const auto protection = t_.owners[target.value];
    std::size_t count = 0;
    const auto offer = [&](ControlNodeId id) {
      if (t_.owners[id.value] != protection || close_reviewed_[id.value]) return;
      close_reviewed_[id.value] = true;
      close_pending_[count++] = id;
    };
    offer(target);
    for (std::size_t i = 0; i < count; ++i) {
      const auto id = close_pending_[i];
      const auto& unit = t_.mapping.units[id.value];
      if (std::holds_alternative<TryExitUnit>(unit)) continue;
      if (const auto* close = std::get_if<ProtocolCloseUnit>(&unit)) {
        Require(close->pending.kind == PendingCompletionKind::kReturn &&
            close->port_count && close->first_port <= t_.mapping.protocol_ports.size() &&
            close->port_count <= t_.mapping.protocol_ports.size() - close->first_port &&
            t_.blocks[id.value].arc_count == 0, Error::kCrossEntry);
        for (auto p = close->first_port; p < close->first_port + close->port_count; ++p) {
          const auto& port = t_.mapping.protocol_ports[p];
          Require(port.outcome.BypassesGuard() && port.pending == close->pending, Error::kCrossEntry);
        }
        continue;
      }
      const auto* phase = std::get_if<PhaseControlUnit>(&unit);
      Require(phase && graph_.phases[phase->block.value].phase != ExceptionPhase::kCatch, Error::kCrossEntry);
      const auto& block = graph_.blocks[phase->block.value];
      for (std::uint32_t o = block.first_op.value; o < block.first_op.value + block.op_count; ++o) {
        const auto& op = graph_.ops[o];
        if (op.life == ValueLife::kRemoved) continue;
        // A retained throw uses its ordinary catch or a qualified closed
        // dispatch. Resumptions still require an independent placement proof.
        Require(!std::holds_alternative<ValueAwait>(op.operation) &&
            !std::holds_alternative<ValueYield>(op.operation), Error::kCrossEntry);
        Require(op.exceptional == ExceptionalCompletion::kImpossible ||
            RetainsReanchoredDispatch({o}, protection), Error::kCrossEntry);
      }
      const auto& control = t_.blocks[id.value];
      for (std::uint8_t a = 0; a < control.arc_count; ++a)
        offer(t_.edges[control.first_arc.value + a].target);
    }
  }
  void SeparateCloseExit(std::uint32_t n) {
    const auto& source = t_.blocks[n];
    const auto owner = *headers_[CloseHeader(n).value];
    Require(source.arc_count == 1 && Contains(owner, t_.loops.owners[n]));
    const auto target = t_.edges[source.first_arc.value].target;
    // The bytecode emitted by an inline finalizer can still be in the
    // protected arm that contains the native abrupt action. Keep the
    // physical continuation available to the finalizer proof in this case.
    // Only the enclosing source proof can turn this path into a Return.
    if (Contains(owner, t_.loops.owners[target.value]) && t_.owners[n] &&
        t_.owners[n] == t_.owners[target.value]) {
      auto& close = std::get<ProtocolCloseUnit>(t_.mapping.units[n]);
      Require(close.pending.kind == PendingCompletionKind::kBreak, Error::kCrossEntry);
      close.continuation = CloseContinuationPlacement::kRequiresFinalizer;
      t_.blocks[n].completion = ControlCompletion::kOrdinary;
      return;
    }
    // A return can originate in a nested ordinary loop. Its retained
    // continuation leaves the iterator's loop and keeps its original try.
    Require(!Contains(owner, t_.loops.owners[target.value]) && t_.owners[n] == t_.owners[target.value],
        Error::kCrossEntry);
    // A backedge to an enclosing loop is a continue, never a forward
    // landing. Preserve its original arc for LoopControlBuilder::Target.
    if (const auto header = headers_[target.value]; header && Contains(*header, owner)) {
      t_.blocks[n].completion = ControlCompletion::kOrdinary;
      return;
    }
    if (t_.loops.owners[n] != owner) CheckReanchoredContinuation(target);
    if (nested_destinations_.empty()) nested_destinations_.resize(t_.blocks.size());
    Require(!nested_destinations_[n]);
    nested_destinations_[n] = target;
    ++separated_closes_;
  }
  void Compact() {
    const auto representative = [&](ControlNodeId id) {
      return normal_aliases_[id.value].value_or(id);
    };
    std::vector<std::size_t> incoming;
    std::vector<std::optional<ControlNodeId>> remap;
    incoming.resize(t_.blocks.size()); remap.resize(t_.blocks.size());
    for (const auto& edge : t_.edges) {
      if (t_.blocks[edge.source.value].completion != ControlCompletion::kAfterClose)
        ++incoming[representative(edge.target).value];
    }
    for (const auto target : destinations_) { if (target) ++incoming[representative(*target).value]; }
    if (!nested_destinations_.empty()) {
      // A child label can lead to a parent port. Activate that summary only
      // for a reachable source, once per node, so unused parent ports vanish.
      std::vector<std::uint32_t> pending;
      pending.resize(incoming.size());
      std::size_t ready = 0;
      for (std::uint32_t n = 0; n < incoming.size(); ++n) {
        if (incoming[n] && nested_destinations_[n]) pending[ready++] = n;
      }
      for (std::size_t i = 0; i < ready; ++i) {
        const auto target = representative(*nested_destinations_[pending[i]]).value;
        if (incoming[target]++ == 0 && nested_destinations_[target]) pending[ready++] = target;
      }
      t_.nested_transfers.resize(ready);
    }
    std::uint32_t count = 0;
    std::size_t arcs = t_.edges.size() - separated_closes_;
    bool rerouted = separated_closes_ != 0;
    for (std::size_t n = 0; n < remap.size(); ++n) {
      if (normal_aliases_[n]) continue;
      // Only unused summary ports disappear, never real bytecode phases.
      const auto* exit = std::get_if<TryExitUnit>(&t_.mapping.units[n]);
      if (exit && incoming[n] == 0 && std::holds_alternative<TryId>(exit->source)) continue;
      remap[n] = ControlNodeId{count++};
      if (destinations_[n]) { ++arcs; rerouted = true; }
    }
    if (rerouted || count != remap.size()) t_.loops.dominance = {};
    std::vector<ControlVertex> nodes;
    std::vector<ControlLink> edges;
    std::vector<ControlArc> origins;
    nodes.resize(count); edges.resize(arcs); origins.resize(arcs);
    std::uint32_t edge_count = 0;
    std::size_t transfers = 0;
    std::vector<bool> normal_ports;
    if (std::ranges::any_of(t_.scoped_entries, [](const auto& entry) { return entry.scope.has_value(); }))
      normal_ports.resize(t_.mapping.regions.size(), true);
    for (std::size_t n = 0; n < remap.size(); ++n) {
      if (!remap[n]) continue;
      const auto id = *remap[n];
      const auto& old = t_.blocks[n];
      auto& node = nodes[id.value];
      node = old;
      node.first_arc = {edge_count};
      node.arc_count = 0;
      const auto add = [&](ControlNodeId target, FlowEdgeKind kind, ControlArc origin) {
        target = representative(target);
        Require(remap[target.value].has_value());
        edges[edge_count] = {id, *remap[target.value], kind, node.arc_count++}; origins[edge_count++] = origin;
      };
      const bool after_close = old.completion == ControlCompletion::kAfterClose;
      for (std::size_t e = 0; !after_close && e < old.arc_count; ++e) {
        const auto index = old.first_arc.value + e;
        add(t_.edges[index].target, t_.edges[index].kind, t_.mapping.arcs[index]);
      }
      if (destinations_[n]) {
        node.try_transfer = std::holds_alternative<TryExitUnit>(t_.mapping.units[n]);
        add(*destinations_[n], FlowEdgeKind::kTaken, {origins_[n]});
      }
      if (!nested_destinations_.empty() && nested_destinations_[n]) {
        const auto anchor = after_close ? ControlId{CloseHeader(static_cast<std::uint32_t>(n)).value} :
            t_.mapping.regions[std::get<TryExitUnit>(t_.mapping.units[n]).region.value]->wrapper;
        const auto target = remap[representative(*nested_destinations_[n]).value];
        Require(target && transfers < t_.nested_transfers.size());
        t_.nested_transfers[transfers++] = {id, {{anchor.value}, *target}};
      }
      // A forward loop exit can bypass an entire wrapper, never a
      // pending cleanup. Account for every retained terminal of both arms
      // while their original lexical owners and exit routing are available.
      if (!normal_ports.empty() && t_.owners[n]) {
        const bool port = std::holds_alternative<TryExitUnit>(t_.mapping.units[n]);
        const bool normal = node.termination == ControlTermination::kNormal &&
            node.completion == ControlCompletion::kOrdinary &&
            (port ? !node.arc_count && (nested_destinations_.empty() || !nested_destinations_[n])
                  : node.arc_count != 0);
        // An ordinary handler terminal cannot enter its own catch again.
        // A protected return may still execute an inline cleanup whose
        // failure enters this handler. Keep that boundary sealed.
        bool terminal = false;
        if (!port && !destinations_[n] && node.termination == ControlTermination::kAbrupt &&
            node.completion == ControlCompletion::kOrdinary && !regions_.scopes.empty()) {
          if (const auto* phase = std::get_if<PhaseControlUnit>(&t_.mapping.units[n])) {
            const auto site = graph_.phases[phase->block.value].instruction.value;
            terminal = site < regions_.scopes.size() &&
                regions_.scopes[site] == CatchScope{*t_.owners[n], CatchPart::kHandler};
          }
        }
        if (!normal && !terminal) normal_ports[t_.owners[n]->value] = false;
      }
      t_.mapping.units[id.value] = t_.mapping.units[n];
      t_.loops.owners[id.value] = t_.loops.owners[n]; t_.owners[id.value] = t_.owners[n];
    }
    Require(edge_count == edges.size() && transfers == t_.nested_transfers.size());
    for (auto& scope : t_.loops.iterator_body_scopes) {
      Require(remap[scope.node.value] && remap[scope.header.value]);
      scope = {*remap[scope.node.value], *remap[scope.header.value]};
    }
    // Nested wrappers inherit any unrepresented abrupt completion.
    if (!normal_ports.empty()) {
      for (auto it = regions_.order.rbegin(); it != regions_.order.rend(); ++it) {
        const auto parent = regions_.regions[it->value].parent;
        if (parent && !normal_ports[it->value]) normal_ports[parent->region.value] = false;
      }
      for (auto& entry : t_.scoped_entries) {
        if (const auto region = t_.owners[entry.node.value])
          entry.normal_ports_only = normal_ports[region->value];
      }
    }
    // Headers and roots lie in the stable real-phase/try-wrapper prefix.
    t_.mapping.units.resize(count); t_.loops.owners.resize(count); t_.owners.resize(count);
    t_.blocks = std::move(nodes); t_.edges = std::move(edges); t_.mapping.arcs = std::move(origins);
    // Nested transfers now hold each checked anchor. The protocol index
    // belongs to this composition and does not survive in its projection.
    decltype(t_.close_headers){}.swap(t_.close_headers);
  }
  ExceptionTopology& t_;
  TryLoopLayout regions_;
  const ValueProgram& graph_;
  TryExitMode mode_;
  std::vector<std::optional<LoopId>> inherited_, headers_;
  std::vector<Interval> intervals_;
  std::vector<std::optional<ControlNodeId>> destinations_, normal_aliases_, nested_destinations_;
  std::vector<std::optional<EdgeId>> origins_;
  std::vector<std::uint8_t> close_reviewed_;
  std::vector<ControlNodeId> close_pending_;
  std::size_t separated_closes_ = 0;
};
}  // namespace
ControlNodeId ProjectedPhaseUnit(const ExceptionControl& mapping, analysis::WorkBlockId block) {
  // Both projections publish phase units in original block order before
  // appending wrappers. Native closes compact that prefix by removing their
  // private phases. Look up the surviving unit instead of reusing the block ID.
  const auto& units = mapping.units;
  const auto at = std::lower_bound(units.begin(), units.end(), block,
      [](const ExceptionControlUnit& candidate, WorkBlockId wanted) {
        const auto* phase = std::get_if<PhaseControlUnit>(&candidate);
        return phase && phase->block < wanted;
      });
  Require(at != units.end(), Error::kStructure);
  const auto* phase = std::get_if<PhaseControlUnit>(&*at);
  Require(phase && phase->block == block, Error::kStructure);
  const auto index = static_cast<std::size_t>(at - units.begin());
  return {static_cast<std::uint32_t>(index)};
}
void VerifyLoopScopeDemand(const ExceptionTopology& topology) {
  Require(topology.mapping.loop_scope.has_value());
  const auto& demand = *topology.mapping.loop_scope;
  const auto index = ProjectedPhaseUnit(topology.mapping, demand.access).value;
  const auto& layout = topology.loops;
  Require(index < layout.owners.size());
  for (auto loop = layout.owners[index]; loop; loop = layout.loops[loop->value].parent) {
    if (layout.loops[loop->value].header == demand.header) {
      Require(!demand.outside);
      return;
    }
  }
  Require(demand.outside && std::ranges::any_of(layout.loops,
      [&](const auto& loop) { return loop.header == demand.header; }));
}
void ComposeExceptionLoops(ExceptionTopology& topology, TryLoopLayout regions,
    const ValueProgram& graph, TryExitMode mode) {
  // Standalone try and protocol-enclosed try share the same statement
  // boundary. A wrapper or its exit can never become a linear condition.
  for (std::size_t n = 0; n < topology.mapping.units.size(); ++n) {
    const auto& unit = topology.mapping.units[n];
    if (std::holds_alternative<TryControlUnit>(unit) || std::holds_alternative<TryExitUnit>(unit))
      topology.blocks[n].prefix = ControlPrefixPlacement::kExcluded;
  }
  Composition(topology, regions, graph, mode).Run();
}
}  // namespace abcd::source
