// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "forward_layout.h"
#include "../phase_arena.h"
#include "abcd/analysis/normal_flow.h"
#include <algorithm>
#include <limits>
namespace abcd::source {
bool ForwardOrderGroups::Valid(std::size_t nodes) const {
  return offsets.empty() || (offsets.size() == nodes + 1 && offsets.front() == 0 &&
      offsets.back() == groups.size() && std::is_sorted(offsets.begin(), offsets.end()) &&
      std::ranges::all_of(groups, [&](auto group) { return group.value < count; }));
}
namespace {
void Require(bool condition) {
  if(!condition)throw ControlError::kInvalidGraph;
}

class NestedExitIndex {
 public:
  NestedExitIndex(std::span<const NestedForwardExit> exits, std::size_t nodes)
      : exits_(exits) {
    if (exits.empty()) return;
    first_.resize(nodes);
    next_.resize(exits.size());
    // Use one-based links so zero is absence. Retain the caller's order per
    // anchor without sorting or scanning the complete exit set at each node.
    for (auto link = exits.size(); link != 0; --link) {
      const auto& exit = exits[link - 1];
      Require(exit.anchor.value < nodes && exit.target.value < nodes);
      next_[link - 1] = first_[exit.anchor.value];
      first_[exit.anchor.value] = link;
    }
  }

  bool IsAnchor(ControlNodeId id) const {
    return !first_.empty() && first_[id.value] != 0;
  }

  template <typename Visit>
  void Targets(ControlNodeId anchor, Visit visit) const {
    if (first_.empty()) return;
    for (auto link = first_[anchor.value]; link != 0; link = next_[link - 1]) {
      visit(exits_[link - 1].target);
    }
  }

 private:
  std::span<const NestedForwardExit> exits_;
  std::vector<std::size_t> first_, next_;
};

// A split frontier may still enclose a complete subgraph. Discover
// each vertex once, only when the one-landing summary was insufficient.
// A subtree with no edge to an earlier preorder rank has no outgoing
// edge. Its summed indegree minus outdegree then counts all side entries.
class SplitArmIndex {
 public:
  struct Summary {
    // Positive heights prove single entry and count independent
    // decision levels, with a crossing subgraph as one leaf.
    std::uint8_t height : 7 = 0;
    // No escaping edges or barriers, but additional arrivals inside
    // the interval. Only a continuation may own those arrivals.
    std::uint8_t outside : 1 = 0;
  };
  static_assert(sizeof(Summary) == 1);

  explicit SplitArmIndex(std::size_t size) : rank_(size,0,&arena_), summaries_(size,&arena_) {}

  Summary Inspect(ControlGraphView graph, ControlNodeId root,
                  std::span<const ForwardScopeId> incoming, const auto& blocked,
                  const auto& same_activation) {
    if (rank_[root.value]) return summaries_[root.value];
    const auto enter = [&](ControlNodeId id) {
      const auto site = graph.Node(id);
      const auto rank = rank_[id.value] = ++serial_;
      const bool eligible = !blocked(id) && ControlCompletions(site).AllowsLinearRegion(site) &&
          (site.arc_count || site.IsSourceTerminal()) && site.arc_count <= analysis::kMaxNormalSuccessors;
      stack_.push_back({static_cast<std::int64_t>(incoming[id.value].value) - site.arc_count,
                        id, eligible ? rank : 0, site.first_arc.value, site.arc_count});
    };
    enter(root);
    while (!stack_.empty()) {
      auto& frame = stack_.back();
      if (frame.remaining) {
        --frame.remaining;
        const auto child = graph.Arc({frame.next++}).target;
        // This edge proof is local to the source, independent of
        // which root first requested the cached child summary.
        if (!same_activation(frame.id,child)) frame.low = 0;
        if (const auto seen = rank_[child.value]) frame.low = std::min(frame.low,seen);
        else enter(child);
        continue;
      }
      const auto done = frame;
      stack_.pop_back();
      const auto id = done.id.value;
      auto& summary = summaries_[id];
      if (done.low == rank_[id] && incoming[id].value == 1) {
        if (done.balance == 1) summary.height = done.height ? done.height : 1;
        else if (done.balance > 1) summary.outside = 1;
      }
      if (!stack_.empty()) {
        auto& parent = stack_.back();
        parent.low = std::min(parent.low,done.low);
        parent.balance += done.balance;
        // Only independent children participate. A shared destination
        // belongs to the enclosing crossing, never to both branches.
        if (const auto child = summary.height) {
          if (!parent.height) parent.height = child;
          else {
            const auto nested = std::min(parent.height,child);
            parent.height = static_cast<std::uint8_t>(
                ChooseTerminalLayout(parent.height,child,nested).height);
          }
        }
      }
    }
    return summaries_[root.value];
  }

 private:
  struct Frame {
    std::int64_t balance;
    ControlNodeId id;
    std::uint32_t low, next;
    std::uint8_t remaining;
    // Height grows only at equal-height disjoint children. Height h
    // requires at least 2^(h-1) leaves in this 32-bit vertex domain.
    std::uint8_t height = 0;
  };
  PhaseArena arena_;
  std::pmr::vector<std::uint32_t> rank_;
  std::pmr::vector<Summary> summaries_;
  std::pmr::vector<Frame> stack_{&arena_};
  std::uint32_t serial_ = 0;
};

class GroupReady {
 public:
  GroupReady(std::size_t size, ForwardOrderGroups order) : order_(order) {
    if (order_.offsets.empty()) return;
    Require(order_.Valid(size));
    groups_.resize(order_.count);
    taken_.resize(size);
    links_.reserve(order_.groups.size());
  }

  void Add(ControlNodeId node) {
    for (auto id : order_.At(node)) {
      auto& group = groups_[id.value];
      const auto link = static_cast<std::uint32_t>(links_.size());
      links_.push_back({node, {}});
      if (group.last) links_[*group.last].next = link;
      else group.first = link;
      group.last = link;
    }
  }

  std::optional<ControlNodeId> Prefer(ControlNodeId previous) {
    for (auto id : order_.At(previous)) {
      auto& group = groups_[id.value];
      while (group.first) {
        const auto& link = links_[*group.first];
        group.first = link.next;
        if (!group.first) group.last.reset();
        if (!Taken(link.node)) return link.node;
      }
    }
    return {};
  }

  void Take(ControlNodeId node) { if (!taken_.empty()) taken_[node.value] = 1; }
  bool Taken(ControlNodeId node) const { return !taken_.empty() && taken_[node.value]; }

