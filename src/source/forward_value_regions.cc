#include "forward_value_regions.h"

#include <algorithm>
#include <limits>

#include "abcd/analysis/dominators.h"

namespace abcd::source {
struct ForwardValueRegion {
  // Entry first and continuation last. The continuation belongs to the
  // enclosing layout, even if it is itself another value region's entry.
  std::vector<ControlNodeId> blocks;
  ControlPlan control;
};
struct ForwardValueRegions {
  std::vector<ForwardValueRegion> regions;
  ControlPlan outer;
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

analysis::DominatorTree Dominators(std::span<const std::uint32_t> offsets,
    std::span<const BlockId> successors, BlockId root, ControlQuota& quota) {
  const auto left = quota.Remaining();
  auto built = analysis::BuildDominators({offsets, successors}, root, {left.bytes, left.work});
  if (auto* tree = std::get_if<analysis::DominatorTree>(&built)) {
    quota.Admit(tree->work.allocated_bytes, 1);
    quota.Work(tree->work.steps);
    return std::move(*tree);
  }
  const auto error = std::get<analysis::DominatorError>(built);
  if (error == analysis::DominatorError::kResourceLimit) throw Error::kResourceLimit;
  if (error == analysis::DominatorError::kWorkLimit) throw Error::kWorkLimit;
  throw Error::kInvalidGraph;
}

struct Boundaries {
  analysis::DominatorTree entry;
  analysis::DominatorTree exit;
};

Boundaries IndexBoundaries(ControlGraphView graph, ControlQuota& quota) {
  const auto size = graph.NodeCount();
  const auto arcs = graph.ArcCount();
  Require(size && size + arcs < std::numeric_limits<std::uint32_t>::max());
  std::vector<std::uint32_t> offsets, reverse, cursor;
  std::vector<BlockId> targets, predecessors;
  quota.Size(offsets, size + 1);
  quota.Size(reverse, size + 2);
  quota.Size(targets, arcs);
  for (std::uint32_t id = 0; id < size; ++id) {
    quota.Work();
    const auto node = graph.Node({id});
    offsets[id] = node.first_arc.value;
    if (!node.arc_count) ++reverse[size + 1];
  }
  offsets.back() = static_cast<std::uint32_t>(arcs);
  for (std::uint32_t id = 0; id < arcs; ++id) {
    quota.Work();
    const auto edge = graph.Arc({id});
    Require(edge.target.value < size && edge.source.value < size);
    targets[id] = {edge.target.value};
    ++reverse[edge.target.value + 1];
  }
  for (std::size_t id = 1; id < reverse.size(); ++id) {
    quota.Work();
    reverse[id] += reverse[id - 1];
  }
  quota.Size(predecessors, reverse.back());
  quota.Size(cursor, reverse.size());
  quota.Work(reverse.size());
  std::copy(reverse.begin(), reverse.end(), cursor.begin());
  for (std::uint32_t id = 0; id < arcs; ++id) {
    quota.Work();
    const auto edge = graph.Arc({id});
    predecessors[cursor[edge.target.value]++] = {edge.source.value};
  }
  for (std::uint32_t id = 0; id < size; ++id) {
    quota.Work();
    if (!graph.Node({id}).arc_count) predecessors[cursor[size]++] = {id};
  }
  return {Dominators(offsets, targets, {}, quota),
      Dominators(reverse, predecessors, {static_cast<std::uint32_t>(size)}, quota)};
}

struct RegionMember { std::size_t region; ControlNodeId local; };

std::vector<std::optional<RegionMember>> IndexMembers(ControlGraphView graph,
    std::span<const ForwardValueRegion> regions, ControlQuota& quota) {
  std::vector<std::optional<RegionMember>> members;
  quota.Size(members, graph.NodeCount());
  for (std::size_t r = 0; r < regions.size(); ++r) {
    const auto& blocks = regions[r].blocks;
    Require(blocks.size() >= 2 && blocks.size() <= graph.NodeCount() &&
        blocks.back().value < members.size());
    for (std::uint32_t i = 0; i + 1 < blocks.size(); ++i) {
      quota.Work();
      const auto original = blocks[i];
      Require(original != blocks.back() && original.value < members.size() && !members[original.value]);
      members[original.value] = RegionMember{r, {i}};
    }
  }
  return members;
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
    std::size_t index, std::span<const std::optional<RegionMember>> members, ControlQuota& quota) {
  Projection local;
  const auto count = static_cast<std::uint32_t>(region.blocks.size() - 1);
  quota.Size(local.blocks, region.blocks.size());
  std::uint32_t arcs = 0;
  for (std::uint32_t i = 0; i < count; ++i) {
    quota.Work();
    auto node = graph.Node(region.blocks[i]);
    // A genuine abrupt or exitless port prevents this region from having a
    // single continuation. Every operation remains in exactly one real block.
    Require(node.arc_count && node.termination == ControlTermination::kNormal);
    const auto degree = node.arc_count;
    node.first_arc = {arcs};
    local.blocks[i] = node;
    arcs += degree;
  }
  local.blocks[count] = {{arcs}, 0};
  quota.Size(local.arcs, arcs);
  for (std::uint32_t i = 0; i < count; ++i) {
    quota.Work();
    const auto node = graph.Node(region.blocks[i]);
    for (std::uint32_t j = 0; j < node.arc_count; ++j) {
      quota.Work();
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
  std::vector<ControlNodeId> originals;
};

EnclosingProjection OuterProjection(ControlGraphView graph, std::span<const ForwardValueRegion> regions,
    std::span<const std::optional<RegionMember>> members, ControlQuota& quota) {
  EnclosingProjection outer;
  std::vector<std::optional<ControlNodeId>> position;
  std::vector<std::optional<std::size_t>> continuations;
  quota.Size(position, graph.NodeCount());
  quota.Size(continuations, graph.NodeCount());
  for (std::size_t r = 0; r < regions.size(); ++r) {
    quota.Work();
    const auto join = regions[r].blocks.back();
    Require(!continuations[join.value]);
    continuations[join.value] = r;
  }
  // Independent entry/exit census on every original edge. The continuation
  // has no external predecessor, so a contracted atom's sole successor can
  // remain adjacent without a synthetic transfer carrying a fictitious edge.
  for (std::uint32_t i = 0; i < graph.ArcCount(); ++i) {
    quota.Work();
    const auto arc = graph.Arc({i});
    const auto from = members[arc.source.value], to = members[arc.target.value];
    if (const auto continuation = continuations[arc.target.value])
      Require(from && from->region == *continuation);
    if (to && to->local.value) Require(from && from->region == to->region);
  }
  std::uint32_t count = 0, arcs = 0;
  for (std::uint32_t i = 0; i < graph.NodeCount(); ++i) {
    quota.Work();
    if (members[i] && members[i]->local.value) continue;
    position[i] = ControlNodeId{count++};
    arcs += members[i] ? 1 : graph.Node({i}).arc_count;
  }
  quota.Size(outer.originals, count);
  quota.Size(outer.graph.blocks, count);
  quota.Size(outer.graph.arcs, arcs);
  quota.Size(outer.graph.originals, arcs);
  std::uint32_t first = 0;
  for (std::uint32_t i = 0; i < graph.NodeCount(); ++i) {
    quota.Work();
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
      quota.Work();
      const auto arc = graph.Arc({original + j});
      const auto target = position[arc.target.value];
      Require(target.has_value());
      outer.graph.arcs[first] = {id, *target, arc.kind, arc.successor};
      outer.graph.originals[first++] = EdgeId{original + j};
    }
  }
  Require(position.front() == ControlNodeId{0} && first == arcs);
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
    const EnclosingProjection& projection, std::span<const std::optional<RegionMember>> members,
    ControlQuota& quota, bool verify_local) {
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
  quota.Size(plan.nodes, outer.nodes.size() - compact + size);
  quota.Size(plan.edges, graph.ArcCount());
  for (std::uint32_t i = 0; i < outer.nodes.size(); ++i) {
    quota.Work();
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
    quota.Work();
    if (const auto edge = projection.graph.originals[i])
      plan.edges[edge->value] = {*edge, map(outer.edges[i].owner), outer.edges[i].placement};
  }
  std::size_t local_bytes = Bytes(certificate->regions);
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
      const auto local = LocalProjection(graph, region, r, members, quota);
      VerifyControlSkeleton(local.View(graph), {&root, 1}, region.control, quota);
    }
    std::size_t placed = 0;
    for (std::uint32_t i = 0; i < join.value; ++i) {
      quota.Work();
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
        quota.Work();
        Require(placed < region.control.edges.size());
        const EdgeId edge{block.first_arc.value + j};
        const auto input = region.control.edges[placed++];
        plan.edges[edge.value] = {edge, map_inside(input.owner), input.placement};
      }
    }
    Require(placed == region.control.edges.size());
    local_bytes += Bytes(region.blocks) + region.control.allocated_bytes;
  }
  quota.Admit(1, sizeof(ForwardRegions) + alignof(std::max_align_t));
  auto forward = std::make_shared<ForwardRegions>();
  const auto& original_forward = *outer.forward_regions;
  quota.Size(forward->regions, original_forward.regions.size());
  quota.Size(forward->entries, original_forward.entries.size());
  for (std::size_t i = 0; i < forward->regions.size(); ++i) {
    quota.Work();
    auto region = original_forward.regions[i];
    region.body = map(region.body);
    region.wrapper = map(region.wrapper);
    if (region.target) region.target->value = original(region.target->value);
    if (region.prefix) region.prefix->value = original(region.prefix->value);
    forward->regions[i] = region;
  }
  for (std::size_t i = 0; i < forward->entries.size(); ++i) {
    quota.Work();
    forward->entries[i] = map(original_forward.entries[i]);
  }
  forward->outer = original_forward.outer;
  plan.allocated_bytes = Bytes(plan.nodes) + Bytes(plan.edges) + Bytes(forward->regions) + Bytes(forward->entries) +
      sizeof(ForwardRegions) + sizeof(ForwardValueRegions) + local_bytes + outer.allocated_bytes;
  forward->value_regions = std::move(certificate);
  plan.forward_regions = std::move(forward);
  return plan;
}
}  // namespace

