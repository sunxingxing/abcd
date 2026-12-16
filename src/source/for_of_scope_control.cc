// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <limits>
#include <algorithm>
#include <memory_resource>
#include <map>
#include <tuple>

#include "for_of_scope.h"
#include "forward_control.h"
namespace abcd::source {
namespace {
struct SinglePassSuccess {
  ControlId decision, body, transfer;
  EdgePlacement placement;
  bool shared_exit = false;
};

void PlaceSinglePassSuccess(const analysis::ValueProgram& graph,
    ExceptionControl& control, const SinglePassScopes& proof,
    std::span<const std::optional<ControlId>> raw,
    std::pmr::vector<ControlId>& retired) {
  auto& skeleton = control.skeleton;
  if (skeleton.loops.empty()) return;
  std::pmr::vector<std::optional<SinglePassSuccess>> moved(retired.get_allocator().resource());
  for (const auto& scope : proof.scopes) {
    if (!scope || !raw[scope->decision_commit.value] || !raw[scope->body.value]) continue;
    const auto decision = *raw[scope->decision_commit.value];
    const auto body = *raw[scope->body.value];
    const auto& node = skeleton.nodes[decision.value];
    if (!node.arms || node.decision) continue;
    for (auto arm : {node.arms->taken, node.arms->fallthrough}) {
      if (!arm) continue;
      const auto* transfer = std::get_if<LoopTransfer>(&skeleton.nodes[arm->value].synthetic);
      if (!transfer || transfer->kind != LoopTransferKind::kBreak) continue;
      const auto& outer = skeleton.loops[transfer->loop.value];
      if (!outer.exit || outer.exit->value != body.value || skeleton.nodes[outer.wrapper.value].next != body)
        continue;
      const auto* arc = std::get_if<analysis::EdgeId>(&transfer->source);
      if (!arc || arc->value >= control.arcs.size() || arc->value >= skeleton.edges.size()) continue;
      const auto& edge = control.arcs[arc->value].edge;
      const auto& placed = skeleton.edges[arc->value];
      const auto placement = arm == node.arms->taken ? EdgePlacement::kTaken : EdgePlacement::kFallthrough;
      if (!edge || placed.owner != decision || placed.placement != placement) continue;
      const auto& original = graph.edges[edge->value];
      if (graph.phases[original.source.value].input != scope->decision_commit ||
          graph.phases[original.target.value].input != scope->body) continue;
      if (moved.empty()) moved.resize(skeleton.loops.size());
      auto& candidate = moved[transfer->loop.value];
      if (candidate) candidate->shared_exit = true;
      else candidate = SinglePassSuccess{decision, body, *arm, placement};
    }
  }
  if (moved.empty()) return;
  for (std::uint32_t n = 0; n < skeleton.nodes.size(); ++n) {
    const auto* transfer = std::get_if<LoopTransfer>(&skeleton.nodes[n].synthetic);
    if (!transfer || transfer->kind != LoopTransferKind::kBreak) continue;
    auto& candidate = moved[transfer->loop.value];
    if (candidate && candidate->transfer != ControlId{n}) candidate->shared_exit = true;
  }
  for (std::size_t l = 0; l < moved.size(); ++l) {
    const auto& candidate = moved[l];
    if (!candidate || candidate->shared_exit) continue;
    const auto& success = *candidate;
    // A terminal success can be the only physical exit of the enclosing
    // loop. Its code still runs inside the single-pass iterator activation,
    // so transfer the sole lexical owner to the proved success edge. The
    // original arc (and its copies) remain attached to the decision.
    skeleton.nodes[skeleton.loops[l].wrapper.value].next.reset();
    auto& arms = *skeleton.nodes[success.decision.value].arms;
    (success.placement == EdgePlacement::kTaken ? arms.taken : arms.fallthrough) = success.body;
    retired.push_back(success.transfer);
  }
}
}  // namespace

analysis::ExceptionNodeId SinglePassSource(const analysis::ValueProgram& graph,
    const ExceptionControl& control, const ExceptionControlUnit& unit) {
  using namespace analysis;
  return std::visit([&](const auto& node) -> ExceptionNodeId {
    using Unit = std::decay_t<decltype(node)>;
    if constexpr (std::is_same_v<Unit, PhaseControlUnit>) return graph.phases[node.block.value].input;
    else if constexpr (std::is_same_v<Unit, ProtocolCloseUnit>) return node.entry.source;
    else if constexpr (std::is_same_v<Unit, TryExitUnit>) return graph.phases[node.target.value].input;
    else return graph.phases[control.regions[node.region.value]->entry_phase.value].input;
  }, unit);
}

ForwardOrderGroupIndex BuildSinglePassOrderGroups(const analysis::ValueProgram& graph,
    const ExceptionControl& control, const SinglePassScopes& proof) {
  if (proof.parents.size() != proof.scopes.size() || proof.scopes.size() >= UINT32_MAX ||
      proof.coverage.size() > UINT32_MAX) throw ControlError::kInvalidGraph;
  std::vector<std::uint32_t> depth(proof.parents.size());
  std::vector<std::uint8_t> open(proof.parents.size());
  std::vector<IteratorProtocolId> path;
  for (std::uint32_t p = 0; p < depth.size(); ++p) {
    auto at = std::optional{IteratorProtocolId{p}};
    while (at) {
      if (at->value >= depth.size() || open[at->value]) throw ControlError::kInvalidGraph;
      if (depth[at->value]) break;
      open[at->value] = 1;
      path.push_back(*at);
      at = proof.parents[at->value];
    }
    auto level = at ? depth[at->value] : 0;
    while (!path.empty()) {
      depth[path.back().value] = ++level;
      open[path.back().value] = 0;
      path.pop_back();
    }
  }
  auto sources = proof.coverage;
  for (const auto& member : sources)
    if (member.protocol.value >= depth.size() || !proof.scopes[member.protocol.value])
      throw ControlError::kInvalidGraph;
  std::sort(sources.begin(), sources.end(), [&](const auto& a, const auto& b) {
    if (a.node != b.node) return a.node < b.node;
    if (depth[a.protocol.value] != depth[b.protocol.value])
      return depth[a.protocol.value] > depth[b.protocol.value];
    return a.protocol < b.protocol;
  });
  ForwardOrderGroupIndex result;
  result.count = proof.scopes.size();
  result.offsets.reserve(control.units.size() + 1);
  result.groups.reserve(sources.size());
  for (const auto& unit : control.units) {
    result.offsets.push_back(static_cast<std::uint32_t>(result.groups.size()));
    const auto source = SinglePassSource(graph, control, unit);
    auto member = std::lower_bound(sources.begin(), sources.end(), source,
        [](const auto& a, auto b) { return a.node < b; });
    for (; member != sources.end() && member->node == source; ++member) {
      if (result.groups.size() == UINT32_MAX) throw ControlError::kResourceLimit;
      result.groups.push_back({member->protocol.value});
    }
  }
  result.offsets.push_back(static_cast<std::uint32_t>(result.groups.size()));
  return result;
}

void PlaceSinglePassScopes(const analysis::ValueProgram& g, ExceptionControl& c,
                           const SinglePassScopes& proof) {
  using namespace analysis;
  const auto need = [](bool b) {
    if (!b) throw ControlError::kInvalidGraph;
  };
  // The ordinary graph has already been checked. This is a lexical cut,
  // retaining every original unit/arc and every physical natural-loop ID.
  const auto original = c.skeleton.nodes.size();
  std::size_t count = 0;
  for (const auto& s : proof.scopes) {
    count += s.has_value();
  }
  need(count <= UINT32_MAX - original);
  c.iterator_scopes.resize(count);
  std::pmr::memory_resource& memory = *std::pmr::new_delete_resource();
  std::pmr::vector<std::optional<ControlId>> raw(g.phases.size(), {}, &memory);
  for (std::uint32_t n = 0; n < c.units.size(); ++n) {
    if (const auto* p = std::get_if<PhaseControlUnit>(&c.units[n])) {
      const auto r = g.phases[p->block.value].input;
      need(r.value < raw.size() && !raw[r.value]);
      raw[r.value] = ControlId{n};
    }
  }
  std::pmr::vector<std::optional<ControlId>> replacements(original, {},
                                                          &memory);
  std::pmr::vector<std::optional<std::uint32_t>> slots(proof.scopes.size(), {},
                                                       &memory);
  // Exhaustion can itself enter another iterator's close. That unit
  // replaces the physical phase only for its verified incoming edge.
  std::pmr::map<CompletionEdge, std::optional<ControlId>> close_landings(&memory);
  for (const auto& scope : proof.scopes) {
    if (!scope) continue;
    need(scope->continuation.value < raw.size());
    if (!raw[scope->continuation.value]) close_landings.try_emplace(scope->exhausted);
  }
  if (!close_landings.empty()) {
    for (std::uint32_t n = 0; n < c.units.size(); ++n) {
      const auto* close = std::get_if<ProtocolCloseUnit>(&c.units[n]);
      if (!close) continue;
      const auto found = close_landings.find(close->entry);
      if (found == close_landings.end()) continue;
      need(!found->second);
      found->second = ControlId{n};
    }
  }
  std::size_t at = 0;
  for (const auto& scope : proof.scopes)
    if (scope) {
      const auto& s = *scope;
      need(s.entry.value < raw.size() && raw[s.entry.value]);
      const auto entry = *raw[s.entry.value];
      auto landing = raw[s.continuation.value];
      if (!landing) {
        const auto found = close_landings.find(s.exhausted);
        need(found != close_landings.end() && found->second);
        landing = found->second;
      }
      const auto follow = *landing;
      need(!replacements[entry.value]);
      const ControlId wrapper{static_cast<std::uint32_t>(original + at)};
      c.iterator_scopes[at] = {s.protocol, wrapper, entry, follow};
      slots[s.protocol.value] = static_cast<std::uint32_t>(at++);
      replacements[entry.value] = wrapper;
    }
  using Member = std::pair<std::uint32_t, std::uint32_t>;
  std::pmr::vector<Member> members(&memory);
  std::pmr::vector<std::size_t> nesting(count, 0, &memory);
  members.reserve(proof.coverage.size() + c.units.size());
  for (const auto& m : proof.coverage) {
    need(m.node.value < raw.size());
    if (const auto unit = raw[m.node.value]) {
      const auto slot = *slots[m.protocol.value];
      members.emplace_back(unit->value, slot);
      if (const auto wrapper = replacements[unit->value];
          wrapper && wrapper->value != original + slot)
        ++nesting[wrapper->value - original];
    }
  }
  // Synthetic wrappers inherit the original source member. In a forward
  // layout the label can own the exhausted continuation through its next
  // link, even though the decision itself only points to a label transfer.
  std::sort(members.begin(), members.end(), [&](auto a, auto b) {
    return a < b;
  });
  const auto prefix = members.size();
  for (std::uint32_t n = 0; n < original; ++n) {
    std::optional<ControlId> source;
    if (n < c.units.size()) {
      if (const auto* t = std::get_if<TryControlUnit>(&c.units[n])) {
        need(t->region.value < c.regions.size() && c.regions[t->region.value]);
        source = c.regions[t->region.value]->body;
      }
      if (const auto* close = std::get_if<ProtocolCloseUnit>(&c.units[n])) {
        need(close->entry.source.value < raw.size());
        source = raw[close->entry.source.value];
      }
    } else if (const auto* l =
                   std::get_if<LoopControl>(&c.skeleton.nodes[n].synthetic)) {
      need(l->loop.value < c.skeleton.loops.size());
      source = c.skeleton.loops[l->loop.value].body;
    } else if (std::holds_alternative<RegionControl>(c.skeleton.nodes[n].synthetic)) {
      source = ControlId{c.skeleton.nodes[n].block.value};
    }
    if (!source) continue;
    auto m = static_cast<std::size_t>(
        std::lower_bound(members.begin(), members.begin() + prefix,
                         Member{source->value, 0}) -
        members.begin());
    for (; m < prefix && members[m].first == source->value; ++m) {
      const auto slot = members[m].second;
      members.push_back({n, slot});
    }
  }
  // For overlapping activations, original coverage at the inner entry includes
  // its enclosing scopes. Transfer a common tail to the outermost owner first.
  std::sort(members.begin(), members.end(), [&](Member a, Member b) {
    return std::tie(a.first, nesting[a.second], a.second) <
           std::tie(b.first, nesting[b.second], b.second);
  });
  // Move only lexical links removed from the checked tree. An exhaustion edge
  // can reach a join already owned by an enclosing branch. Its physical target
  // stays in SinglePassControl even when the wrapper owns no next statement.
  std::pmr::vector<std::optional<ControlId>> successors(count, {}, &memory);
  std::pmr::vector<ControlId> retired_transfers(&memory);
  // Only a synthetic transfer owned by the exit and landing at the
  // proved continuation can be subsumed by a native iterator operation.
  const auto projected_exit = [&](std::uint32_t n, ExceptionNodeId landing_site) {
    const auto& node = c.skeleton.nodes[n];
    if (node.next) {
      const auto& continuation = c.skeleton.nodes[node.next->value];
      const EdgeId* arc = nullptr;
      std::optional<ControlId> destination;
      if (const auto* loop = std::get_if<LoopTransfer>(&continuation.synthetic)) {
        arc = std::get_if<EdgeId>(&loop->source);
        // An inner break at the end of the outer body resumes its
        // header. Retire the projected jump only on exact target
        // identity below, preserving any intervening continuation.
        const auto& enclosing = c.skeleton.loops[loop->loop.value];
        const auto landing = loop->kind == LoopTransferKind::kContinue ?
            std::optional{enclosing.header} : enclosing.exit;
        if (landing) destination = ControlId{landing->value};
      } else if (const auto* label = std::get_if<RegionTransfer>(&continuation.synthetic)) {
        arc = std::get_if<EdgeId>(&label->source);
        const auto landing = c.skeleton.forward_regions->regions[label->scope.value].target;
        if (landing) destination = ControlId{landing->value};
      }
      if (arc && arc->value < c.arcs.size() && arc->value < c.skeleton.edges.size() &&
          !c.arcs[arc->value].edge && c.skeleton.edges[arc->value].owner == ControlId{n} &&
          c.skeleton.edges[arc->value].placement == EdgePlacement::kNext &&
          destination && landing_site.value < raw.size() && raw[landing_site.value] == destination)
        return true;
    }
    return false;
  };
  for (const auto [n, s] : members) {
    auto& node = c.skeleton.nodes[n];
    const auto follow = c.iterator_scopes[s].continuation;
    const auto cut = [&](std::optional<ControlId>& p) {
      if (p == follow) {
        successors[s] = follow;
        p.reset();
      }
    };
    // Exhaustion can leave a protected region through a control-only
    // port. Use the certified successor identity even when the arm falls
    // through. A phase with a source operation cannot serve as that port.
    const auto& activation = *proof.scopes[c.iterator_scopes[s].protocol.value];
    if (activation.decision_commit.value < raw.size() &&
        raw[activation.decision_commit.value] == ControlId{n} && node.arms) {
      const auto& block = g.blocks[std::get<PhaseControlUnit>(c.units[n]).block.value];
      for (std::uint32_t i = 0; i < block.edge_count; ++i) {
        const auto& edge = g.edges[block.first_edge.value + i];
        if (edge.successor != activation.exhausted.successor ||
            g.phases[edge.source.value].input != activation.exhausted.source) continue;
        if (edge.kind != FlowEdgeKind::kTaken && edge.kind != FlowEdgeKind::kFallthrough) continue;
        const auto arm = edge.kind == FlowEdgeKind::kTaken ? node.arms->taken : node.arms->fallthrough;
        const auto port = arm ? arm : node.next;
        if (!port || port->value >= c.units.size()) continue;
        const auto* exit = std::get_if<TryExitUnit>(&c.units[port->value]);
        if (exit && g.phases[exit->target.value].input == activation.continuation &&
            projected_exit(port->value, activation.continuation)) {
          auto& jump = c.skeleton.nodes[port->value].next;
          retired_transfers.push_back(*jump);
          jump.reset();
        }
      }
    }
    cut(node.next);
    if (node.arms) {
      cut(node.arms->taken);
      cut(node.arms->fallthrough);
    }
    if (n < c.units.size())
      if (const auto* close = std::get_if<ProtocolCloseUnit>(&c.units[n]);
          close && close->protocol == c.iterator_scopes[s].protocol &&
          close->pending.kind == PendingCompletionKind::kBreak) {
        const auto& scope = *proof.scopes[close->protocol.value];
        if (const auto* target =
                std::get_if<ExceptionNodeId>(&close->pending.target);
            target && (*target == scope.exit || *target == scope.continuation)) {
          // The native break at this close supplies the transfer. Keep the
          // physical loop port and all projected arcs as provenance only if
          // the checked close arc and the logical exit have the same target.
          if (projected_exit(n, *target)) retired_transfers.push_back(*node.next);
          node.next.reset();
        }
      }
  }
  PlaceSinglePassSuccess(g, c, proof, raw, retired_transfers);
  const auto replace = [&](std::optional<ControlId>& id) {
    if (id && id->value < replacements.size() && replacements[id->value])
      id = replacements[id->value];
  };
  for (auto& node : c.skeleton.nodes) {
    replace(node.next);
    if (node.arms) {
      replace(node.arms->taken);
      replace(node.arms->fallthrough);
    }
    if (node.decision) {
      auto id = std::optional{node.decision->evaluate};
      replace(id);
      node.decision->evaluate = *id;
      id = node.decision->join;
      replace(id);
      node.decision->join = *id;
      replace(node.decision->predicate);
    }
  }
  auto entry = std::optional{c.skeleton.entry};
  replace(entry);
  c.skeleton.entry = *entry;
  for (auto& loop : c.skeleton.loops) {
    need(!replacements[loop.header.value]);
    entry = loop.body;
    replace(entry);
    loop.body = *entry;
  }
  for (auto& region : c.regions)
    if (region) {
      entry = region->body;
      replace(entry);
      region->body = *entry;
      entry = region->handler;
      replace(entry);
      region->handler = *entry;
    }
  if (!retired_transfers.empty()) {
    auto& inactive = c.inactive_controls;
    const auto previous_capacity = inactive.capacity();
    const auto size = inactive.size() + retired_transfers.size();
    if (size > previous_capacity) {
      inactive.reserve(size);
    }
    inactive.insert(inactive.end(), retired_transfers.begin(), retired_transfers.end());
  }
  c.skeleton.nodes.reserve(original + count);
  for (std::size_t i = 0; i < c.iterator_scopes.size(); ++i) {
    const auto& s = c.iterator_scopes[i];
    replace(successors[i]);
    c.skeleton.nodes.push_back(
        {{}, {}, successors[i], IteratorScopeControl{s.protocol}, {}});
  }
}
}  // namespace abcd::source
