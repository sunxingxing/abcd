// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "forward_value_regions.h"

#include <algorithm>
#include <bit>
#include <limits>

#include "../analysis/dominator_builder.h"
#include "../phase_arena.h"

namespace abcd::source {
struct ForwardValueRegions {
  std::vector<ForwardValueRegion> regions;
  ControlPlan outer;
  std::vector<ControlNodeId> outer_nodes;
};
namespace {
using analysis::BlockId;
using analysis::EdgeId;
using Error = ControlError;

void Require(bool condition) {
  if (!condition) throw Error::kInvalidGraph;
}

template <typename T> std::size_t Bytes(const std::vector<T>& vector) {
  return vector.capacity() * sizeof(T);
}

template<class Adjacency>
analysis::DominatorTree Dominators(Adjacency graph, BlockId root) try {

  auto built = analysis::detail::DominatorBuilder(graph, root).Build();
  if (auto* tree = std::get_if<analysis::DominatorTree>(&built)) {
    return std::move(*tree);
  }
  throw std::get<analysis::DominatorError>(built);
} catch (analysis::DominatorError error) {
  if (error == analysis::DominatorError::kResourceLimit) throw Error::kResourceLimit;
  if (error == analysis::DominatorError::kWorkLimit) throw Error::kWorkLimit;
  throw Error::kInvalidGraph;
} catch (const std::bad_alloc&) {
  throw Error::kResourceLimit;
}

struct BoundaryAdjacency {
  ControlGraphView graph;
  std::span<const std::uint32_t> added_offsets;
  std::span<const BlockId> added_targets;

  std::size_t Size() const { return graph.NodeCount(); }
  bool Valid(std::uint32_t node) const {
    const auto row = graph.Node({node});
    return row.first_arc.value <= graph.ArcCount() &&
        row.arc_count <= graph.ArcCount() - row.first_arc.value;
  }
  std::size_t Count(std::uint32_t node) const {
    return graph.Node({node}).arc_count + added_offsets[node + 1] - added_offsets[node];
  }
  bool ValidEdge(std::uint32_t node, std::size_t ordinal) const {
    const auto row = graph.Node({node});
    return ordinal >= row.arc_count ||
        graph.Arc({row.first_arc.value + static_cast<std::uint32_t>(ordinal)}).source.value == node;
  }
  BlockId Target(std::uint32_t node, std::size_t ordinal) const {
    const auto row = graph.Node({node});
    if (ordinal >= row.arc_count) return added_targets[added_offsets[node] + ordinal - row.arc_count];
    return {graph.Arc({row.first_arc.value + static_cast<std::uint32_t>(ordinal)}).target.value};
  }
};

struct EntryAdjacency {
  BoundaryAdjacency original;
  std::span<const ControlNodeId> entries;
  analysis::DominatorAdjacency incoming;
  std::span<const std::uint32_t> entry_counts;