 private:
  struct Link { ControlNodeId node; std::optional<std::uint32_t> next; };
  struct Queue { std::optional<std::uint32_t> first, last; };
  ForwardOrderGroups order_;
  std::vector<Queue> groups_;
  std::vector<Link> links_;
  std::vector<std::uint8_t> taken_;
};
}
ForwardForestLayout BuildForwardForestLayout(ControlGraphView graph,
    std::span<const ControlNodeId> entries,std::span<const NestedForwardExit> exits,
    std::optional<ForwardCaptureScopeDemand> scope, ForwardOrderGroups groups,
    std::span<const std::uint8_t> pinned) {
  const auto size=graph.NodeCount();
  Require(size && size<std::numeric_limits<std::uint32_t>::max() && !entries.empty() && entries.size()<=size);
  Require(pinned.empty() || pinned.size() == size);
  const auto blocked = [&](ControlNodeId id) { return !pinned.empty() && pinned[id.value]; };
  ForwardForestLayout forest;auto& result=forest.layout;
  forest.components.resize(entries.size());
  std::vector<std::optional<std::uint32_t>> owner;owner.resize(size);
  std::vector<std::uint32_t> incoming,position;
  std::vector<std::optional<std::uint32_t>> first;
  std::vector<ForwardScopeId> pending;
  result.order.resize(size);result.targets.resize(size);result.openings.resize(size);
  result.scopes.resize(size);result.next_opening.resize(size);
  incoming.resize(size);position.resize(size);first.resize(size);pending.resize(size);
  const NestedExitIndex nested(exits, size);
  const auto count_incoming = [&](ControlNodeId target) {
    Require(incoming[target.value] != std::numeric_limits<std::uint32_t>::max());
    ++incoming[target.value];
  };
  std::size_t arcs=0;
  for(std::uint32_t n=0;n<size;++n) {
    const auto node=graph.Node({n});
    Require(node.first_arc.value==arcs && node.arc_count<=graph.ArcCount()-arcs);
    for(std::uint32_t i=0;i<node.arc_count;++i) {
      const auto edge=graph.Arc({static_cast<std::uint32_t>(arcs++)});
      Require(edge.source.value==n && edge.target.value<size && edge.successor==i);
      count_incoming(edge.target);
    }
    nested.Targets({n}, count_incoming);
  }
  Require(arcs==graph.ArcCount());
  constexpr auto queued_capture = std::numeric_limits<std::uint32_t>::max();
  if (scope) {
    Require(scope->declaration.value < size && !scope->captures.empty());
    // Use the unassigned position column to count each proposed placement
    // dependency once. Ordering constraints are never transferred to arcs.
    for (const auto capture : scope->captures) {
      Require(capture.value < size && capture != scope->declaration && position[capture.value] != queued_capture);
      position[capture.value] = queued_capture;
      count_incoming({scope->declaration.value});
    }
  }
  for(std::uint32_t c=0;c<entries.size();++c) {
    const auto entry=entries[c];Require(entry.value<size && !owner[entry.value]);
    if(incoming[entry.value])throw ControlError::kCycle;
    owner[entry.value]=c;
  }
  for(std::uint32_t n=0;n<size;++n) {
    if(!owner[n] && !incoming[n])throw ControlError::kCrossEntry;
    // The scope stack is idle until interval closure. Preserve the
    // physical entry count before the ready walk consumes it.
    pending[n].value = incoming[n];
  }
  // A closed terminal tree can be emitted contiguously without moving
  // a join or changing the relative order of any outside predecessor.
  // Explicit lexical and cleanup orders always take precedence.
  // Nested transfers retain their ready order. Only independently
  // sealed split arms can be isolated elsewhere in the same view.
  const auto same_activation = [&](ControlNodeId source, ControlNodeId target) {
    return groups.offsets.empty() || std::ranges::equal(groups.At(source),groups.At(target));
  };
  const bool terminal_regions = !scope && groups.offsets.empty() && exits.empty();
  const bool projected = graph.Kind() == ControlViewKind::kProjection;
  const bool separate_completions = projected && entries.size() > 1;
  enum Terminal : std::uint32_t { kUnknown, kBlocked, kTree, kLinear, kSelected, kSecond, kDeferred };
  std::size_t ordered = 0;
  // Before assignment position is scratch. A unique unvisited predecessor
  // chain from a ready branch cannot enter a cycle. Cache both acceptance
  // and refusal so nested queries never rescan the same descendants. The
  // unplaced order suffix holds at most one frame per unplaced vertex.
  const auto terminal = [&](ControlNodeId root) -> Terminal {
    const auto private_entry = [&](ControlNodeId id) {
      return !owner[id.value] && incoming[id.value] == 1 && !blocked(id);
    };
    if (!private_entry(root)) return kBlocked;
    std::size_t depth = 0;
    auto at = root;
    for (;;) {
      auto& state = position[at.value];
      if (state == kUnknown) {
        const auto node = graph.Node(at);
        if (!ControlCompletions(node).AllowsLinearRegion(node) || node.arc_count > analysis::kMaxNormalSuccessors) state = kBlocked;
        else if (!node.arc_count) {
          state = node.IsSourceTerminal() ? kLinear : kBlocked;
        } else {
          const auto child = graph.Arc(node.first_arc).target;
          if (!private_entry(child)) state = kBlocked;
          else {
            result.order[ordered + depth++] = at;
            at = child;
            continue;
          }
        }
      }
      if (!depth) return static_cast<Terminal>(state);
      const auto parent = result.order[ordered + depth-1];
      const auto node = graph.Node(parent);
      if (state != kBlocked && node.arc_count == 2 && position[parent.value] != kSecond) {
        const auto other = graph.Arc({node.first_arc.value + 1}).target;
        if (private_entry(other)) {
          position[parent.value] = kSecond;
          at = other;
          continue;
        }
        position[parent.value] = kBlocked;
      } else {
        position[parent.value] = node.arc_count == 2 && state != kBlocked ? kTree : state;
      }
      --depth;
      at = parent;
    }
  };
  // Summarize private trees up to their first shared landing. An idle
  // scope row stores the edge count and landing, or an invalid landing
  // for a failed proof. Original indegrees never change, so both answers
  // survive later ready-queue updates. A shared child becomes private
  // only after its entire incoming cut is accounted for. The idle target
  // column carries summary bits until each vertex is placed.
  constexpr std::uint32_t has_abrupt = 1, has_decision = 2, multiple_landings = 4;
  const auto traits = [&](ControlNodeId id) {
    return result.targets[id.value].value_or(ForwardScopeId{0}).value;
  };
  const auto landing = [&](ControlNodeId root) {
    // A closed return/throw subtree contributes zero normal edges.
    // Its virtual target distinguishes it from an unvisited scope row.
    const ForwardScope abrupt{0,{static_cast<std::uint32_t>(size)}};
    const ForwardScope rejected{1,abrupt.target};
    std::size_t depth = 0;
    auto id = root;
    for (;;) {
      auto& memo = result.scopes[id.value];
      if (!memo.first && memo != abrupt) {
        const auto node = graph.Node(id);
        ForwardScope merged = rejected;
        std::uint32_t flags = 0;
        bool descend = false;
        if (!blocked(id) && ControlCompletions(node).AllowsLinearRegion(node) &&
            (node.arc_count || node.IsSourceTerminal()) &&
            node.arc_count <= analysis::kMaxNormalSuccessors) {
          merged = abrupt;
          if (!node.arc_count) flags |= has_abrupt;
          if (node.arc_count == analysis::kMaxNormalSuccessors) flags |= has_decision;
          for (std::uint32_t i = 0; i < node.arc_count; ++i) {
            const auto child = graph.Arc({node.first_arc.value+i}).target;
            if (i && child == graph.Arc(node.first_arc).target) {
              merged = rejected;
              break;
            }
            const bool unique = pending[child.value].value == 1;
            const auto part = unique ? result.scopes[child.value] : ForwardScope{1,child};
            if (unique) flags |= traits(child);
            if (part == abrupt) continue;
            if (!part.first) {
              result.order[ordered + depth++] = id;
              id = child;
              descend = true;
              break;
            }
            if (part.target == rejected.target || (merged.first && merged.target != part.target)) {
              // Distinguish a split frontier from a barrier. Neither
              // is a valid cut, but a split can remain intact after
              // an independently closed sibling in either polarity.
              if (part.target != rejected.target) flags |= multiple_landings;
              merged = rejected;
              break;
            }
            merged.first += part.first;
            merged.target = part.target;
          }
        }
        if (descend) continue;
        // No outside edge can enter this join. If a return or throw
        // can remain pending after the last normal edge, remember the
        // enclosing fork so placement can defer the join below both arms.
        if (merged.first > 1 && merged.first == pending[merged.target.value].value) {
          const auto join = merged.target;
          const auto suffix = result.scopes[join.value];
          if (!suffix.first && suffix != abrupt) {
            result.order[ordered + depth++] = id;
            id = join;
            continue;
          }
          if (terminal_regions && (flags & has_abrupt)) result.openings[id.value] = ForwardScopeId{join.value};
          merged = suffix;
          flags |= traits(join);
        }
        if (flags) result.targets[id.value] = ForwardScopeId{flags};
        memo = merged;
      }
      if (!depth) return memo;
      id = result.order[ordered + --depth];
    }
  };
  const auto paired_decisions = [&](ControlNodeId a, ControlNodeId b) {
    return (traits(a) & traits(b) & has_decision) != 0;
  };
  // Both summaries name an exclusive stop. Normal layouts may
  // preserve an earlier contribution from an enclosing guard. For a
  // projection require a complete physical cut. With separate roots,
  // the next real decision proves that this landing cannot be a linear
  // corridor to an implicit completion in another activation.
  const auto shared_cut = [&](ControlNodeId a, ForwardScope left,
                              ControlNodeId b, ForwardScope right) {
    const auto stop = left.target;
    if (stop != right.target || left.first + right.first != incoming[stop.value]) return false;
    if (!projected) return ((traits(a) | traits(b)) & has_decision) != 0;
    if (incoming[stop.value] != pending[stop.value].value) return false;
    const auto site = graph.Node(stop);
    if (separate_completions) {
      if (site.arc_count != analysis::kMaxNormalSuccessors ||
          !((traits(a) | traits(b)) & has_decision)) return false;
    } else if (!paired_decisions(a,b)) return false;
    return ControlCompletions(site).AllowsLinearRegion(site);
  };
  std::vector<ControlNodeId> ready(size);
  {
    // The ordinary FIFO and lexical stack share one slot per ready node.
    // Queue order only proposes a layout. Cell lifetimes remain checked.
    std::size_t local = size;
    GroupReady grouped(size, groups);
    std::optional<SplitArmIndex> split;
    const auto inspect = [&](ControlNodeId arm) {
      if (!split) split.emplace(size);
      return split->Inspect(graph,arm,pending,[&](ControlNodeId site) {
        // Only unplaced descendants are inspected. The capture marker
        // therefore still identifies every synthetic outgoing dependency.
        return blocked(site) || nested.IsAnchor(site) ||
            (scope && (site.value == scope->declaration.value || position[site.value] == queued_capture));
      },same_activation);
    };
    const auto split_follow = [&](ControlNodeId a, ControlNodeId b, bool allow_outside)
        -> std::optional<ControlNodeId> {
      const auto left = inspect(a);
      if (!left.height && !(allow_outside && left.outside)) return {};
      const auto right = inspect(b);
      // A crossing frontier is one opaque leaf in the height summary.
      // Keep it at the current level if the sibling closes privately.
      // Both ownership and activation proofs must succeed first.
      if (left.height && right.height) {
        const bool split_a = traits(a) & multiple_landings;
        const bool split_b = traits(b) & multiple_landings;
        if (split_a != split_b) return split_a ? a : b;
        return left.height > right.height ? a : b;
      }
      // Only the continuing arm may have additional arrivals.
      if (allow_outside && left.height && right.outside) return b;
      if (allow_outside && right.height && left.outside) return a;
      return {};
    };
    std::size_t head = 0, tail = 0;
    const auto enqueue = [&](ControlNodeId target) {
      Require(tail < local);
      ready[tail++] = target;
      grouped.Add(target);
    };
    // Drain each component separately. Follow a newly ready sole successor
    // before other queued paths, so a linear execution path does not acquire
    // synthetic lexical blocks between an initializer and its uses.
    for (std::uint32_t c = 0; c < entries.size(); ++c) {
      const auto begin = ordered;
      std::optional<ControlNodeId> next = entries[c];
      std::optional<ControlNodeId> previous;
      std::optional<std::uint32_t> store;
      std::size_t open_joins = 0;
      bool drain = false;
      std::optional<ControlNodeId> finish;
      std::optional<std::uint32_t> suspended;
      while (true) {
        while (head < tail && grouped.Taken(ready[head])) ++head;
        while (head < tail && grouped.Taken(ready[tail - 1])) --tail;
        while (local < size && grouped.Taken(ready[local])) ++local;
        if (!next && local == size) {
          store.reset();
          // A private arm may finish before older FIFO work. Its
          // sibling is already queued and no longer marks a local cut.
          finish.reset();
          drain = false;
          if (head == tail) {
            if (!suspended) break;
            next = ControlNodeId{*suspended};
            suspended = first[next->value];
            first[next->value].reset();
          }
        }
        std::optional<ControlNodeId> preferred;
        if (previous) {
          const auto current = groups.At(*previous);
          const auto upcoming = next ? groups.At(*next) : std::span<const ForwardOrderGroup>{};
          // Finish a ready continuation of the innermost active group before
          // draining a sibling or an outside join. Parents are eligible when
          // the inner group has no ready work. All inputs still wait for their
          // original and nested predecessors. Each queue link is examined once.
          if (!current.empty() && std::ranges::find(upcoming, current.front()) == upcoming.end())
            preferred = grouped.Prefer(*previous);
        }
        if (preferred && next) enqueue(*next);
        const auto id = preferred ? *preferred : next ? *next : local < size ? ready[local++] : ready[head++];
        grouped.Take(id);
        previous = id;
        next.reset();
        Require(ordered < size && !incoming[id.value]);
        const bool captures_declaration = scope && position[id.value] == queued_capture;
        const bool selected = terminal_regions && position[id.value] == kSelected;
        position[id.value] = static_cast<std::uint32_t>(ordered);
        result.order[ordered++] = id;
        const auto node = graph.Node(id);
        if (finish == id) {
          finish.reset();
          drain = false;
        }
        const bool inside_region = drain && terminal_regions;
        std::optional<ControlNodeId> hold;
        // When FIFO would interleave the first fork with its sibling,
        // drain the two private arms in source-edge order. Pending
        // outer joins are independent: an earlier arrival cannot be
        // inside either arm because landing uses original indegrees.
        // Only the cut itself can consume earlier arrivals.
        if (!captures_declaration && (!scope || id.value != scope->declaration.value) &&
            !selected && !store && !drain &&
            head == tail && local == size && !blocked(id) && !nested.IsAnchor(id) &&
            node.arc_count == analysis::kMaxNormalSuccessors &&
            ControlCompletions(node).AllowsLinearRegion(node)) {
          const auto a = graph.Arc(node.first_arc).target;
          const auto b = graph.Arc({node.first_arc.value+1}).target;
          const bool private_a = pending[a.value].value == 1;
          const bool private_b = pending[b.value].value == 1;
          if (!terminal_regions || separate_completions) {
            // The physical census includes nested arrivals. Independently
            // closed arms retain the stricter activation proof. A shared
            // cut is eligible only without outstanding protocol or
            // lexical ordering obligations.
            if ((!open_joins || terminal_regions) && private_a && private_b && graph.Successors(a).arc_count &&
                graph.Successors(b).arc_count && same_activation(id,a) && same_activation(id,b)) {
              // The landing summary identifies the competing frontiers.
              // One arm may already converge privately. Both arms still
              // need the same independent edge and completion proof.
              const auto left = landing(a);
              const bool split_left = traits(a) & multiple_landings;
              if (terminal_regions && left.target.value < size && !blocked(left.target) &&
                  shared_cut(a,left,b,landing(b))) {
                // The landing itself stays outside. Preserve source
                // order within each arm and account for every original
                // edge before releasing the next decision.
                finish = left.target;
                drain = true;
              } else if (!open_joins && (split_left || (!left.first && (traits(a) & has_decision)))) {
                const auto right = landing(b);
                const bool split_right = traits(b) & multiple_landings;
                if (split_right || (split_left && !right.first && (traits(b) & has_decision)))
                  hold = split_follow(a,b,false);
              }
            }
          } else if (private_a != private_b) {
            // A direct edge can complete a previously opened join
            // while its opposite arm still has pending abrupt leaves.
            // Count the direct contribution exactly once. Only the
            // exclusive cut may have seen predecessors outside the arm.
            const auto cut = private_a ? b : a;
            const auto arm = private_a ? a : b;
            if (first[cut.value] && !blocked(cut)) {
              const auto part = landing(arm);
              if (!projected && (!part.first || part.target == cut) &&
                  part.first + 1 == incoming[cut.value]) {
                finish = cut;
                drain = true;
              } else if ((traits(arm) & multiple_landings) && incoming[cut.value] == 1) {
                // The direct edge is the last contribution to a cut
                // already opened by an enclosing condition.
                const auto site = graph.Node(cut);
                if (ControlCompletions(site).AllowsLinearRegion(site) && inspect(arm).height) hold = cut;
              }
            }
          } else if (private_a && private_b && graph.Successors(a).arc_count &&
                     (!projected || (graph.Successors(b).arc_count && !blocked(a) && !blocked(b)))) {
            const auto left = landing(a);
            const bool closed_left = !left.first && (traits(a) & has_decision);
            if ((traits(a) & multiple_landings) || (projected && closed_left)) {
              // Leave the split arm as a single continuation. Only
              // the opposite decision changes placement. Neither a
              // straight projected tail nor a synthetic transfer can
              // prove that decision closed.
              const auto right = landing(b);
              if (closed_left && (traits(b) & multiple_landings)) finish = b;
              if (!right.first && (traits(b) & has_decision) &&
                  (traits(a) & multiple_landings)) finish = a;
              drain = finish.has_value();
            } else if (closed_left && !blocked(b)) {
              // A closed decision arm can contain private joins or
              // terminate separately at every leaf. In either case no
              // normal edge reaches the sibling. Drain the whole arm
              // before the sibling, also behind a linear prefix.
              finish = b;
              drain = true;
            } else if (left.target.value < size && !blocked(left.target) &&
                       (!projected || (traits(a) & has_decision))) {
              const auto right = landing(b);
              // The summary used immutable entry counts for every
              // interior proof. Only the exclusive stop may have seen
              // external arrivals. Account for all remaining edges.
              const auto stop = left.target.value;
              // One edge per arm can still hide a decision: every
              // other path may return or throw before the shared cut.
              // Preserve straight corridors and either branch polarity.
              if (!projected && !right.first && (traits(b) & has_decision) &&
                  first[stop] && left.first == incoming[stop]) {
                // Only the left arm can reach the already open cut.
                // Keep it pending until the closed right arm drains.
                finish = a;
                drain = true;
              } else if (shared_cut(a,left,b,right)) {
                finish = left.target;
                drain = true;
              }
            }
            if (!drain && ((traits(a) | traits(b)) & multiple_landings)) {
              // A split has no single join to reserve. Suspend its
              // sibling and retain the ordinary ready policy inside.
              const auto completes = [&](ForwardScope part) {
                const auto stop = part.target;
                if (stop.value >= size || !first[stop.value] || blocked(stop) ||
                    part.first != incoming[stop.value]) return false;
                const auto site = graph.Node(stop);
                return ControlCompletions(site).AllowsLinearRegion(site);
              };
              const bool split_a = traits(a) & multiple_landings;
              const bool split_b = traits(b) & multiple_landings;
              if (split_a && split_b) {
                hold = split_follow(a,b,open_joins != 0);
              } else if (open_joins && paired_decisions(a,b)) {
                // Only the continuing arm may complete an outside
                // landing. Its entry is private even when its exit
                // is not. Keep all earlier sources and the cut live.
                if (split_a && completes(landing(b)) && inspect(a).height) hold = b;
                if (split_b && completes(left) && inspect(b).height) hold = a;
              }
            }
          }
        }
        // With no pending siblings or partial joins every continuation
        // already passes through the store. Preserve ordinary queue order.
        if (node.lexical_store && !store && (head < tail || open_joins))
          store = position[id.value];
        // Snapshot the alternatives before enqueuing either arm. With an
        // unrelated sibling already waiting, neither outgoing edge would be
        // adjacent. A private abrupt path can take that slot. It loses
        // one label and one jump, has no external outgoing arc, and removing
        // it from the later queue cannot break any fallthrough.
        std::optional<ControlNodeId> adjacent;
        if (!selected && !drain && !hold && terminal_regions && !store && (head < tail || open_joins) &&
            local == size && !blocked(id) &&
            node.arc_count == analysis::kMaxNormalSuccessors && ControlCompletions(node).AllowsLinearRegion(node)) {
          const auto a = graph.Arc(node.first_arc).target;
          const auto b = graph.Arc({node.first_arc.value + 1}).target;
          if (head == tail) {
            // A ready linear continuation can otherwise drain an open
            // join before the opposite terminal arm. Keep that arm
            // private and contiguous regardless of branch polarity.
            if (pending[a.value].value == 1 && pending[b.value].value == 1 &&
                !blocked(a) && !blocked(b)) {
              if (terminal(a) != kBlocked) adjacent = a;
              else if (terminal(b) != kBlocked) adjacent = b;
            } else if (projected && !separate_completions && !blocked(a) && !blocked(b)) {
              if (first[a.value] && graph.Node(b).IsSourceTerminal() && terminal(b) == kLinear)
                adjacent = b;
              else if (first[b.value] && graph.Node(a).IsSourceTerminal() && terminal(a) == kLinear)
                adjacent = a;
            }
          } else {
            const auto left = terminal(a);
            // Preserve the original first eligible straight return.
            if (left == kLinear) adjacent = a;
            else {
              const auto right = terminal(b);
              if (right == kLinear || (left == kBlocked && right == kTree)) adjacent = b;
              else if (left == kTree) adjacent = a;
              else if (!separate_completions && (!projected ||
                       (pending[a.value].value == 1 && pending[b.value].value == 1))) {
                // Neither child is a terminal tree. The complete fork
                // can still own its shared continuation, including
                // successive joins. No edge may escape to queued work.
                // The summary visits both private arms before it can
                // close. Read their cached traits only after that proof.
                const auto whole = landing(id);
                if (!whole.first) {
                  drain = !projected || paired_decisions(a,b);
                } else if (whole.target.value < size && pending[a.value].value == 1 &&
                           pending[b.value].value == 1 && paired_decisions(a,b)) {
                  // A real landing proves both private summaries were
                  // visited, even if a later join has an outside input.
                  // Only a zero-contribution arm may leave the queue.
                  // Keep the open arm behind all its earlier siblings.
                  const bool closed_a = !result.scopes[a.value].first;
                  const bool closed_b = !result.scopes[b.value].first;
                  if (closed_a != closed_b) {
                    finish = closed_a ? b : a;
                    drain = true;
                  }
                }
              }
            }
          }
        }
        // The trait slot is dead once its vertex has been placed.
        // Mark a closed arm for the reverse boundary census.
        if (hold) result.targets[id.value] = ForwardScopeId{0};
        else result.targets[id.value].reset();
        // An accepted outer region owns every vertex to its cut. Reserve
        // the mixed inner join below the fork's children, never ahead of
        // a pending abrupt sibling. A speculative summary alone cannot
        // change placement. The incoming census still checks readiness.
        if (const auto deferred = result.openings[id.value]) {
          result.openings[id.value].reset();
          if (inside_region || (drain && !finish)) {
            const ControlNodeId join{deferred->value};
            Require(finish != join && tail < local && !owner[join.value] &&
                    position[join.value] != kDeferred);
            position[join.value] = kDeferred;
            ready[--local] = join;
          }
        }
        // A projected straight arm can span many evaluation phases.
        // Moving it ahead of its siblings does not close a decision of
        // its own and can split a shared continuation. Only promote a
        // projected arm when it owns a complete decision tree. A single
        // terminal can also precede an already open join: its opposite
        // edge goes straight to that join, with no private suffix to split.
        if (projected && adjacent && position[adjacent->value] == kLinear) {
          const auto other = graph.Arc({node.first_arc.value +
              (graph.Arc(node.first_arc).target == *adjacent ? 1U : 0U)}).target;
          if (separate_completions || !first[other.value] ||
              !graph.Node(*adjacent).IsSourceTerminal()) adjacent.reset();
        }
        const auto visit = [&](ControlNodeId target, bool continuation) {
          auto& assigned = owner[target.value];
          if (assigned && *assigned != c) throw ControlError::kCrossEntry;
          assigned = c;
          // Reuse the idle label-start column for the first predecessor.
          // A join reached from before a store can become ready after it.
          // Leave that join outside until the store's dominated work drains.
          auto& predecessor = first[target.value];
          if (--incoming[target.value]) {
            if (!predecessor) {
              predecessor = position[id.value];
              ++open_joins;
            }
            return;
          }
          if (selected || adjacent == target) {
            // All physical predecessors are still accounted for above.
            // The second arm stays on the local stack until the first
            // finishes. No tree member competes with outside FIFO work.
            Require(!predecessor && !store);
            position[target.value] = kSelected;
            if (!next) next = target;
            else {
              Require(tail < local);
              ready[--local] = target;
            }
            return;
          }
          const bool inside = store && (!predecessor || *predecessor >= *store);
          if (predecessor) {
            --open_joins;
            // Indexed by vertex until the reverse census finishes.
            // The first arrival is the earliest physical source rank.
            result.next_opening[target.value] = ForwardScopeId{*predecessor};
            predecessor.reset();
          }
          if (hold == target) {
            // The last arrival releases the predecessor slot, even
            // for a shared cut. The original rank remains indexed.
            predecessor = suspended;
            suspended = target.value;
            return;
          }
          // The last normal edge can precede a pending return or throw.
          // Keep the landing behind every private arm on the local stack.
          if (finish == target) enqueue(target);
          else if (drain && terminal_regions && position[target.value] == kDeferred) return;
          else if (continuation && (!store || inside)) next = target;
          else if (inside || (drain && !store)) {
            Require(tail < local);
            ready[--local] = target;
            grouped.Add(target);
          } else enqueue(target);
        };
        const auto branch_local = local;
        for (std::uint32_t i = 0; i < node.arc_count; ++i) {
          visit(graph.Arc({node.first_arc.value + i}).target, node.arc_count == 1);
        }
        // Drain newly ready nested exits before queued siblings so parallel
        // cleanup corridors do not interleave. Keep successor order on the
        // local stack and retain the existing lexical-store precedence.
        if (drain && !store) std::reverse(ready.begin() + local, ready.begin() + branch_local);
        const auto before_nested = local;
        nested.Targets(id, [&](auto target) {
          drain = true;
          visit(target, false);
        });
        if (!store) std::reverse(ready.begin() + local, ready.begin() + before_nested);
        if (captures_declaration)
          visit({scope->declaration.value}, false);
      }
      forest.components[c] = {entries[c], static_cast<std::uint32_t>(begin),
          static_cast<std::uint32_t>(ordered - begin)};
    }
  }
  if (ordered != size) throw ControlError::kCycle;
  // Fold closure into the existing edge census. In reverse order the
  // last writer is the earliest jump. Drained Kahn counts now store
  // exclusive subtree ends by rank, with zero denoting an open region.
  // The not-yet-published scope rows hold the exit identity and
  // absorbed transfer count. Interval closure writes at most one row
  // per rank, after reading that rank's summary.
  auto& ends = incoming;
  // Drained ready cells now hold a nested fork's rank at its join.
  // Zero is unambiguous because a nested fork follows its parent.
  auto& local_fork = ready;
  bool has_local_forks = false;
  // Component membership is final. In a multi-entry projection reuse
  // its storage for the first completion reached without another test.
  // A normal leaf may be an implicit transfer to a different component.
  // Keep those corridors available for early return/break/continue.
  // No further component queries remain. Mark lexical endpoints in
  // the drained owner column before consuming it in reverse rank order.
  // No summary may hide a capture or its declaration. An incoming
  // decision may end just before a capture, which stays in the sequence.
  auto first_capture = static_cast<std::uint32_t>(size);
  if (scope) {
    const auto declaration = scope->declaration.value;
    owner[declaration].reset();
    for (const auto capture : scope->captures) {
      const auto rank = position[capture.value];
      Require(rank < position[declaration]);
      first_capture = std::min(first_capture, rank);
      owner[capture.value].reset();
    }
  }
  auto& linear_completion = owner;
  const ControlNodeId terminal_exit{static_cast<std::uint32_t>(size)};
  struct Slice {
    std::uint32_t end, transfers;
    ControlNodeId exit;
  };
  const auto slice = [&](std::uint32_t rank) {
    const auto& row = result.scopes[rank];
    return Slice{ends[rank],row.first,row.target};
  };
  // A decision may contain a sequence of private joins on either arm.
  // The first arm stops at the sibling's entry. Its outgoing edge can
  // skip the sibling and supply the boundary for the second arm.
  // Stage both arms together in the still idle output column.
  auto& staged = result.local_joins;
  const auto compose = [&](Slice& arm, std::uint32_t start, std::uint32_t stop) {
    while (arm.end < stop && arm.exit == result.order[arm.end]) {
      const auto earliest = result.next_opening[arm.exit.value];
      if (!earliest || earliest->value < start ||
          (separate_completions && linear_completion[arm.exit.value])) break;
      const auto tail = slice(arm.end);
      if (!tail.end || tail.end > stop) break;
      // The linear prefix executes once before the private decision.
      auto fork = start;
      while (fork < arm.end && graph.Successors(result.order[fork]).arc_count == 1) ++fork;
      if (fork == arm.end || earliest->value < fork) break;
      staged.push_back({fork,arm.end});
      start = arm.end;
      arm.end = tail.end;
      arm.exit = tail.exit;
      arm.transfers += tail.transfers;
    }
    return arm.end == stop;
  };
  // One-based stack of candidate guards in reverse encounter order.
  // A guard has no ordinary slice (ends[first] == 0). Borrow that
  // unused row for its previous candidate and extra outside arrivals.
  std::uint32_t head_guard = 0;
  std::size_t prefix_inputs = 0;
  const auto retire = [&] {
    const auto& link = result.scopes[result.guards[head_guard-1].first];
    head_guard = link.target.value;
    prefix_inputs = head_guard ? prefix_inputs + link.first : 0;
  };
  for (auto at = static_cast<std::uint32_t>(size); at-- > 0;) {
    local_fork[at] = {0};
    const auto id=result.order[at];const auto node=graph.Node(id);
    // A closed arm can contain ordinary labels and nested decisions.
    // Keep those intact. Only the header's skip edge is implicit.
    const bool marked = result.targets[id.value].has_value();
    // A single remaining input must be this predicate's adjacent
    // body edge. Leave all intervening evaluations in the body.
    const bool scope_free = !scope || owner[id.value].has_value();
    const bool prefix = head_guard && prefix_inputs == 1 && scope_free &&
        node.arc_count == analysis::kMaxNormalSuccessors && !blocked(id) && !nested.IsAnchor(id) &&
        ControlCompletions(node).AllowsLinearRegion(node);
    if (marked || prefix) {
      const auto left = graph.Arc(node.first_arc).target;
      const auto right = graph.Arc({node.first_arc.value+1}).target;
      const auto a = position[left.value], b = position[right.value];
      const auto stop = std::max(a,b);
      const bool compatible = same_activation(id,left) && same_activation(id,right);
      Require(!marked || compatible);
      bool accept = marked;
      // A skip can cross several independent guards before matching
      // its owner. Each popped candidate restores the exact census of
      // its enclosing interval. No ordinary edge may escape that interval.
      while (head_guard && stop > result.guards[head_guard-1].first) {
        if (compatible && prefix_inputs == 1 && std::min(a,b) == at+1 &&
            stop == result.guards[head_guard-1].end) accept = true;
        retire();
      }
      if (accept) {
        Require(scope_free && stop > at+1 && std::min(a,b) == at+1);
        result.targets[id.value].reset();
        result.guards.push_back({at,stop});
        if (separate_completions) linear_completion[id.value].reset();
        // Both outgoing edges enter the enclosing interval. The two
        // counts now differ by a constant until this prefix retires.
        Require(!head_guard || (prefix_inputs >= 2 && prefix_inputs-2 <= std::numeric_limits<std::uint32_t>::max()));
        result.scopes[at] = {head_guard ? static_cast<std::uint32_t>(prefix_inputs-2) : 0,
                             {head_guard}};
        prefix_inputs = pending[id.value].value;
        head_guard = prefix_inputs ? static_cast<std::uint32_t>(result.guards.size()) : 0;
        ends[at] = 0;
        continue;
      }
    }
    const auto require_label = [&](std::uint32_t target) { first[target] = at; };
    // Anchors own their original labels. A nested landing already
    // contributes to the physical entry census, so an interior with
    // both a local arc and a nested entry cannot be absorbed.
    bool eligible = scope_free &&
        !blocked(id) && !nested.IsAnchor(id) &&
        node.arc_count <= analysis::kMaxNormalSuccessors && ControlCompletions(node).AllowsLinearRegion(node);
    if (separate_completions) {
      if (!node.arc_count) linear_completion[id.value] = id.value;
      else if (node.arc_count != 1) linear_completion[id.value].reset();
    }
    Slice body{at + 1,0,terminal_exit};
    ControlNodeId other{};
    for(std::uint32_t i=0;i<node.arc_count;++i) {
      const auto child=graph.Arc({node.first_arc.value+i}).target;
      const auto target=position[child.value];
      Require(target>at);
      while (head_guard && target > result.guards[head_guard-1].first) retire();
      if (separate_completions && node.arc_count == 1)
        linear_completion[id.value] = linear_completion[child.value];
      if(target!=at+1){require_label(target);++forest.transfer_count;}
      if (!eligible) continue;
      // Group membership is an ordered activation path. Check the
      // landing as well as interior nodes. Each accepted child has
      // already established the same invariant for its own edges.
      if (!same_activation(id,child)) {
        eligible = false;
        continue;
      }
      if (target == at + 1 && pending[child.value].value == 1 && ends[target])
        body = slice(target);
      else other = child;
    }
    if (prefix_inputs) {
      // Every outgoing edge now cancels one previously external
      // arrival. A barrier invalidates the entire prefix, even when
      // the guard itself remains legal. Never hide normal exit ports.
      if (eligible && (node.arc_count || node.IsSourceTerminal())) {
        Require(prefix_inputs >= node.arc_count);
        prefix_inputs = prefix_inputs - node.arc_count + pending[id.value].value;
        if (!prefix_inputs) head_guard = 0;
      } else {
        head_guard = 0;
        prefix_inputs = 0;
      }
    }
    if (eligible) {
      if (node.arc_count == analysis::kMaxNormalSuccessors && body.end > at + 1 &&
          body.end < position[other.value]) {
        // An inner guard may jump straight to the enclosing landing,
        // across the other arm's private interval. Keep the actual cut
        // as a requirement on the parent. This slice cannot publish by
        // itself until its normal exit is adjacent.
        if (!compose(body,at+1,position[other.value]) &&
            (pending[other.value].value < 2 || blocked(other) ||
             (body.exit != terminal_exit && body.exit != other))) body.end = 0;
        else if (body.exit == terminal_exit) {
          // A composed arm ends abruptly after its last private join.
          // Keep the direct sibling cut for standalone publication, but
          // let a parent absorb the sibling through to its own landing.
          // The target column is idle until the forward scope sweep.
          if (body.end == position[other.value] && pending[other.value].value == 1 &&
              ends[body.end] && !blocked(other) &&
              (!separate_completions || !linear_completion[other.value]))
            result.targets[id.value] = ForwardScopeId{body.end};
          else body.exit = other;
        }
      }
      if (!node.arc_count) {
        if (!node.IsSourceTerminal()) body.end = 0;
      } else if (node.arc_count == 1) {
        if (body.end == at + 1) {
          // Stop before a join, a nonadjacent successor or a barrier.
          body.exit = other;
          body.transfers = position[other.value] != at + 1;
        }
      } else if (body.end <= at + 1 || position[other.value] < body.end ||
                 (position[other.value] != body.end && body.exit != other)) {
        body.end = 0;
      } else {
        // Unify only normal completions. A return or throw contributes
        // no normal target and retains its own vertex and payload.
        ++body.transfers;
        if (body.exit != other) {
          auto sibling = slice(body.end);
          if (pending[other.value].value != 1 || !sibling.end) {
            // A shared entry or an open sibling cannot be absorbed.
            // Cut before it if the first arm never falls through. The
            // original direct edge is then the only normal completion
            // of this interval. The sibling keeps its entire layout.
            if (body.exit == terminal_exit) body.exit = other;
            else body.end = 0;
          } else {
            // The second arm may have its own private joins before
            // reaching the shared normal exit. Never absorb that exit.
            if (body.exit != terminal_exit && sibling.exit != terminal_exit &&
                sibling.exit != body.exit && sibling.end < position[body.exit.value])
              compose(sibling,body.end,position[body.exit.value]);
            if (body.exit != terminal_exit && sibling.exit != terminal_exit &&
                sibling.exit != body.exit) {
              body.end = 0;
            } else {
              if (body.exit == terminal_exit) body.exit = sibling.exit;
              body.end = sibling.end;
              body.transfers += sibling.transfers;
            }
          }
        }
      }
      if (!staged.empty()) {
        // A barrier or mismatched completion on either side invalidates
        // the entire candidate, including the other arm's local joins.
        if (body.end) {
          for (auto join : staged) local_fork[join.end] = {join.first};
          has_local_forks = true;
        }
        staged.clear();
      }
      ends[at] = body.end;
      result.scopes[at] = {body.transfers,body.exit};
    }
    if (!node.arc_count && node.termination == ControlTermination::kNormal) ++forest.transfer_count;
    // Even an adjacent continuation must have a label. A nested exit may
    // cross intervening executable statements inside its anchor.
    nested.Targets(id, [&](ControlNodeId target) {
      Require(position[target.value] > at);
      require_label(position[target.value]);
    });
  }
  std::reverse(result.guards.begin(),result.guards.end());
  if (scope) {
    const auto target = position[scope->declaration.value];
    // Keep a real landing at the declaration wide enough for its captures.
    // A synthetic label would strand earlier bindings inside a block that
    // ends here, even when the declaration has no incoming transfer.
    if (first[target] && first_capture < *first[target]) first[target] = first_capture;
  }
  std::uint32_t tree_end = 0;
  std::size_t depth=0,count=0;
  // CFG stackification uses block ends as forward labels (LLVM's
  // WebAssemblyCFGStackify is an independent reference, not a dependency).
  // Closing-order interval closure keeps maximal disjoint intervals in a
  // monotone stack. Every interval is pushed/popped once: O(V+E), no per-edge
  // ancestry walk. Crossing intervals widen; contained scopes remain intact.
  for(std::uint32_t stop=0;stop<size;++stop) {
    const auto id_at_stop = result.order[stop];
    const auto guard = result.targets[id_at_stop.value];
    if (guard) result.targets[id_at_stop.value].reset();
    if (stop < tree_end) continue;
    if (ends[stop] > stop + 1 && graph.Node(id_at_stop).arc_count == analysis::kMaxNormalSuccessors) {
      auto candidate = slice(stop);
      if (guard) {
        // An enclosing region did not claim this decision. Publish the
        // original early exit, leaving every sibling transfer live.
        const auto sibling = slice(guard->value);
        Require(sibling.end == candidate.end && sibling.transfers < candidate.transfers);
        candidate = {guard->value, candidate.transfers - sibling.transfers, result.order[guard->value]};
      }
      const bool resumes = candidate.exit != terminal_exit;
      const auto can_resume = [&](ControlNodeId next, std::uint32_t end) {
        return position[next.value] == end && !blocked(next) &&
            (!scope || next.value != scope->declaration.value) &&
            (!separate_completions || !linear_completion[next.value]);
      };
      bool publish = !resumes || can_resume(candidate.exit, candidate.end);
      if (resumes && !guard) {
        // A private terminal arm closes independently of the sibling's
        // eventual exit. Even if that exit is pinned or nonadjacent, the
        // root's other physical edge can resume at the sibling itself.
        // Keep the maximal proof intact for the reverse census. Only
        // retire transfers inside the selected interval and its entry edge.
        const auto arm = slice(stop + 1);
        if (arm.exit == terminal_exit && arm.end < candidate.end) {
          const auto sibling = result.order[arm.end];
          // With an adjacent final landing, a straight sibling has no
          // nonadjacent edges. A transfer in that slice witnesses a
          // decision even behind a prefix of linear evaluation sites.
          if ((!publish || slice(arm.end).transfers != 0) && can_resume(sibling, arm.end)) {
            candidate = {arm.end, arm.transfers + 1, sibling};
            publish = true;
          }
        }
      }
      if (publish) {
        tree_end = candidate.end;
        Require(candidate.transfers <= forest.transfer_count);
        forest.transfer_count -= candidate.transfers;
        result.decisions.push_back({stop,tree_end,resumes});
        if (has_local_forks) {
          for (auto rank = stop + 1; rank < tree_end; ++rank) {
            const auto fork = local_fork[rank].value;
            if (fork > stop) result.local_joins.push_back({fork,rank});
          }
        }
        // Only earlier sources can still require a label at the join.
        if (resumes && first[tree_end] && *first[tree_end] >= stop) first[tree_end].reset();
      }
    }
    if(!first[stop])continue;
    auto begin=*first[stop];
    // Every physical label enclosing the declaration must also enclose
    // its earliest capture. Closing a crossing interval can bring the
    // declaration into the label, so apply the same rule after each pop.
    const auto include_capture = [&](std::uint32_t start) {
      if (!scope) return start;
      const auto declaration = position[scope->declaration.value];
      return start <= declaration && declaration < stop ? std::min(start, first_capture) : start;
    };
    begin = include_capture(begin);
    while(depth) {
      const auto& previous=result.scopes[pending[depth-1].value];
      if(position[previous.target.value]<=begin)break;
      begin=include_capture(std::min(begin,previous.first));--depth;
    }
    const ForwardScopeId id{static_cast<std::uint32_t>(count++)};
    result.scopes[id.value]={begin,result.order[stop]};
    result.targets[result.order[stop].value]=id;
    result.next_opening[id.value]=result.openings[begin];result.openings[begin]=id;
    pending[depth++]=id;
  }
  if (scope) {
    const auto label = result.targets[scope->declaration.value];
    Require(!label || result.scopes[label->value].first <= first_capture);
  }
  result.scopes.resize(count);result.next_opening.resize(count);
  return forest;
}
std::size_t VerifyForwardComponents(ControlGraphView graph,std::span<const ControlNodeId> entries,
    const ForwardLayout& layout,std::span<const ForwardComponent> components,std::span<const NestedForwardExit> exits) {
  const auto size=graph.NodeCount();
  Require(size && size<std::numeric_limits<std::uint32_t>::max() && !entries.empty() && entries.size()==components.size() && layout.order.size()==size &&
      layout.targets.size()==size && layout.openings.size()==size &&
      layout.next_opening.size()==layout.scopes.size());
  std::vector<std::uint32_t> position;
  std::vector<std::uint8_t> seen,opened;
  std::vector<ForwardScopeId> active;
  const NestedExitIndex nested(exits, size);
  position.resize(size);seen.resize(size);opened.resize(layout.scopes.size());
  active.resize(layout.scopes.size());
  // Reconstruct lexical ownership in the position pass. A header's
  // parent is already indexed when its body opens.
  std::optional<PhaseArena> scratch;
  if (!layout.guards.empty()) {
    Require(layout.guards.size() < size);
    scratch.emplace();
  }
  std::pmr::vector<std::uint32_t> owners(scratch ? &*scratch : std::pmr::null_memory_resource());
  if (scratch) owners.reserve(size);
  std::uint32_t parent = 0, next_guard = 0;
  for(std::uint32_t i=0;i<size;++i) {
    const auto node=layout.order[i];Require(node.value<size && !seen[node.value]);
    seen[node.value]=1;position[node.value]=i;
    if (layout.guards.empty()) continue;
    while (parent && layout.guards[parent-1].end == i)
      parent = owners[layout.guards[parent-1].first];
    owners.push_back(parent);
    if (next_guard < layout.guards.size() && layout.guards[next_guard].first == i) {
      const auto stop = layout.guards[next_guard].end;
      Require(i+1 < stop && stop < size);
      // Earlier sibling guards may have already closed inside a
      // common prefix. Only the active parent bounds this interval.
      if (parent) Require(stop <= layout.guards[parent-1].end);
      parent = ++next_guard;
    }
  }
  Require(!parent && next_guard == layout.guards.size());
  const std::span<const std::uint32_t> arm = owners;
  std::uint32_t total=0;
  for(std::size_t c=0;c<components.size();++c) {
    const auto& part=components[c];
    Require(part.first==total && part.count && part.count<=size-total &&
        part.entry==entries[c] && part.entry.value<size && layout.order[total]==part.entry);
    total+=part.count;
  }
  Require(total==size);
  std::fill(seen.begin(),seen.end(),0);
  // Independently replay local interval openings in forward order.
  // No auxiliary columns for ordinary forests without nested joins.
  struct LocalBoundary {
    std::uint32_t end, outside;
  };
  std::vector<std::uint32_t> landing;
  std::vector<LocalBoundary> local;
  std::uint32_t outstanding = 0;
  if (!layout.local_joins.empty()) {
    landing.resize(size);
    std::uint32_t previous = 0;
    for (const auto& join : layout.local_joins) {
      Require(join.first < join.end && join.end < size && join.end > previous &&
              !landing[join.first]);
      landing[join.first] = join.end;
      previous = join.end;
    }
  }
  std::size_t guard_index = 0;
  std::size_t component=0;
  std::size_t depth=0,arcs=0,transfers=0,tree=0;
  std::uint32_t tree_end = 0;
  bool resumes = false, reached_exit = false;
  for(std::uint32_t i=0;i<size;++i) {
    const auto id=layout.order[i];
    if(i==components[component].first+components[component].count){Require(!depth);++component;}
    Require(component<components.size());const auto& part=components[component];
    const auto end=part.first+part.count;
    if(i==part.first){Require(!seen[id.value]);seen[id.value]=1;}
    Require(seen[id.value]);
    // Independently check coverage, containment and unique incoming
    // ownership. Never trust the builder's subtree end recurrence.
    const auto* guard = guard_index < layout.guards.size() && layout.guards[guard_index].first == i
        ? &layout.guards[guard_index++] : nullptr;
    const bool interior = i < tree_end;
    if (guard) {
      Require(!interior && guard->end < end && !seen[layout.order[i+1].value]);
      const auto stop = layout.order[guard->end].value;
      const bool inherited = arm[i] && layout.guards[arm[i]-1].end == guard->end;
      Require(bool(seen[stop]) == (inherited || layout.targets[stop].has_value()));
    }
    if (interior) Require(!layout.targets[id.value] && !layout.openings[i]);
    if (tree < layout.decisions.size() && layout.decisions[tree].first == i) {
      const auto region = layout.decisions[tree++];
      tree_end = region.end;
      resumes = region.resumes;
      reached_exit = false;
      Require(!interior && i + 1 < tree_end && tree_end <= end &&
              graph.Node(id).arc_count == analysis::kMaxNormalSuccessors);
      Require(!guard);
      if (!arm.empty() && arm[i]) {
        const auto limit = layout.guards[arm[i]-1].end;
        Require(tree_end <= limit && (!resumes || tree_end < limit));
      }
      if (resumes) Require(tree_end < end);
      else Require(tree_end == end || (!arm.empty() && arm[i] && tree_end == layout.guards[arm[i]-1].end) ||
                   layout.targets[layout.order[tree_end].value].has_value());
    }
    // Count distinct, not-yet-visited children, excluding explicit
    // joins. No edge inside a local fork may cross its end, so every
    // child pending before the fork must still be pending at its join.
    // A smaller count exposes a side entry even with unique indegrees.
    if (!local.empty() && local.back().end == i) {
      Require(seen[id.value] == 2 && outstanding == local.back().outside);
      local.pop_back();
    } else if (interior) {
      Require(outstanding);
      --outstanding;
    }
    if (!landing.empty() && landing[i]) {
      const auto stop = landing[i];
      Require(interior && stop < (local.empty() ? tree_end : local.back().end) &&
              !seen[layout.order[stop].value] &&
              graph.Successors(id).arc_count == analysis::kMaxNormalSuccessors);
      local.push_back({stop,outstanding});
    }
    if(const auto scope=layout.targets[id.value]) {
      Require(scope->value<layout.scopes.size() && depth && active[depth-1]==*scope &&
          layout.scopes[scope->value].target==id);--depth;
    }
    for(auto scope=layout.openings[i];scope;scope=layout.next_opening[scope->value]) {
      Require(scope->value<layout.scopes.size() && !opened[scope->value]);
      const auto& region=layout.scopes[scope->value];
      Require(region.first==i && region.target.value<size && position[region.target.value]>i && position[region.target.value]<end &&
          layout.targets[region.target.value]==scope);
      if (!arm.empty()) Require(arm[i] == arm[position[region.target.value]]);
      if(depth)Require(position[region.target.value]<position[layout.scopes[active[depth-1].value].target.value]);
      opened[scope->value]=1;active[depth++]=*scope;
    }
    const auto node=graph.Node(id);
    Require(node.first_arc.value<=graph.ArcCount() &&
        node.arc_count<=graph.ArcCount()-node.first_arc.value && node.arc_count<=graph.ArcCount()-arcs);
    arcs+=node.arc_count;
    if (guard) Require(node.arc_count == analysis::kMaxNormalSuccessors);
    if (i < tree_end || guard || (!arm.empty() && arm[i])) {
      Require(node.arc_count <= analysis::kMaxNormalSuccessors &&
              ControlCompletions(node).AllowsLinearRegion(node) &&
              (node.arc_count || node.IsSourceTerminal()));
    }
    if (!node.arc_count && node.termination == ControlTermination::kNormal) ++transfers;
    const auto verify_target = [&](ControlNodeId target, bool nested_exit) {
      Require(target.value < size && position[target.value] > i && position[target.value] < end);
      if (i < tree_end) {
        Require(!nested_exit);
        if (!local.empty()) {
          Require(position[target.value] <= local.back().end);
          if (position[target.value] == local.back().end) {
            seen[target.value] = seen[target.value] ? 2 : 1;
            return;
          }
        }
        if (resumes && position[target.value] == tree_end) {
          reached_exit = true;
          seen[target.value] = 1;
          return;
        }
        Require(position[target.value] < tree_end && !seen[target.value]);
        ++outstanding;
        seen[target.value] = 1;
        return;
      }
      seen[target.value] = 1;
      if (nested_exit || position[target.value] != i + 1) {
        if (!nested_exit) ++transfers;
        const auto scope = layout.targets[target.value];
        Require(scope && scope->value < layout.scopes.size() && layout.scopes[scope->value].first <= i);
      }
    };
    for(std::uint32_t e=0;e<node.arc_count;++e) {
      const auto edge=graph.Arc({node.first_arc.value+e});
      Require(edge.source == id && edge.successor == e);
      if (guard) {
        Require(edge.target.value < size &&
                (position[edge.target.value] == i+1 || position[edge.target.value] == guard->end));
        if (e) Require(graph.Arc(node.first_arc).target != edge.target);
        seen[edge.target.value] = 1;
      } else {
        if (!arm.empty()) Require(edge.target.value < size && arm[i] == arm[position[edge.target.value]]);
        verify_target(edge.target, false);
      }
    }
    nested.Targets(id, [&](ControlNodeId target) {
      // A projected transfer may neither originate inside an isolated
      // guard nor create an additional entry into its body.
      if (!arm.empty()) Require(!guard && !arm[i] && target.value < size && !arm[position[target.value]]);
      verify_target(target, true);
    });
    if (i + 1 == tree_end) Require(!outstanding && reached_exit == resumes);
  }
  Require(!depth && local.empty() && arcs==graph.ArcCount() && tree == layout.decisions.size());
  for(const auto used:opened){Require(used);}
  return transfers;
}
ForwardLayout BuildForwardLayout(ControlGraphView graph,ControlNodeId entry) {
  return BuildForwardForestLayout(graph,{&entry,1}).layout;
}
void VerifyForwardLayout(ControlGraphView graph,ControlNodeId entry,
    const ForwardLayout& layout) {
  Require(graph.NodeCount()<std::numeric_limits<std::uint32_t>::max());
  const ForwardComponent component{entry,0,static_cast<std::uint32_t>(graph.NodeCount())};
  VerifyForwardComponents(graph,{&entry,1},layout,{&component,1});
}
void VerifyForwardForestLayout(ControlGraphView graph,std::span<const ControlNodeId> entries,
    const ForwardForestLayout& forest,std::span<const NestedForwardExit> exits) {
  Require(VerifyForwardComponents(graph,entries,forest.layout,forest.components,exits) == forest.transfer_count);
}
}
