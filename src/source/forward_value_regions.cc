// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "forward_value_regions.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <type_traits>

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
  // Offsets of original arcs only when no synthetic transfers are present.
  std::vector<std::uint32_t> incoming;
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
          Dominators(analysis::detail::TransposedDominatorAdjacency<BoundaryAdjacency>{original, inverse}, boundary),
          std::move(incoming_offsets)};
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

// Only the row storage survives between siblings. A view expires at
// the next projection, including after a refused proposal. Its control
// skeleton owns translated IDs and never retains either borrowed span.
class LocalProjection {
 public:
  explicit LocalProjection(std::pmr::memory_resource* scratch) : blocks_(scratch), arcs_(scratch) {}

  ControlGraphView Project(ControlGraphView graph, const ForwardValueRegion& region,
                           std::size_t index, std::span<const Membership> members) {
    const auto count = static_cast<std::uint32_t>(region.blocks.size() - 1);
    blocks_.resize(region.blocks.size());
    arcs_.clear();
    bool abrupt = false, protected_site = false;
    // The header has two arms. Private returns and throws have no arcs.
    if (!arcs_.capacity()) arcs_.reserve(region.blocks.size());
    for (std::uint32_t i = 0; i < count; ++i) {
      auto node = graph.Node(region.blocks[i]);
      // Silent projection ports and iterator transfers cannot stand in
      // for a real source return or throw.
      Require(node.arc_count ? node.termination == ControlTermination::kNormal :
                               node.IsSourceTerminal());
      abrupt |= !node.arc_count;
      if (graph.Kind() == ControlViewKind::kProjection) {
        Require(node.prefix == ControlPrefixPlacement::kLinear);
        protected_site |= !ControlCompletions(node).AllowsLinearRegion(node);
      }
      const auto first = node.first_arc.value;
      Require(first <= graph.ArcCount() && node.arc_count <= graph.ArcCount() - first);
      node.first_arc = {static_cast<std::uint32_t>(arcs_.size())};
      blocks_[i] = node;
      for (std::uint32_t j = 0; j < node.arc_count; ++j) {
        const auto arc = graph.Arc({first + j});
        Require(arc.source == region.blocks[i] && arc.successor == j && arc.target.value < members.size());
        const auto& target = members[arc.target.value];
        const bool leaves = arc.target == region.blocks.back();
        Require(leaves || (target && target->region == index));
        arcs_.push_back({{i}, leaves ? ControlNodeId{count} : target->local, arc.kind, arc.successor});
      }
    }
    // Replay this boundary check during independent verification too.
    Require(!abrupt || !protected_site);
    blocks_[count] = {{static_cast<std::uint32_t>(arcs_.size())}, 0};
    return ControlGraphView(ControlProjection{graph.Revision(), graph.CfgRevision(), blocks_, arcs_});
  }

 private:
  std::pmr::vector<ControlVertex> blocks_;
  std::pmr::vector<ControlLink> arcs_;
};

struct EnclosingProjection {
  Projection graph;
  std::vector<ControlNodeId> originals, entries;
  std::vector<NestedForwardTransfer> transfers;
  std::optional<analysis::WorkBlockId> declaration;
  std::vector<analysis::WorkBlockId> captures;

  std::optional<ForwardCaptureScopeDemand> Scope() const {
    if (!declaration) return {};
    return ForwardCaptureScopeDemand{*declaration, captures};
  }
};