  std::size_t Size() const { return original.Size() + 1; }
  bool Valid(std::uint32_t) const { return true; }
  std::size_t Count(std::uint32_t node) const {
    return node == original.Size() ? entries.size() : original.Count(node);
  }
  BlockId Target(std::uint32_t node, std::size_t ordinal) const {
    return node == original.Size() ? BlockId{entries[ordinal].value} : original.Target(node, ordinal);
  }
  std::size_t PredecessorCount(std::uint32_t node) const {
    if (node == original.Size()) return 0;
    return incoming.offsets[node + 1] - incoming.offsets[node] + entry_counts[node];
  }
  std::uint32_t PredecessorAt(std::uint32_t node, std::size_t ordinal) const {
    const auto position = incoming.offsets[node] + ordinal;
    return position < incoming.offsets[node + 1] ? incoming.successors[position].value :
                                                   static_cast<std::uint32_t>(original.Size());
  }
};

struct Boundaries {
  analysis::DominatorTree entry;
  analysis::DominatorTree exit;
};

Boundaries IndexBoundaries(ControlGraphView graph, std::span<const ControlNodeId> entries,
    std::span<const NestedForwardTransfer> transfers) {
  const auto size = graph.NodeCount();
  Require(size && !entries.empty() &&
      size + graph.ArcCount() + entries.size() + transfers.size() < std::numeric_limits<std::uint32_t>::max());
  const BlockId boundary{static_cast<std::uint32_t>(size)};
  std::vector<std::uint32_t> offsets, cursor, incoming_offsets, entry_counts;
  std::vector<BlockId> added, incoming;
  offsets.resize(size + 1);
  added.resize(transfers.size());
  entry_counts.resize(size);
  for (const auto& transfer : transfers) {
    Require(transfer.source.value < size && transfer.exit.anchor.value < size && transfer.exit.target.value < size);
    ++offsets[transfer.exit.anchor.value + 1];
  }
  if (!transfers.empty()) {
    // The inverse adjacency pass overwrites all cursors, including
    // the virtual exit. Reuse its allocation for the transfer rows.
    cursor.resize(size + 1);
    for (std::size_t node = 0; node < size; ++node) {
      cursor[node] = offsets[node];
      offsets[node + 1] += offsets[node];
    }
    for (const auto& transfer : transfers) {
      added[cursor[transfer.exit.anchor.value]++] = {transfer.exit.target.value};
    }
  }
  for (const auto entry : entries) {
    Require(entry.value < size);
    ++entry_counts[entry.value];
  }
  const BoundaryAdjacency original{graph, offsets, added};
  try {
    analysis::detail::IndexDominatorPredecessors(original, true,
        [&](auto& vector, std::size_t count) { vector.resize(count); },
        incoming_offsets, incoming, cursor);
  } catch (analysis::DominatorError error) {
    if (error == analysis::DominatorError::kResourceLimit) throw Error::kResourceLimit;
    throw Error::kInvalidGraph;
  }
  const analysis::DominatorAdjacency inverse{incoming_offsets, incoming};
  // Entry arcs originate at the forward root only. Reverse analysis borrows
  // the same physical inverse rows without admitting those synthetic arcs.
  return {Dominators(EntryAdjacency{original, entries, inverse, entry_counts}, boundary),
          Dominators(analysis::detail::TransposedDominatorAdjacency<BoundaryAdjacency>{original, inverse}, boundary)};
}

struct RegionMember { std::uint32_t region; ControlNodeId local; };

// A continuation can be another region's header. Only the strict
// interior and the entry acquire membership, never the continuation.
using Membership = std::optional<RegionMember>;
void IndexRegion(std::span<Membership> members, const ForwardValueRegion& region,
                 std::size_t index) {
  const auto& blocks = region.blocks;
  Require(index < members.size() && index <= std::numeric_limits<std::uint32_t>::max() &&
      blocks.size() >= 2 && blocks.size() <= members.size() &&
      blocks.back().value < members.size());
  for (std::uint32_t i = 0; i + 1 < blocks.size(); ++i) {
    const auto original = blocks[i];
    Require(original != blocks.back() && original.value < members.size() && !members[original.value]);
    members[original.value] = RegionMember{static_cast<std::uint32_t>(index), {i}};
  }
}

struct Projection {
  std::vector<ControlVertex> blocks;
  std::vector<ControlLink> arcs;
  // Absent only on an atom's synthetic edge to its real continuation.
  std::vector<std::optional<EdgeId>> originals;

