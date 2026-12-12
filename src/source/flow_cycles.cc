// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "flow_cycles.h"

#include "abcd/analysis/exception_flow.h"
#include "tree_checks.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace abcd::source {
namespace {
constexpr auto kAbsent = std::numeric_limits<std::uint32_t>::max();

struct RecoverySuccessors {
  const RecoveryFlow& flow;
  std::size_t Size() const { return flow.events.size(); }
  std::uint32_t First(std::uint32_t node) const {
    const auto edge = flow.events[node].outgoing;
    return edge ? *edge : kAbsent;
  }
  std::uint32_t Next(std::uint32_t, std::uint32_t edge) const {
    const auto next = flow.edges[edge].outgoing;
    return next ? *next : kAbsent;
  }
  std::uint32_t Target(std::uint32_t, std::uint32_t edge) const { return flow.edges[edge].to.value; }
};
struct IndexedSuccessors {
  std::span<const std::uint32_t> offsets, edges;
  std::span<const FlowEdge> connections;
  std::size_t Size() const { return offsets.size() - 1; }
  std::uint32_t First(std::uint32_t node) const {
    return offsets[node] == offsets[node + 1] ? kAbsent : offsets[node];
  }
  std::uint32_t Next(std::uint32_t node, std::uint32_t edge) const {
    return edge + 1 == offsets[node + 1] ? kAbsent : edge + 1;
  }
  std::uint32_t Target(std::uint32_t, std::uint32_t edge) const { return connections[edges[edge]].to.value; }
};
struct ValueSuccessors {
  const analysis::ValueProgram& graph;
  std::size_t Size() const { return graph.blocks.size(); }
  std::uint32_t First(std::uint32_t node) const {
    const auto& block = graph.blocks[node];
    return block.edge_count ? block.first_edge.value : kAbsent;
  }
  std::uint32_t Next(std::uint32_t node, std::uint32_t edge) const {
    const auto& block = graph.blocks[node];
    return edge + 1 == block.first_edge.value + block.edge_count ? kAbsent : edge + 1;
  }
  std::uint32_t Target(std::uint32_t, std::uint32_t edge) const { return graph.edges[edge].target.value; }
};
struct ExceptionSuccessors {
  const analysis::ExceptionFlow& flow;
  std::size_t Size() const { return flow.nodes.size(); }
  std::uint32_t First(std::uint32_t node) const {
    return flow.nodes[node].successor_count ? 0 : kAbsent;
  }
  std::uint32_t Next(std::uint32_t node, std::uint32_t edge) const {
    return edge + 1 == flow.nodes[node].successor_count ? kAbsent : edge + 1;
  }
  std::uint32_t Target(std::uint32_t node, std::uint32_t edge) const {
    return flow.nodes[node].successors[edge].target.value;
  }
};

// Iterative Tarjan borrows outgoing rows. Reverse the component numbering:
// extraction is sink-first, while clients consume the condensation DAG
// source-first. No reverse edges or recursion are required.
template<class Adjacency>
FlowCycles SolveCycles(const Adjacency& graph) {
  struct Node {
    std::uint32_t index = kAbsent, low = kAbsent;
    bool active = false, self = false;
  };
  struct Frame { std::uint32_t node, edge; };
  FlowCycles result;
  std::vector<Node> nodes;
  std::vector<Frame> search;
  std::vector<std::uint32_t> active;
  const auto count = graph.Size();
  nodes.resize(count);
  search.resize(count);
  active.resize(count);
  result.cyclic.resize(count);
  result.components.resize(count);
  std::size_t depth = 0, pending = 0;
  std::uint32_t next_index = 0, component = 0;
  const auto push = [&](std::uint32_t node) {
    nodes[node] = {next_index, next_index, true, false};
    ++next_index;
    search[depth++] = {node, graph.First(node)};
    active[pending++] = node;
  };
  for (std::uint32_t root = 0; root < count; ++root) {
    if (nodes[root].index != kAbsent) continue;
    push(root);
    while (depth) {
      auto& frame = search[depth - 1];
      auto& node = nodes[frame.node];
      if (frame.edge != kAbsent) {
        const auto target = graph.Target(frame.node, frame.edge);
        frame.edge = graph.Next(frame.node, frame.edge);
        node.self |= target == frame.node;
        const auto& other = nodes[target];
        if (other.index == kAbsent) push(target);
        else if (other.active) node.low = std::min(node.low, other.index);
        continue;
      }
      if (node.low == node.index) {
        const auto cyclic = node.self || active[pending - 1] != frame.node;
        std::uint32_t member;
        do {
          member = active[--pending];
          nodes[member].active = false;
          result.cyclic[member] = cyclic;
          result.components[member] = {component};
        } while (member != frame.node);
        ++component;
      }
      --depth;
      if (depth) {
        auto& parent = nodes[search[depth - 1].node];
        parent.low = std::min(parent.low, node.low);
      }
    }
  }
  for (auto& id : result.components) {
    id.value = component - 1 - id.value;
  }
  return result;
}

bool HasOutgoingLinks(const RecoveryFlow& flow) {
  const RecoverySuccessors links{flow};
  std::size_t seen = 0;
  for (std::uint32_t node = 0; node < flow.events.size(); ++node) {
    for (auto edge = links.First(node); edge != kAbsent;) {
      if (edge >= flow.edges.size() || !flow.edges[edge].active || flow.edges[edge].from.value != node)
        return false;
      RequireTree(flow.edges[edge].to.value < flow.events.size(), TreeStructureError::kTarget);
      const auto next = links.Next(node, edge);
      if (next != kAbsent && next >= edge) return false;
      ++seen;
      edge = next;
    }
  }
  return seen == flow.ActiveEdgeCount();
}
}  // namespace