std::optional<ControlPlan> BuildForwardValueRegions(const analysis::ValueProgram& graph, ControlQuota& quota) {
  const ControlGraphView view(graph);
  const auto size = view.NodeCount();
  std::vector<std::uint8_t> joins;
  for (const auto& value : graph.values) {
    quota.Work();
    if (value.life != analysis::ValueLife::kLive) continue;
    if (const auto* phi = std::get_if<analysis::PhiDefinition>(&value.origin)) {
      if (joins.empty()) quota.Size(joins, size);
      joins[phi->block.value] = 1;
    }
  }
  if (joins.empty()) return {};
  const auto boundaries = IndexBoundaries(view, quota);
  const auto& dom = boundaries.entry.nodes;
  const auto& post = boundaries.exit.nodes;
  std::vector<ControlNodeId> order;
  std::vector<std::optional<ControlNodeId>> end;
  std::vector<std::uint32_t> prefix;
  quota.Size(order, size + 1);
  quota.Size(end, size);
  quota.Size(prefix, size + 2);
  for (std::uint32_t h = 0; h < size; ++h) {
    quota.Work();
    Require(dom[h].begin != 0);
    order[dom[h].begin] = {h};
    const auto j = post[h].parent;
    if (view.Node({h}).arc_count == analysis::kMaxNormalSuccessors && j && j->value < size &&
        joins[j->value] && dom[j->value].parent == BlockId{h}) end[h] = ControlNodeId{j->value};
  }
  for (std::size_t i = 1; i <= size; ++i) {
    quota.Work();
    prefix[i + 1] = prefix[i] + end[order[i].value].has_value();
  }
  quota.Admit(1, sizeof(ForwardValueRegions) + alignof(std::max_align_t));
  auto proof = std::make_shared<ForwardValueRegions>();
  quota.Admit(prefix.back(), sizeof(ForwardValueRegion));
  proof->regions.reserve(prefix.back());
  quota.Admit(proof->regions.capacity() - prefix.back(), sizeof(ForwardValueRegion));
  for (std::uint32_t h = 0; h < size; ++h) {
    quota.Work();
    if (!end[h]) continue;
    const auto j = *end[h];
    const auto& first = dom[h];
    const auto& stop = dom[j.value];
    // Mutual immediate dominance/postdominance supplies a closed interval in
    // the dominance tree, excluding the continuation's entire subtree.
    // Select disjoint innermost regions in one census. Each original block
    // enters at most one local builder, including failed proposals.
    const auto nested = prefix[first.end] - prefix[first.begin] - (prefix[stop.end] - prefix[stop.begin]);
    const auto blocks = first.end - first.begin - (stop.end - stop.begin);
    if (nested != 1 || blocks < 2) continue;
    auto& region = proof->regions.emplace_back();
    quota.Size(region.blocks, blocks + 1);
    quota.Work(blocks);
    auto output = std::copy(order.begin() + first.begin, order.begin() + stop.begin, region.blocks.begin());
    std::copy(order.begin() + stop.end, order.begin() + first.end, output);
    region.blocks.back() = j;
  }
  if (proof->regions.empty()) return {};
  const auto proposed_members = IndexMembers(view, proof->regions, quota);
  const ControlId root{0};
  std::size_t kept = 0;
  for (std::size_t i = 0; i < proof->regions.size(); ++i) {
    quota.Work();
    auto& region = proof->regions[i];
    try {
      const auto local = LocalProjection(view, region, i, proposed_members, quota);
      region.control = BuildControlSkeleton(local.View(view), {&root, 1}, quota);
      if (region.control.nodes.front().next != ControlId{static_cast<std::uint32_t>(region.blocks.size() - 1)}) continue;
    } catch (Error error) {
      if (error == Error::kResourceLimit || error == Error::kWorkLimit) throw;
      continue;
    } catch (const ControlFailure&) { continue; }
    if (kept != i) proof->regions[kept] = std::move(region);
    ++kept;
  }
  proof->regions.resize(kept);
  if (!kept) return {};
  const auto members = IndexMembers(view, proof->regions, quota);
  const auto outer = OuterProjection(view, proof->regions, members, quota);
  const ControlNodeId entry{0};
  proof->outer = BuildForwardControlView(outer.graph.View(view), {&entry, 1}, quota);
  return Publish(view, std::move(proof), outer, members, quota, false);
}