  ControlGraphView View(ControlGraphView graph) const {
    return ControlGraphView(ControlProjection{graph.Revision(), graph.CfgRevision(), blocks, arcs});
  }
};

Projection LocalProjection(ControlGraphView graph, const ForwardValueRegion& region,
    std::size_t index, std::span<const Membership> members) {
  Projection local;
  const auto count = static_cast<std::uint32_t>(region.blocks.size() - 1);
  local.blocks.resize(region.blocks.size());
  std::uint32_t arcs = 0;
  for (std::uint32_t i = 0; i < count; ++i) {
    auto node = graph.Node(region.blocks[i]);
    // A genuine abrupt or exitless port prevents this region from having a
    // single continuation. Every operation remains in exactly one real block.
    Require(node.arc_count && node.termination == ControlTermination::kNormal &&
        (graph.Kind() != ControlViewKind::kProjection || node.prefix == ControlPrefixPlacement::kLinear));
    const auto degree = node.arc_count;
    node.first_arc = {arcs};
    local.blocks[i] = node;
    arcs += degree;
  }
  local.blocks[count] = {{arcs}, 0};
  local.arcs.resize(arcs);
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto node = graph.Node(region.blocks[i]);
    for (std::uint32_t j = 0; j < node.arc_count; ++j) {
      const EdgeId site{node.first_arc.value + j};
      const auto arc = graph.Arc({site.value});
      const auto target = members[arc.target.value];
      Require(arc.target == region.blocks.back() || (target && target->region == index));
      const auto inside = local.blocks[i].first_arc.value + j;
      local.arcs[inside] = {{i}, arc.target == region.blocks.back() ? ControlNodeId{count} : target->local,
          arc.kind, arc.successor};
    }
  }
  return local;
}

struct EnclosingProjection {
  Projection graph;
  std::vector<ControlNodeId> originals, entries;
  std::vector<NestedForwardTransfer> transfers;
};

EnclosingProjection OuterProjection(ControlGraphView graph, std::span<const ForwardValueRegion> regions,
    std::span<const Membership> members, std::span<const ControlNodeId> entries,
    std::span<const NestedForwardTransfer> transfers) {
  EnclosingProjection outer;
  std::vector<std::optional<ControlNodeId>> position;
  std::vector<std::optional<std::size_t>> continuations;
  position.resize(graph.NodeCount());
  continuations.resize(graph.NodeCount());
  for (std::size_t r = 0; r < regions.size(); ++r) {
    const auto join = regions[r].blocks.back();
    Require(!continuations[join.value]);
    continuations[join.value] = r;
  }
  // Independent entry/exit census on every original edge. The continuation
  // has no external predecessor, so a contracted atom's sole successor can
  // remain adjacent without a synthetic transfer carrying a fictitious edge.
  for (std::uint32_t i = 0; i < graph.ArcCount(); ++i) {
    const auto arc = graph.Arc({i});
    const auto from = members[arc.source.value], to = members[arc.target.value];
    if (const auto continuation = continuations[arc.target.value])
      Require(from && from->region == *continuation);
    if (to && to->local.value) Require(from && from->region == to->region);
  }
  std::uint32_t count = 0, arcs = 0;
  for (std::uint32_t i = 0; i < graph.NodeCount(); ++i) {
    if (members[i] && members[i]->local.value) continue;
    position[i] = ControlNodeId{count++};
    arcs += members[i] ? 1 : graph.Node({i}).arc_count;
  }
  outer.originals.resize(count);
  outer.graph.blocks.resize(count);
  outer.graph.arcs.resize(arcs);
  outer.graph.originals.resize(arcs);
  std::uint32_t first = 0;
  for (std::uint32_t i = 0; i < graph.NodeCount(); ++i) {
    if (!position[i]) continue;
    const auto id = *position[i];
    outer.originals[id.value] = {i};
    if (const auto member = members[i]) {
      const auto target = position[regions[member->region].blocks.back().value];
      Require(target.has_value());
      outer.graph.blocks[id.value] = {{first}, 1};
      outer.graph.arcs[first++] = {id, *target, analysis::FlowEdgeKind::kFallthrough, 0};
      continue;
    }
    auto node = graph.Node({i});
    const auto original = node.first_arc.value;
    node.first_arc = {first};
    outer.graph.blocks[id.value] = node;
    for (std::uint32_t j = 0; j < node.arc_count; ++j) {
      const auto arc = graph.Arc({original + j});
      const auto target = position[arc.target.value];
      Require(target.has_value());
      outer.graph.arcs[first] = {id, *target, arc.kind, arc.successor};
      outer.graph.originals[first++] = EdgeId{original + j};
    }
  }
  Require(first == arcs);
  const auto retain = [&](ControlNodeId node, bool enters_region) {
    Require(node.value < position.size() && position[node.value] && !continuations[node.value] &&
        (enters_region || !members[node.value]));
    return *position[node.value];
  };
  outer.entries.resize(entries.size());
  outer.transfers.resize(transfers.size());
  for (std::size_t i = 0; i < entries.size(); ++i) {
    outer.entries[i] = retain(entries[i], true);
  }
  for (std::size_t i = 0; i < transfers.size(); ++i) {
    const auto& transfer = transfers[i];
    outer.transfers[i] = {retain(transfer.source, false),
        {retain(transfer.exit.anchor, false), retain(transfer.exit.target, true)}, transfer.replaces_port};
  }
  return outer;
}

template <typename Map>
ControlNode Translate(ControlNode node, analysis::WorkBlockId block, Map map) {
  const auto optional = [&](std::optional<ControlId> id) {
    return id ? std::optional{map(*id)} : std::nullopt;
  };
  node.block = block;
  node.next = optional(node.next);
  if (node.arms) node.arms = ControlArms{optional(node.arms->taken), optional(node.arms->fallthrough)};
  if (auto& decision = node.decision) {
    decision->evaluate = map(decision->evaluate);
    decision->join = map(decision->join);
    decision->predicate = optional(decision->predicate);
  }
  return node;
}

ControlPlan Publish(ControlGraphView graph, std::shared_ptr<const ForwardValueRegions> certificate,
    const EnclosingProjection& projection, std::span<const Membership> members,
    bool verify_local) {
  const auto& outer = certificate->outer;
  const auto size = graph.NodeCount();
  const auto compact = projection.originals.size();
  Require(outer.forward_regions && outer.nodes.size() >= compact &&
      outer.nodes.size() - compact + size < std::numeric_limits<std::uint32_t>::max());
  const auto map = [&](ControlId id) {
    Require(id.value < outer.nodes.size());
    return ControlId{id.value < compact ? projection.originals[id.value].value :
        static_cast<std::uint32_t>(id.value - compact + size)};
  };
  const auto original = [&](std::uint32_t id) {
    Require(id < compact);
    return projection.originals[id].value;
  };
  ControlPlan plan;
  plan.view = graph.Kind();
  plan.revision = graph.Revision();
  plan.cfg_revision = graph.CfgRevision();
  plan.entry = map(outer.entry);
  plan.nodes.resize(outer.nodes.size() - compact + size);
  plan.edges.resize(graph.ArcCount());
  for (std::uint32_t i = 0; i < outer.nodes.size(); ++i) {
    const auto& input = outer.nodes[i];
    auto node = Translate(input, {original(input.block.value)}, map);
    if (auto* transfer = std::get_if<RegionTransfer>(&node.synthetic)) {
      if (auto* edge = std::get_if<EdgeId>(&transfer->source)) {
        Require(edge->value < projection.graph.originals.size() && projection.graph.originals[edge->value]);
        *edge = *projection.graph.originals[edge->value];
      } else {
        auto* block = std::get_if<analysis::WorkBlockId>(&transfer->source);
        Require(block != nullptr);
        block->value = original(block->value);
      }
    }
    plan.nodes[map({i}).value] = std::move(node);
  }
  Require(outer.edges.size() == projection.graph.originals.size());
  for (std::size_t i = 0; i < outer.edges.size(); ++i) {
    if (const auto edge = projection.graph.originals[i])
      plan.edges[edge->value] = {*edge, map(outer.edges[i].owner), outer.edges[i].placement};
  }
  for (std::size_t r = 0; r < certificate->regions.size(); ++r) {
    const auto& region = certificate->regions[r];
    const auto map_inside = [&](ControlId id) {
      Require(id.value < region.blocks.size());
      return ControlId{region.blocks[id.value].value};
    };
    const ControlId root{0}, join{static_cast<std::uint32_t>(region.blocks.size() - 1)};
    Require(region.control.nodes.size() == region.blocks.size() &&
        region.control.nodes.front().next == join);
    if (verify_local) {
      const auto local = LocalProjection(graph, region, r, members);
      VerifyControlSkeleton(local.View(graph), {&root, 1}, region.control);
    }
    std::size_t placed = 0;
    for (std::uint32_t i = 0; i < join.value; ++i) {
      const auto id = region.blocks[i];
      const auto next = plan.nodes[id.value].next;
      auto node = Translate(region.control.nodes[i], {id.value}, map_inside);
      if (i == root.value) {
        Require(next && plan.nodes[next->value].block.value == region.blocks.back().value);
        node.next = next;
      }
      plan.nodes[id.value] = std::move(node);
      const auto block = graph.Node(id);
      for (std::uint32_t j = 0; j < block.arc_count; ++j) {
        Require(placed < region.control.edges.size());
        const EdgeId edge{block.first_arc.value + j};
        const auto input = region.control.edges[placed++];
        plan.edges[edge.value] = {edge, map_inside(input.owner), input.placement};
      }
    }
    Require(placed == region.control.edges.size());
  }
  auto forward = std::make_shared<ForwardRegions>();
  const auto& original_forward = *outer.forward_regions;
  forward->regions.resize(original_forward.regions.size());
  forward->entries.resize(original_forward.entries.size());
  for (std::size_t i = 0; i < forward->regions.size(); ++i) {
    auto region = original_forward.regions[i];
    region.body = map(region.body);
    region.wrapper = map(region.wrapper);
    if (region.target) region.target->value = original(region.target->value);
    if (region.prefix) region.prefix->value = original(region.prefix->value);
    forward->regions[i] = region;
  }
  for (std::size_t i = 0; i < forward->entries.size(); ++i) {
    forward->entries[i] = map(original_forward.entries[i]);
  }
  forward->outer = original_forward.outer;
  forward->components.resize(original_forward.components.size());
  for (std::size_t i = 0; i < forward->components.size(); ++i) {
    auto component = original_forward.components[i];
    component.entry.value = original(component.entry.value);
    forward->components[i] = component;
  }
  forward->value_regions = std::move(certificate);
  plan.forward_regions = std::move(forward);
  return plan;
}
}  // namespace