std::variant<FlowCycles, TreeStructureError> AnalyzeFlowCycles(
    const RecoveryFlow& flow) try {
  const auto count = flow.events.size();
  RequireTree(count < kAbsent && flow.edges.size() < kAbsent, TreeStructureError::kResourceLimit);
  if (HasOutgoingLinks(flow)) return SolveCycles(RecoverySuccessors{flow});

  // Edge-only callers may omit the links. Index edge IDs once; endpoints
  // remain in the input arena, including parallel and exceptional arcs.
  std::vector<std::uint32_t> offsets, edges;
  offsets.resize(count + 1);
  edges.resize(flow.ActiveEdgeCount());
  for (const auto& edge : flow.edges) {
    if (!edge.active) continue;
    RequireTree(edge.from.value < count && edge.to.value < count, TreeStructureError::kTarget);
    ++offsets[edge.from.value + 1];
  }
  for (std::size_t i = 1; i <= count; ++i) {
    offsets[i] += offsets[i - 1];
  }
  for (std::uint32_t edge = 0; edge < flow.edges.size(); ++edge) {
    if (!flow.edges[edge].active) continue;
    edges[offsets[flow.edges[edge].from.value]++] = edge;
  }
  for (std::size_t i = count; i; --i) {
    offsets[i] = offsets[i - 1];
  }
  offsets[0] = 0;
  return SolveCycles(IndexedSuccessors{offsets, edges, flow.edges});
} catch (TreeStructureError error) { return error; }
  catch (const std::bad_alloc&) { return TreeStructureError::kResourceLimit; }
  catch (const std::length_error&) { return TreeStructureError::kResourceLimit; }

std::variant<FlowCycles, TreeStructureError> AnalyzeFlowCycles(
    const analysis::ValueProgram& graph) try {
  const auto count = graph.blocks.size();
  RequireTree(count < kAbsent && graph.edges.size() < kAbsent, TreeStructureError::kResourceLimit);
  std::size_t next = 0;
  for (std::uint32_t node = 0; node < count; ++node) {
    const auto& block = graph.blocks[node];
    RequireTree(block.first_edge.value == next && block.edge_count <= graph.edges.size() - next,
                TreeStructureError::kTarget);
    for (unsigned i = 0; i < block.edge_count; ++i) {
      const auto& edge = graph.edges[next++];
      RequireTree(edge.source.value == node && edge.target.value < count, TreeStructureError::kTarget);
    }
  }
  RequireTree(next == graph.edges.size(), TreeStructureError::kTarget);
  return SolveCycles(ValueSuccessors{graph});
} catch (TreeStructureError error) { return error; }
  catch (const std::bad_alloc&) { return TreeStructureError::kResourceLimit; }
  catch (const std::length_error&) { return TreeStructureError::kResourceLimit; }

std::variant<FlowCycles, TreeStructureError> AnalyzeFlowCycles(
    const analysis::ExceptionFlow& flow) try {
  RequireTree(flow.nodes.size() < kAbsent, TreeStructureError::kResourceLimit);
  for (const auto& node : flow.nodes) {
    RequireTree(node.successor_count <= node.successors.size(), TreeStructureError::kTarget);
    for (const auto& edge : std::span(node.successors).first(node.successor_count)) {
      RequireTree(edge.target.value < flow.nodes.size(), TreeStructureError::kTarget);
    }
  }
  return SolveCycles(ExceptionSuccessors{flow});
} catch (TreeStructureError error) { return error; }
  catch (const std::bad_alloc&) { return TreeStructureError::kResourceLimit; }
  catch (const std::length_error&) { return TreeStructureError::kResourceLimit; }
}  // namespace abcd::source
