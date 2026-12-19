// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "flow_dominance.h"
#include <utility>
#include "tree_checks.h"
#include "recovery_scratch.h"
#include "../analysis/dominator_builder.h"
#include <limits>
#include <stdexcept>
namespace abcd::source {
namespace {
struct FlowSuccessors {
  const RecoveryFlow& flow;
  std::size_t Size() const { return flow.events.size(); }
  std::size_t EdgeCount() const { return flow.ActiveEdgeCount(); }
  static std::uint32_t Cursor(FlowLink link) { return link ? *link : analysis::detail::kAbsent; }
  std::uint32_t FirstOutgoing(std::uint32_t node) const { return Cursor(flow.events[node].outgoing); }
  std::uint32_t NextOutgoing(std::uint32_t edge) const { return Cursor(flow.edges[edge].outgoing); }
  std::uint32_t Successor(std::uint32_t edge) const { return flow.edges[edge].to.value; }
  bool ValidOutgoing(std::uint32_t, std::uint32_t edge) const {
    return edge < flow.edges.size() && flow.edges[edge].active && Successor(edge) < Size();
  }
};
struct FlowAdjacency : FlowSuccessors {
  std::uint32_t FirstIncoming(std::uint32_t node) const { return Cursor(flow.events[node].incoming); }
  std::uint32_t NextIncoming(std::uint32_t edge) const { return Cursor(flow.edges[edge].incoming); }
  std::uint32_t Predecessor(std::uint32_t edge) const { return flow.edges[edge].from.value; }
  bool ValidateLinks(std::span<analysis::DominatorNode> rows, std::uint32_t entry,
                     bool& entry_reaches_other) const {
    // Active edges are prepended in increasing physical ID order. Replaying
    // that insertion checks ownership, strict descent and exact coverage of
    // both lists, including unreachable components. Zero means no head.
    const auto head = [](FlowLink link) { return link ? *link + 1U : 0U; };
    std::size_t active = 0;
    for (std::uint32_t i = 0; i < flow.edges.size(); ++i) {
      const auto& edge = flow.edges[i];
      if (!edge.active) continue;
      const auto from = edge.from.value, to = edge.to.value;
      if (from >= rows.size() || to >= rows.size()) return false;
      auto& outgoing = rows[from].end;
      auto& incoming = rows[to].begin;
      if (head(edge.outgoing) != outgoing || head(edge.incoming) != incoming) return false;
      outgoing = incoming = i + 1;
      entry_reaches_other |= from == entry && to != entry;
      ++active;
    }
    if (active != EdgeCount()) return false;
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (rows[i].begin != head(flow.events[i].incoming) ||
          rows[i].end != head(flow.events[i].outgoing)) return false;
      rows[i].begin = rows[i].end = 0;
    }
    return true;
  }
};
}
std::variant<FlowDominance,TreeStructureError> AnalyzeFlowDominance(
    const RecoveryFlow& flow) {
  try {
    constexpr auto limit=std::numeric_limits<std::uint32_t>::max();
    RequireTree(flow.events.size()<limit && flow.edges.size()<limit,TreeStructureError::kResourceLimit);
    // Builder/refiner links point back to earlier arena entries. Ownership,
    // decreasing links, and exact coverage verify both directions without
    // copying adjacency. A graph without these links still uses the existing
    // successor projection and reverse index.
    analysis::detail::DominatorBuilder builder(FlowAdjacency{{flow}}, {flow.entry.value});
    auto linked = builder.Build();
    if (auto* tree = std::get_if<analysis::DominatorTree>(&linked)) {
      return FlowDominance{std::move(*tree), &flow, flow.TopologyStamp()};
    }
    const auto link_error = std::get<analysis::DominatorError>(linked);
    if (link_error != analysis::DominatorError::kInvalidEdge) {
      switch (link_error) {
        case analysis::DominatorError::kWorkLimit: return TreeStructureError::kWorkLimit;
        case analysis::DominatorError::kResourceLimit: return TreeStructureError::kResourceLimit;
        default: return TreeStructureError::kTarget;
      }
    }
    auto analyzed=analysis::detail::DominatorBuilder(FlowSuccessors{flow}, {flow.entry.value}).Build();
    if(const auto* error=std::get_if<analysis::DominatorError>(&analyzed)) {
      switch(*error) {
        case analysis::DominatorError::kEmptyGraph: case analysis::DominatorError::kInvalidEntry:
        case analysis::DominatorError::kInvalidEdge: return TreeStructureError::kTarget;
        case analysis::DominatorError::kWorkLimit:return TreeStructureError::kWorkLimit;
        case analysis::DominatorError::kResourceLimit:return TreeStructureError::kResourceLimit;
      }
    }
    auto tree=std::get<analysis::DominatorTree>(std::move(analyzed));
    return FlowDominance{std::move(tree),&flow,flow.TopologyStamp()};
  } catch(analysis::DominatorError error) {
    return error == analysis::DominatorError::kWorkLimit ? TreeStructureError::kWorkLimit :
        TreeStructureError::kResourceLimit;
  } catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
FlowDominanceCache::~FlowDominanceCache() { Reset(); }

void FlowDominanceCache::Reset() {
  if (!order_) return;
  order_.reset();
}

std::optional<FlowDominance> FlowDominanceCache::Take(const RecoveryFlow& flow) {
  RequireTree(&flow == &flow_, TreeStructureError::kOwnership);
  if (!order_ || !order_->Matches(flow) || entry_ != flow.entry) return std::nullopt;
  return std::exchange(order_, std::nullopt);
}

const FlowDominance& FlowDominanceCache::For(const RecoveryFlow& flow) {
  RequireTree(&flow == &flow_, TreeStructureError::kOwnership);
  if (order_ && order_->Matches(flow) && entry_ == flow.entry) return *order_;
  Reset();
  auto built = AnalyzeFlowDominance(flow);
  if (const auto* error = std::get_if<TreeStructureError>(&built)) throw *error;
  auto order = std::get<FlowDominance>(std::move(built));
  entry_ = flow.entry;
  return order_.emplace(std::move(order));
}

bool HasReferenceBypassing(const RecoveryFlow& flow, SymbolId binding,
    FlowPoint commit) {
  const auto size = flow.events.size();
  RequireTree(flow.entry.value < size && commit.value < size, TreeStructureError::kTarget);
  if (flow.entry == commit) return false;
  enum class Visit : std::uint8_t { kUnseen, kSeen, kReference };
  PhaseArena memory;
  std::pmr::vector<Visit> visited(&memory);
  std::pmr::vector<FlowPoint> pending(&memory);
  visited.resize(size);
  for (const auto& reference : flow.references) {
    if (reference.binding != binding) continue;
    RequireTree(reference.point.value < size, TreeStructureError::kTarget);
    visited[reference.point.value] = Visit::kReference;
  }
  const auto reach = [&](FlowPoint point) {
    auto& flag = visited[point.value];
    if (point == commit || flag == Visit::kSeen) return false;
    if (flag == Visit::kReference) return true;
    flag = Visit::kSeen;
    pending.push_back(point);
    return false;
  };
  if (reach(flow.entry)) return true;
  while (!pending.empty()) {
    const auto point = pending.back();
    pending.pop_back();
    for (auto edge = flow.events[point.value].outgoing; edge; edge = flow.edges[*edge].outgoing) {
      const auto target = flow.edges[*edge].to;
      RequireTree(target.value < size, TreeStructureError::kTarget);
      if (reach(target)) return true;
    }
  }
  return false;
}

void RecoveryTopology::Capture(const RecoveryFlow& flow, const FlowDominance& order,
                               const FlowReachability& reachability) {
  if (!heads_.empty() || !order.Matches(flow) || reachability.owner_ != &flow) return;
  RecoveryTopology base;
  base.entry_ = flow.entry;
  base.heads_.reserve(flow.events.size());
  for (const auto& event : flow.events) base.heads_.push_back({event.incoming, event.outgoing});
  base.edges_ = flow.edges;
  base.order_ = order.tree;
  base.incoming_ = reachability.adjacency_.incoming;
  *this = std::move(base);
}

bool RecoveryTopology::Matches(const RecoveryFlow& flow) const {
  if (heads_.empty() || entry_ != flow.entry || heads_.size() != flow.events.size() ||
      edges_.size() != flow.edges.size() || incoming_.size() != heads_.size()) return false;
  for (std::size_t i = 0; i < edges_.size(); ++i) {
    const auto& a = edges_[i];
    const auto& b = flow.edges[i];
    if (a.from != b.from || a.to != b.to || a.completion != b.completion ||
        a.active != b.active || a.present != b.present ||
        a.incoming != b.incoming || a.outgoing != b.outgoing) return false;
  }
  for (std::size_t i = 0; i < heads_.size(); ++i)
    if (heads_[i].incoming != flow.events[i].incoming ||
        heads_[i].outgoing != flow.events[i].outgoing) return false;
  return true;
}

FlowReachability FlowReachability::FromDominance(const RecoveryFlow& flow,
    const FlowDominance& dominance, std::vector<SoleFlowEdge>&& incoming) {
  RequireTree(dominance.Matches(flow) && dominance.tree.nodes.size() == flow.events.size() &&
      incoming.size() == flow.events.size(),
              TreeStructureError::kOwnership);
  FlowReachability result;
  result.owner_ = &flow;
  result.topology_ = flow.TopologyStamp();
  result.entry_ = flow.entry;
  auto& points = result.adjacency_.points;
  points.resize(flow.events.size());
  for (std::size_t i = 0; i < points.size(); ++i)
    points[i] = dominance.tree.nodes[i].begin != 0;
  result.adjacency_.incoming = std::move(incoming);
  return result;
}
FlowReachability::Adjacency FlowReachability::Take(const RecoveryFlow& flow) {
  RequireTree(owner_ == &flow && topology_ == flow.TopologyStamp() && entry_ == flow.entry &&
      adjacency_.points.size() == flow.events.size(), TreeStructureError::kOwnership);
  owner_ = nullptr;
  return std::move(adjacency_);
}

}