static std::optional<ControlPlan> BuildRegions(ControlGraphView view,
    std::span<const std::uint8_t> joins, std::span<const ControlNodeId> entries,
    std::span<const NestedForwardTransfer> transfers, std::optional<ForwardCaptureScopeDemand> scope = {},
    std::span<const std::uint8_t> phased_joins = {}, ForwardOrderGroups groups = {}) {
  const auto size = view.NodeCount();
  if (!joins.empty()) Require(joins.size() == size);
  if (!phased_joins.empty()) Require(phased_joins.size() == size);
  const auto boundaries = IndexBoundaries(view, entries, transfers);
  const auto& dom = boundaries.entry.nodes;
  const auto& post = boundaries.exit.nodes;
  const bool projected = view.Kind() == ControlViewKind::kProjection;
  // Both normal and phased joins can own a nested conditional. Keep
  // capture-sensitive layouts with their existing lexical owner.
  const bool normal_envelopes = !joins.empty() && !scope && phased_joins.empty();
  const bool enclosing = !phased_joins.empty() || normal_envelopes;
  PhaseArena scratch;
  std::pmr::vector<ControlNodeId> order{&scratch};
  std::pmr::vector<std::optional<ControlNodeId>> end{&scratch};
  std::pmr::vector<std::uint32_t> prefix{&scratch}, barriers{&scratch};
  // Only newly eligible enclosing layouts need the extra completion
  // boundary. An empty column means no such boundary was encountered.
  std::pmr::vector<std::uint32_t> protected_prefix{&scratch};
  enum class Boundary : std::uint8_t { kNone, kLanding, kExcluded, kOwned };
  std::pmr::vector<Boundary> blocked{&scratch};
  order.resize(size + 2);
  end.resize(size);
  prefix.resize(size + 3);
  barriers.resize(size + 3);
  blocked.resize(size);
  for (const auto& transfer : transfers) {
    blocked[transfer.source.value] = blocked[transfer.exit.anchor.value] = Boundary::kExcluded;
    auto& landing = blocked[transfer.exit.target.value];
    if (landing == Boundary::kNone) landing = Boundary::kLanding;
  }
  for (std::uint32_t h = 0; h < size; ++h) {
    Require(dom[h].begin != 0);
    order[dom[h].begin] = {h};
    const auto j = post[h].parent;
    const auto node = view.Node({h});
    if (node.prefix != ControlPrefixPlacement::kLinear) blocked[h] = Boundary::kExcluded;
    if (normal_envelopes && projected &&
        (ControlCompletions(node).Protected() || node.lexical_store || node.yield_return_test)) {
      if (protected_prefix.empty()) protected_prefix.resize(size + 3);
      protected_prefix[dom[h].begin + 1] = 1;
    }
    if (node.arc_count == analysis::kMaxNormalSuccessors && j && j->value < size &&
        (joins.empty() || joins[j->value]) && dom[j->value].parent == BlockId{h}) end[h] = ControlNodeId{j->value};
  }
  for (std::size_t i = 2; i <= size + 1; ++i) {
    prefix[i + 1] = prefix[i] + end[order[i].value].has_value();
    if (!protected_prefix.empty()) protected_prefix[i + 1] += protected_prefix[i];
    barriers[i + 1] = barriers[i] + (blocked[order[i].value] != Boundary::kNone);
  }
  auto proof = std::make_shared<ForwardValueRegions>();
  proof->regions.reserve(prefix.back());
  const auto propose = [&](std::uint32_t h, bool allow_enclosing) {
    const auto j = *end[h];
    const auto& first = dom[h];
    const auto& stop = dom[j.value];
    // Mutual immediate dominance/postdominance supplies a closed interval in
    // the dominance tree, excluding the continuation's entire subtree.
    // A selection can need its enclosing interval to own a live join
    // value and its nested predicates. Visit the enclosing candidate first;
    // its blocks are assigned once and exclude the continuation.
    const auto interior = [&](const auto& counts) {
      return counts[first.end] - counts[first.begin] - (counts[stop.end] - counts[stop.begin]);
    };
    const auto nested = interior(prefix);
    if (nested > 1 && !protected_prefix.empty() && interior(protected_prefix)) return;
    const auto blocks = first.end - first.begin - (stop.end - stop.begin);
    const auto outside = interior(barriers);
    // A nested forward transfer can enter the atom at its original header.
    // Sources, anchors, interior landings and independent join entries still
    // belong to the outer projection.
    const auto entry_landings = blocked[h] == Boundary::kLanding ? 1U : 0U;
    const bool live_join = allow_enclosing &&
        (normal_envelopes ? joins[j.value] : phased_joins[j.value]);
    if ((nested != 1 && !live_join) || blocks < 2 || (projected &&
        (outside != entry_landings || blocked[j.value] != Boundary::kNone))) return;
    auto& region = proof->regions.emplace_back();
    region.blocks.resize(blocks + 1);
    auto output = std::copy(order.begin() + first.begin, order.begin() + stop.begin, region.blocks.begin());
    std::copy(order.begin() + stop.end, order.begin() + first.end, output);
    region.blocks.back() = j;
    if (allow_enclosing) for (const auto member : std::span(region.blocks).first(blocks)) {
      Require(blocked[member.value] != Boundary::kOwned);
      blocked[member.value] = Boundary::kOwned;
    }
  };
  for (std::uint32_t i = 0; i < size; ++i) {
    const auto h = enclosing ? order[i + 2].value : i;
    if (end[h] && blocked[h] != Boundary::kOwned) propose(h, enclosing);
  }
  if (proof->regions.empty()) return {};
  const ControlId root{0};
  const auto prepare = [&](ForwardValueRegion& region, std::size_t i,
                           std::span<const Membership> proposed_members) {
    const auto membership = groups.At(region.blocks.front());
    // An atom preserves the activation of its constituent statements. Its
    // continuation stays in the enclosing layout with its own membership.
    if (!groups.offsets.empty() && std::ranges::any_of(std::span(region.blocks).first(region.blocks.size() - 1),
        [&](auto node) { return !std::ranges::equal(groups.At(node), membership); })) return false;
    try {
      const auto local = LocalProjection(view, region, i, proposed_members);
      region.control = BuildControlSkeleton(local.View(view), {&root, 1});
      if (region.control.nodes.front().next != ControlId{static_cast<std::uint32_t>(region.blocks.size() - 1)}) return false;
    } catch (Error error) {
      if (error == Error::kResourceLimit || error == Error::kWorkLimit) throw;
      return false;
    } catch (const ControlFailure&) { return false; }
    return true;
  };
  // Use the final compact region number from the start. A rejected
  // proposal releases exactly its own cells before children are tried.
  // Verification constructs its own table from the published certificate.
  std::pmr::vector<Membership> members(size, &scratch);
  std::pmr::vector<ControlNodeId> inner{&scratch};
  const auto validate = [&](std::size_t begin, bool retain_children) {
    const auto proposals = std::span(proof->regions).subspan(begin);
    std::size_t kept = begin;
    for (std::size_t i = 0; i < proposals.size(); ++i) {
      auto& region = proposals[i];
      IndexRegion(members, region, kept);
      if (prepare(region, kept, members)) {
        if (kept != begin + i) proof->regions[kept] = std::move(region);
        ++kept;
        continue;
      }
      for (const auto id : std::span(region.blocks).first(region.blocks.size() - 1))
        members[id.value].reset();
      if (retain_children) {
        // The rejected envelope excluded every interior barrier and landing.
        // Return its strict interior to the same interval proof. Only disjoint
        // innermost intervals can be retried, never the failed header itself.
        for (const auto node : std::span(region.blocks).subspan(1, region.blocks.size() - 2)) {
          blocked[node.value] = Boundary::kNone;
          if (end[node.value]) inner.push_back(node);
        }
      }
    }
    proof->regions.resize(kept);
  };
  validate(0, enclosing);
  if (!inner.empty()) {
    const auto accepted = proof->regions.size();
    for (const auto node : inner) propose(node.value, false);
    if (proof->regions.size() != accepted) validate(accepted, false);
  }
  if (proof->regions.empty()) return {};
  auto outer = OuterProjection(view, proof->regions, members, entries, transfers);
  std::vector<analysis::WorkBlockId> captures;
  if (scope) {
    const auto project = [&](analysis::WorkBlockId node) {
      const auto original = std::lower_bound(outer.originals.begin(), outer.originals.end(),
          ControlNodeId{node.value});
      Require(original != outer.originals.end() && original->value == node.value);
      return analysis::WorkBlockId{static_cast<std::uint32_t>(original - outer.originals.begin())};
    };
    captures.resize(scope->captures.size());
    std::ranges::transform(scope->captures, captures.begin(), project);
    scope = ForwardCaptureScopeDemand{project(scope->declaration), captures};
  }
  ForwardOrderGroupIndex projected_groups;
  if (!groups.offsets.empty()) {
    projected_groups.count = groups.count;
    projected_groups.offsets.reserve(outer.originals.size() + 1);
    projected_groups.groups.reserve(groups.groups.size());
    for (auto node : outer.originals) {
      projected_groups.offsets.push_back(static_cast<std::uint32_t>(projected_groups.groups.size()));
      const auto membership = groups.At(node);
      projected_groups.groups.insert(projected_groups.groups.end(), membership.begin(), membership.end());
    }
    projected_groups.offsets.push_back(static_cast<std::uint32_t>(projected_groups.groups.size()));
  }
  proof->outer = BuildForwardControlView(outer.graph.View(view), outer.entries, outer.transfers, scope,
      projected_groups.View());
  // Translation is the last reader of the projection. Transfer its
  // original IDs to the certificate before exposing the plan.
  auto result = Publish(view, proof, outer, members, false);
  proof->outer_nodes = std::move(outer.originals);
  return result;
}