void VerifyForwardValueRegions(const analysis::ValueProgram& graph, const ControlPlan& plan,
    ControlQuota& quota) {
  const ControlGraphView view(graph);
  const auto proof = plan.forward_regions->value_regions;
  Require(proof && !proof->regions.empty() && plan.revision == view.Revision() &&
      plan.cfg_revision == view.CfgRevision() && plan.forwarding.empty() && !plan.switches && plan.loops.empty());
  const auto members = IndexMembers(view, proof->regions, quota);
  const auto outer = OuterProjection(view, proof->regions, members, quota);
  const ControlNodeId entry{0};
  VerifyForwardControlView(outer.graph.View(view), {&entry, 1}, proof->outer, quota);
  // Rebind the checked subplans to original IDs, without rediscovering the
  // candidate boundaries or invoking either layout builder.
  const auto verified = Publish(view, proof, outer, members, quota, true);
  const auto& published = *plan.forward_regions;
  const auto& expected = *verified.forward_regions;
  quota.Work(plan.nodes.size() + plan.edges.size() + published.regions.size() + published.entries.size());
  Require(plan.entry == verified.entry && plan.nodes == verified.nodes && plan.edges == verified.edges &&
      published.regions == expected.regions && published.entries == expected.entries && published.outer == expected.outer &&
      published.layout == ForwardLayout{} && published.components.empty());
}
}  // namespace abcd::source