EnclosingProjection OuterProjection(ControlGraphView graph, std::span<const ForwardValueRegion> regions,
    std::span<const Membership> members, std::span<const ControlNodeId> entries,
    std::span<const NestedForwardTransfer> transfers,
    std::optional<ForwardCaptureScopeDemand> scope = {}) {
  EnclosingProjection outer;
  constexpr auto absent = std::numeric_limits<std::uint32_t>::max();
  Require(graph.NodeCount() < absent && regions.size() <= graph.NodeCount());
  struct Row {
    std::uint32_t position = absent;
    std::uint32_t continuation = absent;
  };
  PhaseArena scratch;
  std::pmr::vector<Row> rows(graph.NodeCount(), &scratch);
  const auto position = [&](std::uint32_t original) {
    Require(original < rows.size() && rows[original].position != absent);
    return ControlNodeId{rows[original].position};
  };
  for (std::size_t r = 0; r < regions.size(); ++r) {
    const auto join = regions[r].blocks.back();
    Require(rows[join.value].continuation == absent);
    rows[join.value].continuation = static_cast<std::uint32_t>(r);
  }
  // Independent entry/exit census on every original edge. The continuation
  // has no external predecessor, so a contracted atom's sole successor can
  // remain adjacent without a synthetic transfer carrying a fictitious edge.
  for (std::uint32_t i = 0; i < graph.ArcCount(); ++i) {
    const auto arc = graph.Arc({i});
    Require(arc.source.value < members.size() && arc.target.value < members.size());
    const auto& from = members[arc.source.value];
    const auto& to = members[arc.target.value];
    const auto continuation = rows[arc.target.value].continuation;
    if (continuation != absent) Require(from && from->region == continuation);
    if (to && to->local.value) Require(from && from->region == to->region);
  }
  std::uint32_t count = 0, arcs = 0;
  for (std::uint32_t i = 0; i < graph.NodeCount(); ++i) {
    if (members[i] && members[i]->local.value) continue;
    rows[i].position = count++;
    arcs += members[i] ? 1 : graph.Node({i}).arc_count;
  }
  outer.originals.resize(count);
  outer.graph.blocks.resize(count);
  outer.graph.arcs.resize(arcs);
  outer.graph.originals.resize(arcs);
  std::uint32_t first = 0;
  for (std::uint32_t i = 0; i < graph.NodeCount(); ++i) {
    if (rows[i].position == absent) continue;
    const ControlNodeId id{rows[i].position};
    outer.originals[id.value] = {i};
    if (const auto member = members[i]) {
      const auto target = position(regions[member->region].blocks.back().value);
      outer.graph.blocks[id.value] = {{first}, 1};
      outer.graph.arcs[first++] = {id, target, analysis::FlowEdgeKind::kFallthrough, 0};
      continue;
    }
    auto node = graph.Node({i});
    const auto original = node.first_arc.value;
    node.first_arc = {first};
    outer.graph.blocks[id.value] = node;
    for (std::uint32_t j = 0; j < node.arc_count; ++j) {
      const auto arc = graph.Arc({original + j});
      const auto target = position(arc.target.value);
      outer.graph.arcs[first] = {id, target, arc.kind, arc.successor};
      outer.graph.originals[first++] = EdgeId{original + j};
    }
  }
  Require(first == arcs);
  const auto retain = [&](ControlNodeId node, bool enters_region) {
    Require(node.value < rows.size() && rows[node.value].continuation == absent &&
        (enters_region || !members[node.value]));
    return position(node.value);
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
  // Capture endpoints can be continuations. Only an endpoint hidden
  // inside a contracted region lacks a valid outer position.
  if (scope) {
    outer.declaration = analysis::WorkBlockId{position(scope->declaration.value).value};
    outer.captures.reserve(scope->captures.size());
    for (const auto site : scope->captures)
      outer.captures.push_back({position(site.value).value});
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

// Construction writes the translated rows. Independent verification
// uses a const destination and checks the same rows in place, after
// rebuilding both projections and verifying their original edge owners.
template<class Plan, class Forward>
void MapRegions(ControlGraphView graph, const ForwardValueRegions& certificate,
    const EnclosingProjection& projection, std::span<const Membership> members,
    Plan& plan, Forward& forward, LocalProjection& local) {
  constexpr bool verify = std::is_const_v<Plan>;
  static_assert(verify == std::is_const_v<Forward>);
  const auto assign = [](auto& slot, auto value) {
    if constexpr (verify) Require(slot == value);
    else slot = std::move(value);
  };
  const auto prepare = [](auto& rows, std::size_t count) {
    if constexpr (verify) Require(rows.size() == count);
    else rows.resize(count);
  };
  const auto& outer = certificate.outer;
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
  assign(plan.view, graph.Kind());
  assign(plan.revision, graph.Revision());
  assign(plan.cfg_revision, graph.CfgRevision());
  assign(plan.entry, map(outer.entry));
  prepare(plan.nodes, outer.nodes.size() - compact + size);
  prepare(plan.edges, graph.ArcCount());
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
    const auto id = map({i}).value;
    if (id < size && members[id]) {
      // The outer atom contributes only its continuation. Its header
      // will be compared in full when translating the local skeleton.
      Require(members[id]->local.value == 0 && node.next.has_value());
      assign(plan.nodes[id].next, node.next);
      if constexpr (!verify) plan.nodes[id].block = node.block;
    } else {
      assign(plan.nodes[id], std::move(node));
    }
  }
  Require(outer.edges.size() == projection.graph.originals.size());
  for (std::size_t i = 0; i < outer.edges.size(); ++i) {
    if (const auto edge = projection.graph.originals[i])
      assign(plan.edges[edge->value], PlacedEdge{*edge, map(outer.edges[i].owner), outer.edges[i].placement});
  }
  for (std::size_t r = 0; r < certificate.regions.size(); ++r) {
    const auto& region = certificate.regions[r];
    const auto map_inside = [&](ControlId id) {
      Require(id.value < region.blocks.size());
      return ControlId{region.blocks[id.value].value};
    };
    const ControlId root{0}, join{static_cast<std::uint32_t>(region.blocks.size() - 1)};
    Require(region.control.nodes.size() == region.blocks.size() &&
        region.control.nodes.front().next == join);
    if constexpr (verify) {
      VerifyControlSkeleton(local.Project(graph, region, r, members), {&root, 1}, region.control);
    }
    std::size_t placed = 0;
    for (std::uint32_t i = 0; i < join.value; ++i) {
      const auto id = region.blocks[i];
      auto node = Translate(region.control.nodes[i], {id.value}, map_inside);
      if (i == root.value) {
        const auto next = plan.nodes[id.value].next;
        Require(next && next->value < plan.nodes.size() &&
            plan.nodes[next->value].block.value == region.blocks.back().value);
        node.next = next;
      }
      assign(plan.nodes[id.value], std::move(node));
      const auto block = graph.Node(id);
      for (std::uint32_t j = 0; j < block.arc_count; ++j) {
        Require(placed < region.control.edges.size());
        const EdgeId edge{block.first_arc.value + j};
        const auto input = region.control.edges[placed++];
        assign(plan.edges[edge.value], PlacedEdge{edge, map_inside(input.owner), input.placement});
      }
    }
    Require(placed == region.control.edges.size());
  }
  const auto& original_forward = *outer.forward_regions;
  prepare(forward.regions, original_forward.regions.size());
  prepare(forward.entries, original_forward.entries.size());
  for (std::size_t i = 0; i < forward.regions.size(); ++i) {
    auto region = original_forward.regions[i];
    region.body = map(region.body);
    region.wrapper = map(region.wrapper);
    if (region.target) region.target->value = original(region.target->value);
    if (region.prefix) region.prefix->value = original(region.prefix->value);
    assign(forward.regions[i], region);
  }
  for (std::size_t i = 0; i < forward.entries.size(); ++i) {
    assign(forward.entries[i], map(original_forward.entries[i]));
  }
  assign(forward.outer, original_forward.outer);
  prepare(forward.components, original_forward.components.size());
  for (std::size_t i = 0; i < forward.components.size(); ++i) {
    auto component = original_forward.components[i];
    component.entry.value = original(component.entry.value);
    assign(forward.components[i], component);
  }
}
// A decision owns its dominator subtree minus the subtree of its immediate
// follow. The follow is a direct child, so its enclosing owner is available
// in one preorder pass. No path enumeration or per-candidate use lists.
void IndexDeclarationCuts(const analysis::ValueProgram& graph, ControlGraphView view,
    std::span<const analysis::DominatorNode> dom, std::span<const ControlNodeId> order,
    std::span<const std::optional<ControlNodeId>> end,
    std::span<const std::uint8_t> open_join, std::pmr::vector<std::uint8_t>& cut) {
  const auto root = static_cast<std::uint32_t>(end.size());
  const auto memory = cut.get_allocator().resource();
  struct Row { std::uint32_t owner, outer; };
  std::pmr::vector<Row> rows(root + 1, Row{root, root}, memory);
  cut.resize(root);
  for (const auto node : order) {
    const auto id = node.value;
    Require(dom[id].parent.has_value());
    const auto parent = dom[id].parent->value;
    Require(parent <= root);
    const auto outer = parent != root && end[parent] == node
        ? rows[parent].outer : rows[parent].owner;
    rows[id] = {end[id] ? id : outer, outer};
  }
  // Once a boundary has been crossed it stays disqualified. Compress
  // paths through those rejected owners only, never past an uncut parent.
  const auto next = [&](std::uint32_t id) {
    while (id != root && cut[id]) {
      auto& parent = rows[id].outer;
      if (parent != root && cut[parent]) parent = rows[parent].outer;
      id = parent;
    }
    return id;
  };
  const auto mark = [&](std::uint32_t from, std::uint32_t to, bool phi_edge) {
    auto h = next(rows[from].owner);
    while (h != root) {
      // A live selection writes its own result on its original exit
      // edges. That transfer is part of the candidate, not a read of
      // an arm-local declaration after the join. Inner boundaries still
      // get cut, and no other link inherits this exemption.
      if (phi_edge && end[h]->value == to) break;
      const auto& stop = dom[end[h]->value];
      const auto pos = dom[to].begin;
      if (dom[h].begin <= pos && pos < dom[h].end &&
          (pos < stop.begin || pos >= stop.end)) break;
      cut[h] = 1;
      h = next(rows[h].outer);
    }
  };
  const auto link = [&](std::uint32_t a, std::uint32_t b, bool phi_edge = false) {
    Require(a <= root && b <= root);
    if (rows[a].owner == rows[b].owner) return;
    mark(a, b, phi_edge);
    mark(b, a, false);
  };
  const auto operation = [&](analysis::OpId op) {
    Require(op.value < graph.ops.size());
    const auto id = graph.ops[op.value].block.value;
    Require(id < graph.blocks.size());
    return id;
  };
  for (std::uint32_t i = 0; i < open_join.size(); ++i)
    if (open_join[i]) link(i, root);
  for (const auto& use : graph.uses) {
    if (use.life != analysis::ValueLife::kLive) continue;
    std::uint32_t site;
    if (const auto* op = std::get_if<analysis::OpId>(&use.owner)) {
      site = operation(*op);
    } else {
      // Phi reads occur on the incoming edge. The write belongs to the
      // destination, even for a literal input with no definition row.
      const auto owner = std::get<analysis::ValueId>(use.owner);
      Require(owner.value < graph.values.size() && use.incoming.has_value());
      const auto* phi = std::get_if<analysis::PhiDefinition>(&graph.values[owner.value].origin);
      Require(phi && phi->block.value < graph.blocks.size());
      const auto* edge = std::get_if<EdgeId>(&*use.incoming);
      if (!edge) {
        link(root, phi->block.value);
        continue;
      }
      Require(edge->value < graph.edges.size());
      const auto& incoming = graph.edges[edge->value];
      Require(incoming.target == phi->block && incoming.source.value < graph.blocks.size());
      site = incoming.source.value;
      // Loop projection can redirect an original edge to a transfer
      // port. Equal block numbers or revisions alone are insufficient.
      bool direct = use.role == analysis::OperandRole::kPhiInput &&
          use.purpose == analysis::ReadPurpose::kOperand &&
          graph.values[owner.value].life == analysis::ValueLife::kLive &&
          edge->value < view.ArcCount();
      if (direct && !view.NormalSource()) {
        const auto arc = view.Arc({edge->value});
        direct = arc.source.value == site && arc.target.value == phi->block.value &&
            arc.kind == incoming.kind && arc.successor == incoming.successor;
      }
      link(site, phi->block.value, direct);
    }
    const auto* id = std::get_if<analysis::ValueId>(&use.operand);
    if (!id) continue;
    Require(id->value < graph.values.size());
    const auto& origin = graph.values[id->value].origin;
    if (const auto* result = std::get_if<analysis::OpResult>(&origin)) {
      const auto block = operation(result->op);
      if (result->commit) {
        Require(result->commit->value < graph.blocks.size());
        link(block, result->commit->value);
      }
      link(block, site);
    } else if (const auto* phi = std::get_if<analysis::PhiDefinition>(&origin)) {
      link(phi->block.value, site);
    } else if (const auto* caught = std::get_if<analysis::CatchDefinition>(&origin)) {
      link(caught->block.value, site);
    }
    // An entry binding is already visible throughout the method.
  }
}
}  // namespace

// The flat and contracted layouts must honor the same lexical endpoints
// and live Phi boundaries. Keep ids in the original invocation's domain
// until projection. Borrow the Phi index unless a second reason appears.
class DecisionBarriers {
 public:
  explicit DecisionBarriers(std::span<const std::uint8_t> joins) : joins_(joins) {}
  void Pin(std::size_t size, std::uint32_t id) {
    Require(id < size);
    if (sites_.empty()) {
      sites_.resize(size);
      std::copy(joins_.begin(),joins_.end(),sites_.begin());
    }
    sites_[id] = 1;
  }
  std::span<const std::uint8_t> Sites() const {
    return sites_.empty() ? joins_ : std::span<const std::uint8_t>{sites_};
  }
 private:
  std::span<const std::uint8_t> joins_;
  std::vector<std::uint8_t> sites_;
};

// Early returns and throws can hide a normal continuation from physical
// postdominance. Subtract its subtree from its immediate dominator's
// subtree. Summarize all such intervals in one reverse dominance walk.
static void IndexAbruptSelections(ControlGraphView view, const Boundaries& boundaries,
    std::span<const ControlNodeId> order, std::span<const std::uint8_t> open,
    std::span<const std::uint32_t> protected_sites,
    std::span<std::optional<ControlNodeId>> end, std::pmr::memory_resource* memory) {
  const auto& dom = boundaries.entry.nodes;
  const auto& post = boundaries.exit.nodes;
  const auto size = static_cast<std::uint32_t>(order.size());
  const auto inputs = [&](std::uint32_t id) {
    return boundaries.incoming[id+1] - boundaries.incoming[id];
  };
  const auto live = [&](std::uint32_t id) { return !open.empty() && open[id]; };
  struct Summary {
    std::uint32_t low = std::numeric_limits<std::uint32_t>::max(), high = 0;
    bool blocked = false, abrupt = false, ambiguous = false;
    std::int64_t balance = 0;
    void Merge(const Summary& child) {
      low = std::min(low,child.low);
      high = std::max(high,child.high);
      balance += child.balance;
      blocked |= child.blocked;
      abrupt |= child.abrupt;
    }
  };
  const auto eligible = [&](std::uint32_t j, std::uint32_t h) {
    // Real postdominators retain their established layout. Terminal
    // only joins already have a separate shared terminal proof.
    return post[h].parent == BlockId{size} && inputs(j) >= 2 &&
        view.Successors({h}).arc_count == analysis::kMaxNormalSuccessors &&
        (live(j) || view.Successors({j}).arc_count);
  };
  std::pmr::vector<Summary> rows(memory);
  for (std::uint32_t j = 0; j < size; ++j) {
    const auto parent = dom[j].parent;
    if (parent && parent->value < size && eligible(j,parent->value)) {
      rows.resize(size);
      break;
    }
  }
  if (rows.empty()) return;
  const auto contained = [&](const Summary& row, std::uint32_t h) {
    return row.low >= dom[h].begin && row.high < dom[h].end;
  };
  // A child with a protected site, a non-source terminal or an edge
  // leaving D(h) cannot stay inside the interval. Otherwise prefer
  // a live value continuation.
  const auto priority = [&](std::uint32_t j, std::uint32_t h) {
    return rows[j].blocked || !contained(rows[j],h) ? 2 : int(live(j));
  };
  for (std::uint32_t i = 0; i < view.ArcCount(); ++i) {
    const auto edge = view.Arc({i});
    auto& from = rows[edge.source.value];
    auto& to = rows[edge.target.value];
    const auto position = dom[edge.target.value].begin;
    from.low = std::min(from.low,position);
    from.high = std::max(from.high,position);
    ++from.balance;
    --to.balance;
  }
  for (auto it = order.rbegin(); it != order.rend(); ++it) {
    const auto id = it->value;
    auto& row = rows[id];
    // This column still holds point marks, before prefix accumulation.
    // A protected descendant can remain in the exclusive continuation.
    // In any other child it rules out the entire abrupt envelope.
    if (!protected_sites.empty() && protected_sites[dom[id].begin + 1])
      row.blocked = true;
    if (!view.Successors(*it).arc_count) {
      const auto node = view.Node(*it);
      if (node.IsSourceTerminal() && ControlCompletions(node).AllowsLinearRegion(node))
        row.abrupt = true;
      else row.blocked = true;
    }
    if (end[id] && post[id].parent == BlockId{size}) {
      const auto& stop = rows[end[id]->value];
      // Every outgoing target must be dominated by the header. An arc
      // into a strict descendant of stop would violate stop dominance.
      // Thus the only possible normal exit is stop. Balance then rules
      // out any additional incoming edge, including from its subtree.
      if (row.ambiguous || !row.abrupt || row.blocked ||
          !contained(row,id) ||
          row.balance + inputs(id) != inputs(end[id]->value))
        end[id].reset();
      // Enclosing proposals need the entire subtree, even on refusal.
      row.Merge(stop);
    }
    const auto parent = dom[id].parent;
    if (!parent || parent->value >= size) continue;
    const auto h = parent->value;
    auto& header = rows[h];
    // Every physical input to D(id) enters at id on this acyclic
    // projection. Its balance plus those inputs counts outgoing arcs.
    // If they stay in D(h), excluding this child would introduce a
    // side entry. Discard it before comparing independent candidates.
    if (eligible(id,h) && (!contained(row,h) || row.balance + inputs(id) == 0)) {
      if (!end[h] || priority(id,h) > priority(end[h]->value,h)) {
        if (end[h]) header.Merge(rows[end[h]->value]);
        end[h] = *it;
        header.ambiguous = false;
        continue;
      }
      if (priority(id,h) == priority(end[h]->value,h)) header.ambiguous = true;
    }
    header.Merge(row);
  }
}

static std::optional<ControlPlan> BuildRegions(ControlGraphView view,
    std::span<const ControlNodeId> entries, std::span<const NestedForwardTransfer> transfers,
    const ForwardRegionInput& input, std::span<const std::uint8_t> joins,
    DecisionBarriers& pinned) {
  const auto size = view.NodeCount();
  const auto groups = input.groups;
  Require(groups.Valid(size));
  const auto& scope = input.capture;
  const bool normal = input.normal_program != nullptr;
  if (!joins.empty()) Require(joins.size() == size);
  const bool projected = view.Kind() == ControlViewKind::kProjection;
  // Both normal and phased joins can own a nested conditional. Keep
  // capture-sensitive layouts with their existing lexical owner.
  // A nested transfer or activation group can own a declaration in the
  // original forward layout. Keep the established live-join boundaries
  // until their lexical placement is proven in the enclosing projection.
  // A loop projection has a separate entry for each activation. The
  // virtual root in IndexBoundaries sees all of them. A second entry
  // inside an interval defeats dominance, while a disjoint activation
  // does not disqualify an otherwise closed sequence of forks.
  const bool normal_envelopes = normal && !scope && transfers.empty() && groups.offsets.empty() &&
      (entries.size() == 1 || projected);
  const bool forest_envelopes = normal_envelopes && entries.size() > 1;
  if (normal && !normal_envelopes && joins.empty()) return {};
  auto boundaries = IndexBoundaries(view, entries, transfers);
  const auto& dom = boundaries.entry.nodes;
  const auto& post = boundaries.exit.nodes;
  PhaseArena scratch;
  // Pay for edge-qualified declaration checks only in the mixed
  // domains that previously lost every enclosing candidate.
  std::pmr::vector<std::uint8_t> open_join{&scratch}, cuts{&scratch};
  if (normal_envelopes) {
    for (std::uint32_t j = 0; j < joins.size(); ++j) {
      if (!joins[j]) continue;
      const auto owner = dom[j].parent;
      if (!owner || owner->value >= size || post[owner->value].parent != BlockId{j} ||
          view.Node({owner->value}).arc_count != analysis::kMaxNormalSuccessors) {
        if (open_join.empty()) open_join.resize(size);
        open_join[j] = 1;
      }
    }
  }
  const bool enclosing = normal_envelopes || (!normal && !joins.empty());
  std::pmr::vector<ControlNodeId> order{&scratch};
  std::pmr::vector<std::optional<ControlNodeId>> end{&scratch};
  std::pmr::vector<std::uint32_t> prefix{&scratch}, barriers{&scratch}, values{&scratch};
  if (normal_envelopes && !joins.empty()) values.resize(size + 3);
  // Only newly eligible enclosing layouts need the extra completion
  // boundary. An empty column means no such boundary was encountered.
  std::pmr::vector<std::uint32_t> protected_prefix{&scratch};
  enum class Boundary : std::uint8_t { kNone, kRetained, kLanding, kExcluded, kOwned };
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
  // OuterProjection keeps headers and exclusive joins, but drops every
  // other member. Reject a hidden endpoint here, before an otherwise
  // independent sibling can be lost to a failed outer translation.
  const auto retain = [&](std::uint32_t id) {
    Require(id < size);
    if (blocked[id] == Boundary::kNone) blocked[id] = Boundary::kRetained;
  };
  if (scope) {
    retain(scope->declaration.value);
    for (const auto capture : scope->captures) retain(capture.value);
  }
  // Scope endpoints can be separated by a lexical boundary even when
  // every physical edge is internal. Preserve their original placement.
  // A join is exclusive and therefore does not move with the region.
  if (!input.scopes.empty()) {
    protected_prefix.resize(size + 3);
    for (const auto& demand : input.scopes) {
      for (const auto id : {demand.declaration, demand.capture}) {
        Require(id.value < size);
        protected_prefix[dom[id.value].begin + 1] = 1;
      }
    }
  }
  for (std::uint32_t h = 0; h < size; ++h) {
    Require(dom[h].begin != 0);
    order[dom[h].begin] = {h};
    const auto j = post[h].parent;
    const auto node = view.Node({h});
    if (node.prefix != ControlPrefixPlacement::kLinear) blocked[h] = Boundary::kExcluded;
    // Removing the exclusive join subtree leaves a connected dominance
    // tree. Every non-header member has its parent inside that tree.
    // A membership change is therefore legal only at its root.
    if (!groups.offsets.empty()) {
      const auto parent = dom[h].parent;
      if (parent && parent->value < size &&
          !std::ranges::equal(groups.At({h}), groups.At({parent->value}))) retain(h);
    }
    if (normal_envelopes && projected &&
        (ControlCompletions(node).Protected() || node.lexical_store || node.yield_return_test)) {
      if (protected_prefix.empty()) protected_prefix.resize(size + 3);
      protected_prefix[dom[h].begin + 1] = 1;
    }
    if (node.arc_count == analysis::kMaxNormalSuccessors && j && j->value < size &&
        (!normal || normal_envelopes || joins[j->value]) && dom[j->value].parent == BlockId{h})
      end[h] = ControlNodeId{j->value};
  }
  if (normal_envelopes)
    IndexAbruptSelections(view,boundaries,std::span(order).subspan(2),open_join,
                          protected_prefix,end,&scratch);
  std::vector<std::uint32_t>().swap(boundaries.incoming);
  for (std::size_t i = 2; i <= size + 1; ++i) {
    const auto join = end[order[i].value];
    prefix[i + 1] = prefix[i] + join.has_value();
    if (!values.empty()) values[i + 1] = values[i] + (join && joins[join->value]);
    if (!protected_prefix.empty()) protected_prefix[i + 1] += protected_prefix[i];
    barriers[i + 1] = barriers[i] + (blocked[order[i].value] != Boundary::kNone);
  }
  if (!prefix.back()) return {};
  const auto interior = [&](const auto& counts, std::uint32_t h) {
    const auto& first = dom[h];
    const auto& stop = dom[end[h]->value];
    return counts[first.end] - counts[first.begin] - (counts[stop.end] - counts[stop.begin]);
  };
  auto proof = std::make_shared<ForwardValueRegions>();
  const auto propose = [&](std::uint32_t h, bool allow_enclosing) {
    const auto j = *end[h];
    const auto& first = dom[h];
    const auto& stop = dom[j.value];
    // Strict SESE and abrupt selection proofs use the same dominance
    // interval, excluding the continuation's entire subtree.
    // A selection can need its enclosing interval to own a live join
    // value and its nested predicates. Visit the enclosing candidate first;
    // its blocks are assigned once and exclude the continuation.
    // Preserve the established value layout. A statement envelope cannot
    // absorb a live selection, and a rejected value envelope must still
    // be able to recover its innermost value children before statements.
    const bool value = !values.empty() && joins[j.value];
    const bool abrupt = post[h].parent != BlockId{j.value};
    const auto live = values.empty() ? 0U : interior(values, h);
    if (!value && live) return;
    const auto nested = value ? live : interior(prefix, h);
    if ((abrupt || !input.scopes.empty() || !value || nested > 1) &&
        !protected_prefix.empty() && interior(protected_prefix, h)) return;
    const auto blocks = first.end - first.begin - (stop.end - stop.begin);
    const auto outside = interior(barriers, h);
    // A nested forward transfer can enter the atom at its original header.
    // Sources, anchors, interior landings and independent join entries still
    // belong to the outer projection.
    const auto entry_marks = blocked[h] == Boundary::kLanding || blocked[h] == Boundary::kRetained;
    const bool envelope = allow_enclosing && (normal_envelopes || joins[j.value]);
    if ((nested != 1 && !envelope) || blocks < 2 || outside != static_cast<unsigned>(entry_marks) ||
        (projected && blocked[j.value] != Boundary::kNone && blocked[j.value] != Boundary::kRetained)) return;
    // The prior innermost value layout remains eligible. Build the
    // method-local index only on the first otherwise viable new proposal.
    const bool interior_statement = normal_envelopes && !joins.empty() && !value && view.Node(j).arc_count;
    // A guard directly entering a live selection shares its continuation
    // with that selection. Contracting it separately can force the outer
    // layout to introduce a label around the remaining statement suffix.
    if (interior_statement && end[j.value] && joins[end[j.value]->value]) {
      const auto first_arc = view.Node({h}).first_arc;
      if (view.Arc(first_arc).target == j || view.Arc({first_arc.value + 1}).target == j) {
        pinned.Pin(size,h);
        return;
      }
    }
    // A projected component can end at a transfer with no outgoing
    // arcs. Its declarations still have uses in other activations, even
    // without a live Phi. Check these on the original normal graph.
    if (abrupt || interior_statement || ((forest_envelopes || !open_join.empty()) && (!value || nested > 1))) {
      if (cuts.empty())
        IndexDeclarationCuts(*input.normal_program, view, dom, std::span(order).subspan(2), end, open_join, cuts);
      if (cuts[h]) { pinned.Pin(size,h); return; }
    }
    auto& region = proof->regions.emplace_back();
    region.blocks.resize(blocks + 1);
    auto output = std::copy(order.begin() + first.begin, order.begin() + stop.begin, region.blocks.begin());
    std::copy(order.begin() + stop.end, order.begin() + first.end, output);
    region.blocks.back() = j;
    if (enclosing) for (const auto member : std::span(region.blocks).first(blocks)) {
      Require(blocked[member.value] != Boundary::kOwned);
      blocked[member.value] = Boundary::kOwned;
    }
  };
  for (std::uint32_t i = 0; i < size; ++i) {
    const auto h = enclosing ? order[i + 2].value : i;
    if (end[h] && blocked[h] != Boundary::kOwned) propose(h, enclosing);
  }
  if (proof->regions.empty()) return {};
  LocalProjection local(&scratch);
  const ControlId root{0};
  const auto prepare = [&](ForwardValueRegion& region, std::size_t i,
                           std::span<const Membership> proposed_members) {
    try {
      region.control = BuildControlSkeleton(local.Project(view, region, i, proposed_members), {&root, 1});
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
  // A failed outer skeleton need not flatten an independent nested
  // decision. Prefer a complete subtree when all of its forks have
  // real, exclusively owned joins. Otherwise preserve the innermost
  // selection policy. The skeleton still verifies every proposed edge.
  struct Retry { ControlNodeId header; bool closed; };
  std::pmr::vector<Retry> pending{&scratch};
  std::pmr::vector<std::uint32_t> open{&scratch};
  const auto release = [&](const ForwardValueRegion& region, bool inspect) {
    const auto body = std::span(region.blocks).subspan(1, region.blocks.size() - 2);
    const auto start = pending.size();
    for (const auto id : body) {
      blocked[id.value] = Boundary::kNone;
      if (end[id.value]) pending.push_back({id, false});
    }
    const auto children = std::span(pending).subspan(start);
    if (!inspect || children.size() < 2 || std::ranges::none_of(children,
        [&](Retry child) { return interior(prefix, child.header.value) > 1; })) return;
    // The rejected interval is in dominance preorder, minus the entire
    // subtree of its exclusive follow. That follow is a direct child of
    // the rejected header, so no retained child can straddle the gap.
    if (open.empty()) open.resize(size + 3);
    const auto* program = view.NormalSource();
    std::uint32_t previous = 0;
    for (const auto id : body) {
      const auto pos = dom[id.value].begin;
      if (pos != previous + 1 || !previous) open[pos] = 0;
      const auto count = program ? program->blocks[id.value].edge_count : view.Node(id).arc_count;
      open[pos + 1] = open[pos] + (count == analysis::kMaxNormalSuccessors && !end[id.value]);
      previous = pos;
    }
    for (auto& child : children) child.closed = !interior(open, child.header.value);
  };
  enum class Selection { kOuter, kClosed, kLeaf };
  const auto validate = [&](std::size_t begin, Selection selection) {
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
      if (selection != Selection::kLeaf) release(region, selection == Selection::kOuter);
    }
    proof->regions.resize(kept);
  };
  validate(0, enclosing ? Selection::kOuter : Selection::kLeaf);
  // Only rejected memberships contribute new work. A closed proposal
  // that fails local control verification releases its children to
  // the original leaf policy. Each selection
  // class handles disjoint intervals and never rebuilds accepted siblings.
  for (const auto selection : {Selection::kClosed, Selection::kLeaf}) {
    if (pending.empty()) break;
    const auto accepted = proof->regions.size();
    for (const auto& candidate : pending) {
      const auto id = candidate.header.value;
      if (blocked[id] != Boundary::kOwned) propose(id, candidate.closed);
    }
    pending.clear();
    if (proof->regions.size() != accepted) validate(accepted, selection);
  }
  if (proof->regions.empty()) return {};
  auto outer = OuterProjection(view, proof->regions, members, entries, transfers, scope);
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
  std::pmr::vector<std::uint8_t> outer_pins(&scratch);
  if (const auto sites = pinned.Sites(); !sites.empty()) {
    outer_pins.reserve(outer.originals.size());
    for (const auto id : outer.originals) outer_pins.push_back(sites[id.value]);
  }
  proof->outer = BuildForwardControlView(outer.graph.View(view), outer.entries, outer.transfers, outer.Scope(),
      projected_groups.View(),outer_pins);
  // Translation is the last reader of the projection. Transfer its
  // original IDs to the certificate before exposing the plan.
  ControlPlan result;
  auto forward = std::make_shared<ForwardRegions>();
  MapRegions(view, *proof, outer, members, result, *forward, local);
  proof->outer_nodes = std::move(outer.originals);
  forward->value_regions = std::move(proof);
  result.forward_regions = std::move(forward);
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
ControlPlan BuildScopedForwardControl(ControlGraphView view, std::span<const ControlNodeId> entries,
    std::span<const NestedForwardTransfer> transfers, const ForwardRegionInput& input) {
  const auto* program = input.normal_program;
  if (program) {
    Require((view.Kind() == ControlViewKind::kProjection || view.NormalSource() == program) &&
            input.phased_values.empty() && program->phases.empty() &&
            program->revision == view.Revision() && program->cfg_revision == view.CfgRevision() &&
            program->blocks.size() <= view.NodeCount());
  }
  // A normal index may be empty: decisions without Phi values still own
  // ordered statement effects. Do not mix phase IDs with normal block IDs.
  const auto values = program ? std::span<const analysis::ValueDefinition>{program->values}
                              : input.phased_values;
  const bool verify_projection = !program || !transfers.empty();
  std::vector<std::uint8_t> joins;
  DecisionBarriers pinned({});
  try {
    joins = IndexForwardValueJoins(view, values);
    pinned = DecisionBarriers(joins);
    for (const auto& demand : input.scopes) {
      pinned.Pin(view.NodeCount(),demand.declaration.value);
      pinned.Pin(view.NodeCount(),demand.capture.value);
    }
    if (!program || !joins.empty() || !input.capture) {
      if (auto structured = BuildRegions(view, entries, transfers, input, joins, pinned)) {
        if (verify_projection) VerifyScopedForwardControl(view, entries, transfers, *structured);
        return std::move(*structured);
      }
    }
  } catch (ControlError error) {
    if (error == ControlError::kResourceLimit || error == ControlError::kWorkLimit) throw;
    // Preserve the original lexical fallback if a boundary proof was
    // incomplete. Never propose a new region from partial constraints.
    joins.assign(view.NodeCount(),1);
    pinned = DecisionBarriers(joins);
  }
  auto forward = BuildForwardControlView(view, entries, transfers, input.capture, input.groups, pinned.Sites());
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
  Require(plan.forward_regions->layout == ForwardLayout{});
  LocalProjection local(&scratch);
  MapRegions(view, *proof, outer, members, plan, *plan.forward_regions, local);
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
