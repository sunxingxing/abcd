// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <memory_resource>
#include <tuple>

#include "../analysis/idf_scratch.h"
#include "for_of_scope.h"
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
    std::pmr::vector<ControlId>& retired, ControlQuota& quota) {
  auto& skeleton = control.skeleton;
  if (skeleton.loops.empty()) return;
  std::pmr::vector<std::optional<SinglePassSuccess>> moved(retired.get_allocator().resource());
  for (const auto& scope : proof.scopes) {
    quota.Work();
    if (!scope || !raw[scope->decision_commit.value] || !raw[scope->body.value]) continue;
    const auto decision = *raw[scope->decision_commit.value];
    const auto body = *raw[scope->body.value];
    const auto& node = skeleton.nodes[decision.value];
    if (!node.arms || node.decision) continue;
    for (auto arm : {node.arms->taken, node.arms->fallthrough}) {
      quota.Work();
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
    quota.Work();
    const auto* transfer = std::get_if<LoopTransfer>(&skeleton.nodes[n].synthetic);
    if (!transfer || transfer->kind != LoopTransferKind::kBreak) continue;
    auto& candidate = moved[transfer->loop.value];
    if (candidate && candidate->transfer != ControlId{n}) candidate->shared_exit = true;
  }
  for (std::size_t l = 0; l < moved.size(); ++l) {
    quota.Work();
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

void PlaceSinglePassScopes(const analysis::ValueProgram& g, ExceptionControl& c,
                           const SinglePassScopes& proof, ControlQuota& q) {
  using namespace analysis;
  // Bound sparse lexical incidences before growing their ordered index.
  constexpr std::size_t kScopeIncidencesPerNode = 8;
  const auto need = [](bool b) {
    if (!b) throw ControlError::kInvalidGraph;
  };
  // The ordinary graph has already been checked. This is a lexical cut,
  // retaining every original unit/arc and every physical natural-loop ID.
  const auto original = c.skeleton.nodes.size();
  std::size_t count = 0;
  for (const auto& s : proof.scopes) {
    q.Work();
    count += s.has_value();
  }
  need(count <= UINT32_MAX - original);
  q.Size(c.iterator_scopes, count);
  detail::IdfScratch memory(q.Remaining().bytes);
  std::pmr::vector<std::optional<ControlId>> raw(g.phases.size(), {}, &memory);
  for (std::uint32_t n = 0; n < c.units.size(); ++n) {
    q.Work();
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
  std::size_t at = 0;
  for (const auto& scope : proof.scopes)
    if (scope) {
      q.Work();
      const auto& s = *scope;
      need(s.entry.value < raw.size() && raw[s.entry.value] &&
           s.continuation.value < raw.size() && raw[s.continuation.value]);
      const auto entry = *raw[s.entry.value],
                 follow = *raw[s.continuation.value];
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
    q.Work();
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
    q.Work();
    return a < b;
  });
  const auto prefix = members.size();
  for (std::uint32_t n = 0; n < original; ++n) {
    q.Work();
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
      q.Work();
      if (members.size() >
          kScopeIncidencesPerNode * (g.phases.size() + c.units.size() + 1))
        throw ControlError::kResourceLimit;
      const auto slot = members[m].second;
      members.push_back({n, slot});
    }
  }
  // For overlapping activations, original coverage at the inner entry includes
  // its enclosing scopes. Transfer a common tail to the outermost owner first.
  std::sort(members.begin(), members.end(), [&](Member a, Member b) {
    q.Work();
    return std::tie(a.first, nesting[a.second], a.second) <
           std::tie(b.first, nesting[b.second], b.second);
  });
  // Move only lexical links removed from the checked tree. An exhaustion edge
  // can reach a join already owned by an enclosing branch. Its physical target
  // stays in SinglePassControl even when the wrapper owns no next statement.
  std::pmr::vector<std::optional<ControlId>> successors(count, {}, &memory);
  std::pmr::vector<ControlId> retired_breaks(&memory);
  for (const auto [n, s] : members) {
    q.Work();
    auto& node = c.skeleton.nodes[n];
    const auto follow = c.iterator_scopes[s].continuation;
    const auto cut = [&](std::optional<ControlId>& p) {
      if (p == follow) {
        successors[s] = follow;
        p.reset();
      }
    };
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
          if (node.next) {
            const auto& continuation = c.skeleton.nodes[node.next->value];
            const auto* transfer = std::get_if<LoopTransfer>(&continuation.synthetic);
            if (transfer && transfer->kind == LoopTransferKind::kBreak) {
              const auto* arc = std::get_if<EdgeId>(&transfer->source);
              const auto exit = c.skeleton.loops[transfer->loop.value].exit;
              if (arc && arc->value < c.arcs.size() && arc->value < c.skeleton.edges.size() &&
                  !c.arcs[arc->value].edge && c.skeleton.edges[arc->value].owner == ControlId{n} &&
                  c.skeleton.edges[arc->value].placement == EdgePlacement::kNext &&
                  exit && target->value < raw.size() && raw[target->value] == ControlId{exit->value})
                retired_breaks.push_back(*node.next);
            }
          }
          node.next.reset();
        }
      }
  }
  PlaceSinglePassSuccess(g, c, proof, raw, retired_breaks, q);
  const auto replace = [&](std::optional<ControlId>& id) {
    if (id && id->value < replacements.size() && replacements[id->value])
      id = replacements[id->value];
  };
  for (auto& node : c.skeleton.nodes) {
    q.Work();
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
    q.Work();
    need(!replacements[loop.header.value]);
    entry = loop.body;
    replace(entry);
    loop.body = *entry;
  }
  for (auto& region : c.regions)
    if (region) {
      q.Work();
      entry = region->body;
      replace(entry);
      region->body = *entry;
      entry = region->handler;
      replace(entry);
      region->handler = *entry;
    }
  q.Admit(memory.Peak(), 1);
  if (!retired_breaks.empty()) {
    auto& inactive = c.inactive_controls;
    const auto previous_capacity = inactive.capacity();
    q.Work(inactive.size() + retired_breaks.size());
    const auto size = inactive.size() + retired_breaks.size();
    if (size > previous_capacity) {
      q.Admit(size, sizeof(ControlId));
      inactive.reserve(size);
      q.Admit(inactive.capacity() - size, sizeof(ControlId));
      c.allocated_bytes += (inactive.capacity() - previous_capacity) * sizeof(ControlId);
    }
    inactive.insert(inactive.end(), retired_breaks.begin(), retired_breaks.end());
  }
  q.Admit(original + count, sizeof(ControlNode));
  c.skeleton.nodes.reserve(original + count);
  q.Admit(c.skeleton.nodes.capacity() - original - count, sizeof(ControlNode));
  for (std::size_t i = 0; i < c.iterator_scopes.size(); ++i) {
    q.Work();
    const auto& s = c.iterator_scopes[i];
    replace(successors[i]);
    c.skeleton.nodes.push_back(
        {{}, {}, successors[i], IteratorScopeControl{s.protocol}, {}});
  }
  c.allocated_bytes += c.skeleton.nodes.capacity() * sizeof(ControlNode) +
                       c.iterator_scopes.capacity() * sizeof(SinglePassControl);
}
}  // namespace abcd::source
