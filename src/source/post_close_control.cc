// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "post_close_control.h"

#include <algorithm>

namespace abcd::source {
namespace {
using namespace analysis;
void Require(bool valid) {
  if (!valid) throw ExceptionControlError::kStructure;
}
}  // namespace

// A closed terminal continuation can inherit the loop's owner through
// its lexical try even though the original loop does not reach it again.
// Project the complete suffix, including its own handlers, as one unit.
std::vector<std::uint8_t> ReanchorClosedTails(ExceptionTopology& topology,
    const ValueProgram& graph, std::span<std::optional<LoopId>> inherited, ControlQuota& quota) {
  struct Request { ControlNodeId source; LoopId loop; WorkBlockId entry; };
  std::vector<Request> requests;
  const auto owner = [&](ControlNodeId node) {
    const auto scope = topology.owners[node.value];
    return topology.loops.owners[node.value] ? topology.loops.owners[node.value] :
        scope ? inherited[scope->value] : std::nullopt;
  };
  std::size_t count = 0;
  if (topology.close_headers.empty()) return {};
  for (const auto& edge : topology.edges) {
    quota.Work();
    if (topology.blocks[edge.source.value].completion != ControlCompletion::kAfterClose ||
        topology.loops.owners[edge.target.value] || !topology.owners[edge.source.value] ||
        topology.owners[edge.source.value] != topology.owners[edge.target.value]) continue;
    Require(topology.blocks[edge.source.value].arc_count == 1);
    const auto& close = std::get<ProtocolCloseUnit>(topology.mapping.units[edge.source.value]);
    Require(close.protocol.value < topology.close_headers.size());
    const auto header = topology.close_headers[close.protocol.value];
    if (!header || close.pending.kind != PendingCompletionKind::kBreak) continue;
    const auto loop = topology.loops.owners[header->value];
    if (!loop || topology.loops.loops[loop->value].header != *header ||
        owner(edge.source) != loop || owner(edge.target) != loop) continue;
    const auto& unit = topology.mapping.units[edge.target.value];
    std::optional<WorkBlockId> entry;
    if (const auto* phase = std::get_if<PhaseControlUnit>(&unit)) entry = phase->block;
    else if (const auto* region = std::get_if<TryControlUnit>(&unit))
      entry = topology.mapping.regions[region->region.value]->entry_phase;
    if (!entry || close.pending.target != CompletionTarget{graph.phases[entry->value].input}) continue;
    if (requests.empty()) quota.Size(requests, topology.blocks.size());
    requests[count++] = {edge.source, *loop, *entry};
  }
  if (count == 0) return {};
  requests.resize(count);

  struct Tail { LoopId loop; bool valid, entered; };
  using Claim = std::optional<std::size_t>;
  std::vector<Tail> tails;
  std::vector<Claim> phases, scopes, units, entries;
  std::vector<WorkBlockId> pending;
  std::vector<std::optional<WorkBlockId>> inputs;
  std::vector<bool> allowed_edges;
  quota.Size(tails, count);
  quota.Size(phases, graph.blocks.size());
  quota.Size(scopes, topology.mapping.regions.size());
  quota.Size(units, topology.mapping.units.size());
  quota.Size(entries, graph.blocks.size());
  quota.Size(pending, graph.blocks.size());
  quota.Size(allowed_edges, graph.edges.size());
  const auto project = [&](WorkBlockId block) { return phases[block.value]; };
  std::size_t input_count = 0;
  for (const auto& phase : graph.phases) {
    quota.Work(); input_count = std::max(input_count, std::size_t{phase.input.value} + 1);
  }
  quota.Size(inputs, input_count);
  for (std::uint32_t b = 0; b < graph.phases.size(); ++b) {
    quota.Work(); inputs[graph.phases[b].input.value] = WorkBlockId{b};
  }
  for (std::size_t i = 0; i < requests.size(); ++i) {
    quota.Work();
    const auto& request = requests[i];
    auto& entry = entries[request.entry.value];
    if (!entry) {
      entry = i;
      tails[i] = {request.loop, true, false};
    } else if (tails[*entry].loop != request.loop) tails[*entry].valid = false;
    const auto& close = std::get<ProtocolCloseUnit>(topology.mapping.units[request.source.value]);
    for (std::size_t p = close.first_port; p < std::size_t{close.first_port} + close.port_count; ++p) {
      quota.Work();
      const auto& port = topology.mapping.protocol_ports[p];
      const auto* cut = std::get_if<CompletionEdge>(&port.exit);
      if (!cut || port.pending != close.pending || cut->source.value >= inputs.size() ||
          !inputs[cut->source.value]) continue;
      const auto& source = graph.blocks[inputs[cut->source.value]->value];
      for (std::uint8_t e = 0; e < source.edge_count; ++e) {
        quota.Work();
        const auto id = source.first_edge.value + e;
        const auto& arc = graph.edges[id];
        if (arc.successor == cut->successor && arc.kind != FlowEdgeKind::kException &&
            arc.target == request.entry) allowed_edges[id] = true;
      }
    }
  }
  // Same-entry closes share one proof. Distinct overlapping tails stay
  // under their original owners until a shared multi-entry scope is proved.
  for (std::size_t i = 0; i < requests.size(); ++i) {
    quota.Work();
    if (!tails[i].valid) continue;
    std::size_t ready = 0;
    const auto visit = [&](WorkBlockId block) {
      quota.Work(); auto& claim = phases[block.value];
      if (!claim) { claim = i; pending[ready++] = block; }
      else if (*claim != i) {
        tails[*claim].valid = false;
        tails[i].valid = false;
      }
    };
    visit(requests[i].entry);
    for (std::size_t next = 0; next < ready; ++next) {
      quota.Work(); const auto& block = graph.blocks[pending[next].value];
      for (std::uint8_t e = 0; e < block.edge_count; ++e)
        visit(graph.edges[block.first_edge.value + e].target);
      for (std::uint32_t o = block.first_op.value; o < block.first_op.value + block.op_count; ++o) {
        quota.Work(); const auto& operation = graph.ops[o];
        if (operation.life == ValueLife::kLive &&
            (std::holds_alternative<ValueYield>(operation.operation) ||
             std::holds_alternative<ValueAwait>(operation.operation))) tails[i].valid = false;
      }
    }
  }
  for (std::size_t e = 0; e < graph.edges.size(); ++e) {
    quota.Work(); const auto& edge = graph.edges[e];
    const auto claim = project(edge.target);
    if (!claim || project(edge.source) == claim ||
        graph.phases[edge.source.value].reachability == PhaseReachability::kUnreachable) continue;
    if (allowed_edges[e]) tails[*claim].entered = true;
    else tails[*claim].valid = false;
  }
  for (std::size_t r = 0; r < scopes.size(); ++r) {
    quota.Work();
    if (const auto& family = topology.mapping.regions[r]) scopes[r] = project(family->entry_phase);
    if (const auto claim = scopes[r]) {
      for (const auto& port : topology.ports[r]) {
        quota.Work();
        if (project(port.target) != claim) tails[*claim].valid = false;
      }
    }
  }
  // Removing an inherited owner cannot change the handler of any lifted
  // throw. A catch reached by this suffix must move with its own wrapper.
  for (const auto& exit : graph.exceptional_exits) {
    quota.Work();
    const auto claim = project(graph.ops[exit.op.value].block);
    if (claim && exit.handler &&
        (scopes[exit.handler->dispatch.region.value] != claim || project(exit.handler->entry) != claim))
      tails[*claim].valid = false;
  }
  for (std::size_t n = 0; n < units.size(); ++n) {
    quota.Work(); const auto& unit = topology.mapping.units[n];
    auto& claim = units[n];
    if (const auto* phase = std::get_if<PhaseControlUnit>(&unit)) claim = project(phase->block);
    else if (const auto* wrapper = std::get_if<TryControlUnit>(&unit)) claim = scopes[wrapper->region.value];
    else if (const auto* exit = std::get_if<TryExitUnit>(&unit)) claim = scopes[exit->region.value];
    if (claim && topology.loops.owners[n]) tails[*claim].valid = false;
    if (const auto scope = topology.owners[n]) {
      const auto family = scopes[scope->value];
      if (family && family != claim) tails[*family].valid = false;
    }
  }
  // Publish only complete inheritance changes. Keep the physical scopes
  // for dispatch/copy validation. Independent roots use the same new owner.
  std::vector<std::uint8_t> moved;
  quota.Size(moved, units.size());
  for (std::size_t n = 0; n < units.size(); ++n) {
    quota.Work();
    const auto claim = units[n];
    if (!claim || !tails[*claim].valid || !tails[*claim].entered) continue;
    const auto loop = tails[*claim].loop;
    const auto parent = topology.loops.loops[loop.value].parent;
    if (owner({static_cast<std::uint32_t>(n)}) == loop) {
      moved[n] = 1;
      topology.loops.owners[n] = parent;
    }
  }
  for (std::size_t r = 0; r < scopes.size(); ++r) {
    quota.Work();
    if (const auto claim = scopes[r]; claim && tails[*claim].valid &&
        tails[*claim].entered && inherited[r] == tails[*claim].loop)
      inherited[r] = topology.loops.loops[tails[*claim].loop.value].parent;
  }
  return moved;
}
}  // namespace abcd::source
