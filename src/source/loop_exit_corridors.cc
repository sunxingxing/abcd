// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "control_skeleton.h"

#include <algorithm>
#include <iterator>

namespace abcd::source {
namespace {
struct Interval {
  std::size_t begin = 0, end = 0;
};
struct Visit {
  LoopId loop;
  bool leave;
};
struct ExitEntries {
  std::optional<LoopId> crossing;
  std::optional<LoopId> source;
  bool shared = false;
};
// A natural loop on an exit-only arm need not share the enclosing backedge.
// Record newly established enclosing headers so the first corridor pass can
// also place the child's normal continuation within its proved activation.
std::vector<bool> RefineIteratorLoopParents(ControlLoopLayout& layout,
    std::size_t node_count, std::span<const LoopExitConstraint> constraints) {
  if (layout.iterator_entries.empty() || layout.iterator_body_scopes.empty()) return {};
  const auto dominates = [&](LoopId outer, LoopId inner) {
    const auto& a = layout.loops[outer.value];
    const auto& b = layout.loops[inner.value];
    return a.dominance_begin && a.dominance_begin < b.dominance_begin &&
        b.dominance_end <= a.dominance_end;
  };
  std::vector<std::optional<LoopId>> parents(layout.loops.size());
  // Each original acquisition indexes its containing body certificates.
  // Require the repeat header to remain in that body as well. Strict
  // dominance preserves the entry obligation and makes refinements acyclic.
  const auto& entries = layout.iterator_entries;
  for (auto next = entries.begin(); next != entries.end();) {
    const auto first_entry = next++;
    const auto& entry = *first_entry;
    while (next != entries.end() && next->acquisition == entry.acquisition) ++next;
    // The acquisition must identify just one wrapper. Review its body
    // memberships only once even when the projection has competing entries.
    if (next - first_entry != 1) continue;
    if (entry.header.value >= layout.owners.size()) throw ControlError::kInvalidGraph;
    const auto child = layout.owners[entry.header.value];
    if (!child || layout.loops[child->value].header != entry.header) continue;
    const auto existing = layout.loops[child->value].parent;
    const auto first = std::ranges::lower_bound(layout.iterator_body_scopes, entry.acquisition,
        {}, &IteratorBodyScope::node);
    auto& parent = parents[child->value];
    for (auto row = first; row != layout.iterator_body_scopes.end() && row->node == entry.acquisition; ++row) {
      if (row->header.value >= layout.owners.size()) throw ControlError::kInvalidGraph;
      const auto outer = layout.owners[row->header.value];
      if (!outer || layout.loops[outer->value].header != row->header || !dominates(*outer, *child) ||
          (existing && !dominates(*existing, *outer)) ||
          (parent && !dominates(*parent, *outer))) continue;
      if (std::ranges::binary_search(layout.iterator_body_scopes, IteratorBodyScope{entry.header, row->header}))
        parent = outer;
    }
  }
  // An ordinary loop on an exit-only arm can finish before the iterator
  // closes without ever reaching its backedge. Require a certified body
  // header and strict dominance. Only complete exhaustion evidence lets
  // us distinguish an ordinary loop from another native iterator here.
  if (layout.complete_iterator_exhaustions && !constraints.empty() &&
      layout.loops.size() > constraints.size()) {
    std::vector<bool> native(layout.loops.size());
    for (const auto& cut : constraints) {
      if (cut.header.value >= layout.owners.size()) throw ControlError::kInvalidGraph;
      const auto id = layout.owners[cut.header.value];
      if (!id || layout.loops[id->value].header != cut.header) throw ControlError::kInvalidGraph;
      native[id->value] = true;
    }
    for (std::uint32_t i = 0; i < layout.loops.size(); ++i) {
      const auto& loop = layout.loops[i];
      if (native[i] || loop.parent || parents[i]) continue;
      const auto first = std::ranges::lower_bound(layout.iterator_body_scopes, loop.header,
          {}, &IteratorBodyScope::node);
      for (auto row = first; row != layout.iterator_body_scopes.end() && row->node == loop.header; ++row) {
        if (row->header.value >= layout.owners.size()) throw ControlError::kInvalidGraph;
        const auto outer = layout.owners[row->header.value];
        if (!outer || !native[outer->value] || layout.loops[outer->value].header != row->header ||
            !dominates(*outer, LoopId{i})) continue;
        if (!parents[i] || dominates(*parents[i], *outer)) parents[i] = outer;
      }
    }
  }
  std::vector<bool> refined;
  for (std::size_t i = 0; i < parents.size(); ++i) {
    if (!parents[i]) continue;
    if (refined.empty()) refined.resize(node_count);
    refined[layout.loops[parents[i]->value].header.value] = true;
    layout.loops[i].parent = parents[i];
  }
  if (!refined.empty()) (void)OrderLoopParents(layout);
  return refined;
}
}  // namespace

void ExtendLoopExitCorridors(ControlGraphView graph,
                             std::span<const ControlNodeId> entries,
                             ControlLoopLayout& loops, std::span<const LoopExitConstraint> constraints,
                             std::span<const std::optional<EnclosingLoopExit>> enclosing_exits,
                             std::vector<std::optional<LoopId>>* narrower_owners,
                             std::optional<ControlNodeId> required_loop,
                             std::span<const ControlScopeDemand> scopes) {
  const auto& boundary = loops.boundary;
  if (!enclosing_exits.empty() && enclosing_exits.size() != graph.ArcCount())
    throw ControlError::kInvalidGraph;
  const auto refined = enclosing_exits.empty() ? RefineIteratorLoopParents(loops, graph.NodeCount(), constraints)
                                                : std::vector<bool>{};
  // A natural loop contains nodes on backedge paths, not necessarily the
  // code between a side exit and its shared destination. Absorb
  // only exit arms whose incoming edges all belong to this lexical loop;
  // never move code across an external join, independent entry or sibling/child
  // loop. Private abrupt corridors can be
  // lexical early returns/throws; normal zero-arc ports must stay outside.
  // Only ancestor-owned or unowned corridors can enter this lexical loop.
  // No CFG edges change.
  // O(V+E+L), each newly owned node queues each outgoing edge once.
  std::vector<std::size_t> incoming, exits;
  std::vector<std::size_t> remaining;
  std::vector<std::optional<LoopId>> candidate;
  std::vector<bool> mixed;
  std::vector<bool> root;
  std::vector<bool> abrupt;
  std::vector<bool> preserving;
  std::vector<std::optional<ControlNodeId>> predecessor;
  std::vector<ControlNodeId> terminals;
  std::vector<ControlArcId> pending;
  std::vector<std::optional<ControlArcId>> seeds, next;
  std::vector<std::optional<LoopId>> children, sibling;
  std::vector<Interval> intervals;
  std::vector<Visit> visits;
  incoming.resize(graph.NodeCount());
  remaining.resize(graph.NodeCount());
  candidate.resize(graph.NodeCount());
  mixed.resize(graph.NodeCount());
  root.resize(graph.NodeCount());
  abrupt.resize(graph.NodeCount());
  preserving.resize(graph.NodeCount());
  predecessor.resize(graph.NodeCount());
  terminals.resize(graph.NodeCount());
  exits.resize(loops.loops.size());
  pending.resize(graph.ArcCount() * 2);
  const auto loop_count = loops.loops.size();
  seeds.resize(loop_count);
  next.resize(graph.ArcCount());
  children.resize(loop_count + 1);
  sibling.resize(loop_count);
  intervals.resize(loop_count);
  visits.resize(loop_count * 2);
  for (std::uint32_t i = 0; i < loop_count; ++i) {
    const auto parent = loops.loops[i].parent;
    if (parent && (parent->value <= i || parent->value >= loop_count))
      throw ControlError::kInvalidGraph;
    const auto p = parent ? parent->value : loop_count;
    sibling[i] = children[p];
    children[p] = LoopId{i};
  }
  std::size_t size = 0, stamp = 0;
  for (auto root_loop = children[loop_count]; root_loop;
       root_loop = sibling[root_loop->value])
    visits[size++] = {*root_loop, false};
  while (size) {
    const auto visit = visits[--size];
    auto& interval = intervals[visit.loop.value];
    if (visit.leave) {
      interval.end = stamp;
      continue;
    }
    interval.begin = stamp++;
    visits[size++] = {visit.loop, true};
    for (auto child = children[visit.loop.value]; child;
         child = sibling[child->value])
      visits[size++] = {*child, false};
  }
  const auto encloses = [&](LoopId outer, LoopId inner) {
    const auto& interval = intervals[outer.value];
    const auto begin = intervals[inner.value].begin;
    return interval.begin <= begin && begin < interval.end;
  };
  const auto adoptable = [&](LoopId loop, std::optional<LoopId> owner) {
    return !owner || (*owner != loop && encloses(*owner, loop));
  };
  // A sibling header is an exit destination even though its independently
  // owned loop cannot become part of this corridor.
  const auto leaves_scope = [&](LoopId loop, std::optional<LoopId> owner) {
    return !owner || !encloses(loop, *owner);
  };
  std::vector<std::optional<LoopId>> body_scopes;
  if ((!refined.empty() || !enclosing_exits.empty()) && !loops.iterator_body_scopes.empty()) {
    // Reparenting can change LoopIds. Resolve original body headers against
    // the current forest. Only compatible enclosing activations can refine
    // the owner; the complete predecessor census below still applies.
    std::vector<std::optional<LoopId>> body_headers(graph.NodeCount());
    std::vector<bool> conflicting(graph.NodeCount());
    body_scopes.resize(graph.NodeCount());
    for (std::uint32_t l = 0; l < loop_count; ++l) body_headers[loops.loops[l].header.value] = LoopId{l};
    for (const auto membership : loops.iterator_body_scopes) {
      if (membership.header.value >= body_headers.size() || membership.node.value >= body_scopes.size())
        throw ControlError::kInvalidGraph;
      if (!refined.empty() && !refined[membership.header.value]) continue;
      const auto scope = body_headers[membership.header.value];
      if (!scope || conflicting[membership.node.value]) continue;
      auto& current = body_scopes[membership.node.value];
      if (!current || encloses(*current, *scope)) current = scope;
      else if (!encloses(*scope, *current)) {
        current.reset();
        conflicting[membership.node.value] = true;
      }
    }
  }
  const auto required_body = [&](ControlNodeId node) {
    return body_scopes.empty() ? std::nullopt : body_scopes[node.value];
  };
  const auto exit_scope = [&](ControlArcId id, ControlNodeId source) {
    const auto owner = loops.owners[source.value];
    if (!body_scopes.empty()) {
      const auto target = graph.Arc(id).target;
      if (const auto required = required_body(target);
          owner && required && encloses(*required, *owner) && adoptable(*required, loops.owners[target.value]))
        return required;
    }
    if (!enclosing_exits.empty()) {
      // A child loop can leave both itself and its lexical parent. Count the
      // crossing at the outer exit until this source obtains a new owner.
      const auto& exit = enclosing_exits[id.value];
      if (exit && exit->source == owner) return exit->owner;
    }
    return owner;
  };
  for (const auto entry : entries) {
    root[entry.value] = true;
  }
  std::vector<std::optional<ControlArcId>> forced;
  std::vector<std::optional<std::size_t>> constrained_sources;
  std::vector<std::optional<LoopId>> headers;
  if (!constraints.empty()) {
    forced.resize(loop_count); constrained_sources.resize(graph.NodeCount());
    headers.resize(graph.NodeCount());
    for (std::uint32_t l = 0; l < loop_count; ++l) { headers[loops.loops[l].header.value] = LoopId{l}; }
  }
  for (std::size_t c = 0; c < constraints.size(); ++c) {
    const auto& cut = constraints[c];
    if (cut.source.value >= graph.NodeCount() || cut.header.value >= headers.size() ||
        !headers[cut.header.value] || constrained_sources[cut.source.value]) throw ControlError::kInvalidGraph;
    constrained_sources[cut.source.value] = c;
  }
  const auto acquisition_loop = [&](ControlNodeId target) -> std::optional<LoopId> {
    const auto& entries = loops.iterator_entries;
    const auto entry = std::ranges::lower_bound(entries, target, [&](ControlNodeId a, ControlNodeId b) {
      return a < b;
    }, &IteratorLoopEntry::acquisition);
    if (entry == entries.end() || entry->acquisition != target ||
        (std::next(entry) != entries.end() && std::next(entry)->acquisition == target)) return {};
    if (entry->header.value >= loops.owners.size()) throw ControlError::kInvalidGraph;
    const auto child = loops.owners[entry->header.value];
    return child && loops.loops[child->value].header == entry->header ? child : std::nullopt;
  };
  std::size_t count = 0;
  const bool projected = graph.Kind() == ControlViewKind::kProjection;
  for (std::uint32_t e = 0; e < graph.ArcCount(); ++e) {
    const ControlArcId id{e};
    const auto edge = graph.Arc(id);
    ++incoming[edge.target.value];
    predecessor[edge.target.value] = edge.source;
    // This continuation begins after a native close. Even a uniquely reached
    // terminal tail must stay outside the loop whose exit invokes close.
    if (projected && graph.Node(edge.source).completion == ControlCompletion::kAfterClose)
      root[edge.target.value] = true;
    const auto owner = exit_scope(id, edge.source);
    const auto target = loops.owners[edge.target.value];
    // A routed try transfer crosses an independent lexical entry. Reopening
    // its continuation during convergence can give it two statement owners.
    if (loops.ordinary_exception_projection && graph.Node(edge.source).try_transfer) {
      const auto source = loops.owners[edge.source.value];
      if (source && leaves_scope(*source, target)) root[edge.target.value] = true;
    }
    if (!constrained_sources.empty()) if (const auto c = constrained_sources[edge.source.value]) {
      const auto& cut = constraints[*c];
      if (edge.kind == cut.kind) {
        const auto loop = *headers[cut.header.value];
        // The certificate names the loop that owns the original test. Its
        // edge may also leave an enclosing loop. The wider crossing owner
        // accounts for that exit below, without changing the test's owner.
        if (loops.owners[edge.source.value] != loop || (target && encloses(loop, *target)) || forced[loop.value])
          throw ControlError::kLoopExits;
        forced[loop.value] = id;
      }
    }
    if (owner && leaves_scope(*owner, target)) {
      ++exits[owner->value];
      next[e] = seeds[owner->value];
      seeds[owner->value] = id;
    }
  }
  for (const auto& cut : constraints) {
    if (!forced[headers[cut.header.value]->value]) throw ControlError::kLoopExits;
  }
  // Summarize private linear terminal arms once, backwards. A shared join,
  // root, branch, or normal region port stops the summary. No per-loop walks.
  std::vector<std::optional<LoopId>> suspension_loops;
  if (!loops.yield_exits.empty()) {
    suspension_loops.resize(graph.NodeCount());
    for (const auto& route : loops.yield_exits) {
      if (route.terminal.value >= graph.NodeCount() || route.suspension.value >= graph.NodeCount())
        throw ControlError::kInvalidGraph;
      suspension_loops[route.terminal.value] = loops.owners[route.suspension.value];
    }
  }
  // An earlier closure outside all natural loops needs its declaration in
  // the enclosing activation. Preserve the entire private terminal corridor
  // leading to that declaration, just as for a non-movable completion.
  for (const auto& demand : scopes) {
    const auto declaration = demand.declaration.value;
    const auto capture = demand.capture.value;
    if (declaration >= graph.NodeCount() || capture >= graph.NodeCount()) throw ControlError::kInvalidGraph;
    if (!loops.owners[declaration] && !loops.owners[capture] && declaration != capture)
      preserving[declaration] = true;
  }
  std::size_t terminal_count = 0;
  for (std::uint32_t b = 0; b < graph.NodeCount(); ++b) {
    const auto& node = graph.Node({b});
    if (!root[b] && incoming[b] == 1 && node.arc_count == 0 &&
        node.termination == ControlTermination::kAbrupt) {
      abrupt[b] = true;
      preserving[b] = preserving[b] || node.completion == ControlCompletion::kPreserving;
      terminals[terminal_count++] = {b};
    }
  }
  for (std::size_t first = 0; first < terminal_count; ++first) {
    const auto parent = predecessor[terminals[first].value];
    if (!parent || root[parent->value] || incoming[parent->value] != 1 ||
        abrupt[parent->value] || graph.Node(*parent).arc_count != 1) continue;
    abrupt[parent->value] = true;
    preserving[parent->value] = preserving[parent->value] || preserving[terminals[first].value];
    if (!suspension_loops.empty() && !suspension_loops[parent->value])
      suspension_loops[parent->value] = suspension_loops[terminals[first].value];
    terminals[terminal_count++] = *parent;
  }
  // An internal join becomes eligible only after every real predecessor has
  // arrived from one owner. External roots/edges and mixed owners cannot be
  // swallowed. Each admitted node queues its adjacency once, including diamonds.
  for (std::size_t b = 0; b < incoming.size(); ++b) {
    remaining[b] = incoming[b];
  }
  const auto private_step = [&](ControlNodeId block) {
    if (incoming[block.value] != 1 || root[block.value] || preserving[block.value]) return false;
    const auto node = graph.Node(block);
    return node.arc_count == 1 && !node.acquires_iterator;
  };
  std::vector<std::optional<ControlNodeId>> corridor_joins;
  const auto index_corridor_joins = [&] {
    corridor_joins.resize(graph.NodeCount());
    for (std::uint32_t e = 0; e < graph.ArcCount(); ++e) {
      const auto edge = graph.Arc({e});
      if (incoming[edge.target.value] < 2) continue;
      // Walk disjoint chains backwards from their first multi-entry node.
      for (auto block = std::optional{edge.source}; block && private_step(*block);
           block = predecessor[block->value]) {
        corridor_joins[block->value] = edge.target;
      }
    }
  };
  // The nested retry derives the continuation from the remaining original
  // edge destinations as ownership grows, including a join entered by more
  // than one current exit. Tag destinations by loop instead of rescanning its
  // exiting paths; newly admitted nodes still queue each adjacency once.
  std::vector<std::optional<LoopId>> exit_destinations;
  if (!enclosing_exits.empty()) exit_destinations.resize(graph.NodeCount());
  std::vector<ExitEntries> exit_entries;
  if (!enclosing_exits.empty()) exit_entries.resize(graph.NodeCount());
  bool has_narrower_owner = false;
  // An independent entry or a normal exit port must stay in the enclosing
  // scope. In particular a try-exit port resumes at the wrapper's successor.
  const auto follows_cleanup = [&](LoopId loop, ControlNodeId target) {
    return preserving[target.value] && (suspension_loops.empty() || !suspension_loops[target.value] ||
        !encloses(loop, *suspension_loops[target.value]));
  };
  const auto requires_continuation = [&](LoopId loop, ControlNodeId target) {
    const auto node = graph.Node(target);
    return root[target.value] || follows_cleanup(loop, target) ||
        (!node.arc_count && node.termination != ControlTermination::kAbrupt);
  };
  // Child-before-parent prevents an outer pass from claiming a corridor first
  // and then replaying it once per nested loop. Each node changes owner once.
  for (std::uint32_t l = 0; l < loop_count; ++l) {
    const LoopId loop{l};
    const auto begin = count;
    // Retain one whole normal continuation before considering private abrupt
    // arms. Other exits can converge on it through a loop-owned shared corridor.
    // A typed preserving completion must remain following the cleanup loop;
    // header/latch shape and arc order cannot identify that semantic role.
    // Otherwise stable arc order chooses layout only. Absorb private abrupt
    // arm instead. Never split the retained arm at its empty phased Commit.
    std::optional<ControlArcId> following;
    bool following_preserving = false, following_abrupt = false;
    std::optional<ControlArcId> shared;
    bool needs_continuation = false;
    bool competing_shared_destinations = false;
    for (auto seed = seeds[l]; seed; seed = next[seed->value]) {
      if (!forced.empty() && forced[l] && seed != forced[l]) continue;
      const auto edge = graph.Arc(*seed);
      if (!exit_entries.empty()) {
        needs_continuation |= requires_continuation(loop, edge.target);
        auto& arrivals = exit_entries[edge.target.value];
        const auto source = loops.owners[edge.source.value];
        if (arrivals.crossing != loop) arrivals = {loop, source};
        // Separate protected entries may inherit the same loop. Prefer
        // their shared target over absorbing it into one lexical arm.
        else if (!arrivals.shared && (arrivals.source != source || (projected && entries.size() > 1))) {
          if (shared) competing_shared_destinations = true;
          else shared = seed;
          arrivals.shared = true;
        }
      }
      const bool preserve = follows_cleanup(loop, edge.target);
      // Prefer to keep the certified RETURN arm inside the suspension
      // loop even when its cleanup branches. This only breaks layout ties.
      const bool terminal = abrupt[edge.target.value] ||
          (edge.kind == analysis::FlowEdgeKind::kFallthrough && graph.Node(edge.source).yield_return_test);
      if (!following || (preserve && !following_preserving) ||
          (preserve == following_preserving && ((!terminal && following_abrupt) ||
           (terminal == following_abrupt && seed->value < following->value)))) {
        following = seed; following_preserving = preserve; following_abrupt = terminal;
      }
    }
    // An ordinary loop can end before the next native acquisition. Its
    // optional exit corridor must keep that acquisition with the next
    // wrapper. A proved exhaustion edge fixes the current native loop's
    // boundary instead: an acquisition on another arm may execute inside it
    // before the current iterator is closed. Keep verifying those original
    // arms and transfers under the fixed boundary.
    const auto fixed_exit = forced.empty() ? std::optional<ControlArcId>{} : forced[l];
    auto retained_exit = fixed_exit;
    // An original destination of exits from different nested scopes is a
    // candidate continuation of their common crossing. Keep its boundary
    // while admitting private arms, including arms that return early. The
    // remaining exits and original edges still have to agree with this layout.
    // A shared destination may instead be an early return reached both
    // through and around a child loop. When another continuation is required,
    // let the full arrival census decide whether this join belongs inside.
    // Delay one arrival until the other corridors drain. If distinct
    // destinations remain, the join may itself lead into another child.
    // Its final arrival must then pass the same full predecessor census.
    std::optional<ControlArcId> deferred;
    if (!retained_exit && shared && !competing_shared_destinations && !following_preserving &&
        !needs_continuation) {
      if (graph.Node(graph.Arc(*shared).target).arc_count && loops.loops[l].header != required_loop)
        deferred = shared;
      else
        retained_exit = shared;
    }
    if (retained_exit) following = retained_exit;
    // A cell lifetime witness can require an exit corridor to stay inside
    // its loop activation. Drop the elective boundary only. The same arrival
    // census still bars external entries and the typed completion gates still
    // govern which prefixes can enter the loop.
    const bool extend_required_scope = loops.loops[l].header == required_loop &&
        !retained_exit && !following_preserving;
    const bool derive_follow = !extend_required_scope && !exit_destinations.empty() &&
        !following_preserving && !retained_exit;
    // A retained shared exit can still expose a second continuation in an
    // intermediate loop. Preserve the original arrivals for that case too.
    const bool track_source_scope = !exit_entries.empty() && !projected && narrower_owners;
    std::size_t destinations = 0;
    const auto enqueue = [&](ControlArcId id) {
      if (derive_follow) {
        const auto edge = graph.Arc(id);
        if (exit_scope(id, edge.source) != loop ||
            !leaves_scope(loop, loops.owners[edge.target.value])) return;
        auto& destination = exit_destinations[edge.target.value];
        if (destination != loop) {
          destination = loop;
          ++destinations;
        }
      }
      if (id != deferred) pending[count++] = id;
    };
    for (auto seed = seeds[l]; seed; seed = next[seed->value]) {
      // Distinct preserving exits remain distinct continuations. Let the
      // shared region builder handle/refuse multiple exits; never absorb one
      // into the loop just because another preserving arm sorts first.
      const auto target = graph.Arc(*seed).target;
      if (!derive_follow && (follows_cleanup(loop, target) ||
          (!extend_required_scope && seed == following && required_body(target) != loop))) continue;
      enqueue(*seed);
    }
    for (std::size_t first = begin; first < count || deferred; ++first) {
      if (first == count) {
        pending[count++] = *deferred;
        deferred.reset();
      }
      // Leave the shared destination in its owner once all remaining normal
      // exits agree. Every absorbed prefix must still pass the same complete
      // incoming-edge census; a foreign entry keeps its original owner.
      if (derive_follow && destinations < 2) break;
      const auto id = pending[first];
      const auto edge = graph.Arc(id);
      const auto owner = exit_scope(id, edge.source);
      const auto target = edge.target;
      const auto& node = graph.Node(target);
      const auto acquired = node.acquires_iterator ? acquisition_loop(target) : std::nullopt;
      const auto acquisition_parent = acquired ? loops.loops[acquired->value].parent : std::nullopt;
      // Exhaustion can be counted at an enclosing crossing. Its retained
      // destination still distinguishes a private side exit in this loop.
      if (owner != loop ||
          (!fixed_exit && exits[l] < 2 && !extend_required_scope && required_body(target) != loop) ||
          (extend_required_scope && node.completion != ControlCompletion::kOrdinary) ||
          !adoptable(loop, loops.owners[target.value]) || requires_continuation(loop, target) ||
          // Keep an acquisition with its wrapper's known enclosing
          // activation. A fixed exhaustion does not reparent a sibling.
          (node.acquires_iterator && (acquisition_parent ? acquisition_parent != loop : !fixed_exit)) ||
          (retained_exit && graph.Arc(*retained_exit).target == target))
        continue;
      const auto origin = loops.owners[edge.source.value];
      const auto source_scope = [&] {
        // An adopted prefix can carry its proved narrower scope onward.
        // Its actual owner stays unchanged until the plan needs refinement.
        if (origin == loop && candidate[edge.source.value] == loop && remaining[edge.source.value] == 0)
          return exit_entries[edge.source.value].source;
        return origin;
      };
      if (derive_follow && candidate[target.value] != loop) {
        // A child can stop before a join the parent can later prove. Its
        // partial arrival count provides no evidence for the parent's claim.
        candidate[target.value] = loop;
        remaining[target.value] = incoming[target.value];
        mixed[target.value] = false;
        if (track_source_scope) exit_entries[target.value] = {loop, source_scope()};
      } else if (!candidate[target.value]) {
        candidate[target.value] = loop;
        if (track_source_scope) exit_entries[target.value] = {loop, source_scope()};
      } else if (candidate[target.value] != loop) mixed[target.value] = true;
      else if (track_source_scope && exit_entries[target.value].source != source_scope())
        exit_entries[target.value].source.reset();
      if (remaining[target.value] == 0) throw ControlError::kInvalidGraph;
      --remaining[target.value];
      if (remaining[target.value] != 0 || mixed[target.value]) continue;
      if (derive_follow && graph.Kind() == ControlViewKind::kNormal &&
          abrupt[target.value] && origin && *origin != loop) {
        // An absorbed private return or throw has no continuation into the
        // enclosing loop. Keep its complete single-entry chain in the
        // source's own loop, so it cannot become an intermediate loop exit.
        // Normal control proves direct completion. Projected abrupt ports
        // need separate proof of any intervening cleanup or protected scope.
        // The terminal index bounds this to nodes adopted by their only edge.
        for (auto part = target;;) {
          if (!abrupt[part.value] || preserving[part.value] || !adoptable(*origin, loops.owners[part.value]))
            throw ControlError::kLoopExits;
          loops.owners[part.value] = origin;
          const auto& step = graph.Node(part);
          if (!step.arc_count) break;
          part = graph.Arc(step.first_arc).target;
        }
        --destinations;
        continue;
      }
      if (track_source_scope) {
        const auto narrower = exit_entries[target.value].source;
        has_narrower_owner |= narrower.has_value() && narrower != owner;
      }
      // End the elective exit prefix before the allocation. Leave natural
      // loop members and the other loop headers unchanged.
      if (boundary && loops.loops[l].header == boundary->header && target == boundary->allocation) continue;
      loops.owners[target.value] = owner;
      if (derive_follow) --destinations;
      for (std::uint8_t e = 0; e < node.arc_count; ++e)
        enqueue({node.first_arc.value + e});
    }
    // Keep one lexical continuation when the retained path meets the other
    // exits. Its private prefix still executes on the retained edge, including
    // any assignments carried by graph splits. Never cross a second entry.
    if (extend_required_scope || derive_follow || !following || retained_exit) continue;
    const auto edge = graph.Arc(*following);
    const auto retained = edge.target;
    if (exit_scope(*following, edge.source) != loop ||
        !private_step(retained) || !adoptable(loop, loops.owners[retained.value]))
      continue;
    std::optional<ControlNodeId> other;
    bool single = true;
    const auto visit = [&](ControlArcId id) {
      const auto edge = graph.Arc(id);
      if (exit_scope(id, edge.source) != loop || !leaves_scope(loop, loops.owners[edge.target.value]) ||
          edge.target == retained) return;
      if (other && *other != edge.target) single = false;
      other = edge.target;
    };
    for (auto seed = seeds[l]; seed; seed = next[seed->value]) visit(*seed);
    for (std::size_t first = begin; first < count; ++first) visit(pending[first]);
    if (!single || !other) continue;
    if (corridor_joins.empty()) index_corridor_joins();
    const auto advance = [&](ControlNodeId block) {
      return graph.Arc(graph.Node(block).first_arc).target;
    };
    auto stop = retained;
    while (corridor_joins[stop.value] == other && adoptable(loop, loops.owners[stop.value])) {
      stop = advance(stop);
    }
    // A later seed entering the inspected prefix must have its source on the
    // prefix, and its original scope is an ancestor of this loop. An ownership
    // boundary that blocked this claim blocks that ancestor too. Owners only
    // move deeper, so consume each inspected prefix once even on failed claims.
    bool claim = stop == *other;
    for (auto block = retained; block != stop; block = advance(block)) {
      if (boundary && loops.loops[l].header == boundary->header && block == boundary->allocation) claim = false;
      corridor_joins[block.value].reset();
      if (claim) loops.owners[block.value] = loop;
    }
  }
  if (has_narrower_owner) {
    // Hand off the census storage itself. A candidate is actionable only
    // when all its original predecessors agreed and the wider pass owns it.
    for (std::size_t b = 0; b < candidate.size(); ++b) {
      const auto owner = candidate[b];
      const auto narrower = exit_entries[b].source;
      candidate[b] = owner && remaining[b] == 0 && loops.owners[b] == owner &&
            exit_entries[b].crossing == owner && narrower != owner
          ? narrower : std::nullopt;
    }
    *narrower_owners = std::move(candidate);
  }
}
}  // namespace abcd::source