static std::vector<std::uint8_t> IndexForwardValueJoins(ControlGraphView view,
    std::span<const analysis::ValueDefinition> values) {
  std::vector<std::uint8_t> joins;
  for (const auto& value : values) {
    if (value.life != analysis::ValueLife::kLive) continue;
    if (const auto* phi = std::get_if<analysis::PhiDefinition>(&value.origin)) {
      if (joins.empty()) joins.resize(view.NodeCount());
      Require(phi->block.value < joins.size());
      joins[phi->block.value] = 1;
    }
  }
  return joins;
}
std::optional<ControlPlan> BuildForwardValueRegions(const analysis::ValueProgram& graph) {
  const ControlGraphView view(graph);
  const auto joins = IndexForwardValueJoins(view, graph.values);
  if (joins.empty()) return {};
  const ControlNodeId entry{0};
  return BuildRegions(view, joins, {&entry, 1}, {});
}
ControlPlan BuildScopedForwardControl(ControlGraphView view, std::span<const ControlNodeId> entries,
    std::span<const NestedForwardTransfer> transfers) {
  return BuildScopedForwardControl(view, entries, transfers, std::nullopt);
}
ControlPlan BuildScopedForwardControl(ControlGraphView view, std::span<const ControlNodeId> entries,
    std::span<const NestedForwardTransfer> transfers, std::optional<std::span<const analysis::ValueDefinition>> normal_values,
    std::optional<ForwardCaptureScopeDemand> scope,
    std::span<const analysis::ValueDefinition> phased_values, ForwardOrderGroups groups) {
  const auto joins = normal_values ? IndexForwardValueJoins(view, *normal_values) : std::vector<std::uint8_t>{};
  // The normal ControlPlan owner verifies its final mapped layout. Keep an
  // immediate projected replay where callers already depend on it.
  const bool verify_projection = !normal_values || !transfers.empty();
  try {
    if (!normal_values || !joins.empty()) {
      const auto phased_joins = IndexForwardValueJoins(view, phased_values);
      if (auto structured = BuildRegions(view, joins, entries, transfers, scope, phased_joins, groups)) {
        if (verify_projection) VerifyScopedForwardControl(view, entries, transfers, *structured);
        return std::move(*structured);
      }
    }
  } catch (ControlError error) {
    if (error == ControlError::kResourceLimit || error == ControlError::kWorkLimit) throw;
  }
  auto forward = BuildForwardControlView(view, entries, transfers, scope, groups);
  if (verify_projection) VerifyForwardControlView(view, entries, forward, transfers);
  return forward;
}
ForwardValueAnchor ValueRegionAnchor(const ForwardRegions& forward, ForwardScopeId scope) {
  Require(forward.value_regions != nullptr);
  const auto& proof = *forward.value_regions;
  const auto& regions = proof.outer.forward_regions->regions;
  Require(scope.value < regions.size());
  const auto& region = regions[scope.value];
  Require(region.prefix && region.prefix->value < proof.outer_nodes.size() &&
      (!region.target || region.target->value < proof.outer_nodes.size()));
  return {proof.outer_nodes[region.prefix->value],
      region.target ? std::optional{proof.outer_nodes[region.target->value]} : std::nullopt};
}
std::span<const ForwardValueRegion> LocalForwardValueRegions(const ForwardRegions& forward) {
  if (!forward.value_regions) return {};
  return forward.value_regions->regions;
}
static void VerifyRegions(ControlGraphView view, std::span<const ControlNodeId> entries,
    std::span<const NestedForwardTransfer> transfers, const ControlPlan& plan) {
  const auto proof = plan.forward_regions->value_regions;
  Require(proof && !proof->regions.empty() && plan.revision == view.Revision() &&
      plan.cfg_revision == view.CfgRevision() && plan.forwarding.empty() && !plan.switches && plan.loops.empty());
  PhaseArena scratch;
  std::pmr::vector<Membership> members(view.NodeCount(), &scratch);
  for (std::size_t i = 0; i < proof->regions.size(); ++i)
    IndexRegion(members, proof->regions[i], i);
  const auto outer = OuterProjection(view, proof->regions, members, entries, transfers);
  Require(proof->outer_nodes == outer.originals);
  VerifyForwardControlView(outer.graph.View(view), outer.entries, proof->outer, outer.transfers);
  const auto verified = Publish(view, proof, outer, members, true);
  const auto& published = *plan.forward_regions;
  const auto& expected = *verified.forward_regions;
  Require(plan.entry == verified.entry && plan.nodes == verified.nodes && plan.edges == verified.edges &&
      published.regions == expected.regions && published.entries == expected.entries && published.outer == expected.outer &&
      published.layout == ForwardLayout{} && published.components == expected.components);
}
void VerifyForwardValueRegions(const analysis::ValueProgram& graph, const ControlPlan& plan) {
  const ControlNodeId entry{0};
  VerifyRegions(ControlGraphView(graph), {&entry, 1}, {}, plan);
}
void VerifyScopedForwardControl(ControlGraphView view, std::span<const ControlNodeId> entries,
    std::span<const NestedForwardTransfer> transfers, const ControlPlan& plan) {
  if (plan.forward_regions && plan.forward_regions->value_regions) {
    VerifyRegions(view, entries, transfers, plan);
  } else {
    VerifyForwardControlView(view, entries, plan, transfers);
  }
}
}  // namespace abcd::source
