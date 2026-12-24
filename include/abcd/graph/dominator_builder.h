// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/graph/dominance.h"
#include <algorithm>
#include <concepts>
#include <memory_resource>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace abcd::graph {
constexpr std::uint32_t kAbsent = UINT32_MAX;
constexpr std::uint32_t kFirstTreeStamp = 1;
struct DfsNode {
  std::uint32_t semi = 0;
  std::uint32_t label = kAbsent;
  std::uint32_t ancestor = kAbsent;
  // Semidominator buckets are drained before child indexing starts.
  // Both phases append a vertex to at most one intrusive list.
  std::uint32_t head = kAbsent;
  std::uint32_t next = kAbsent;
};
struct IndexedDfsNode : DfsNode {
  std::uint32_t pred_begin = 0;
  std::uint32_t pred_count = 0;
};
struct DfsFrame {
  std::uint32_t node = 0;
  std::uint32_t next = 0;
};

// Reverse analysis adds a virtual exit after the original vertices. Keep
// the incoming index as its outgoing rows and borrow the original edges in
// the opposite direction. Adapters may name additional semantic exit ports.
template<class Adjacency>
bool HasDominatorExit(const Adjacency& graph, std::size_t node, std::size_t degree) {
  if constexpr (requires { graph.Exits(node, degree); }) return graph.Exits(node, degree);
  return degree == 0;
}

template<class Adjacency>
struct TransposedDominatorAdjacency {
  Adjacency original;
  DominatorAdjacency incoming;
  std::size_t Size() const { return original.Size() + 1; }
  bool Valid(std::size_t) const { return true; }  // The inverse index is derived below.
  std::size_t Count(std::uint32_t node) const {
    return incoming.offsets[node + 1] - incoming.offsets[node];
  }
  BlockId Target(std::uint32_t node, std::size_t ordinal) const {
    return incoming.successors[incoming.offsets[node] + ordinal];
  }
  std::size_t PredecessorCount(std::uint32_t node) const {
    if (node == original.Size()) return 0;
    const auto degree = original.Count(node);
    return degree + HasDominatorExit(original, node, degree);
  }
  std::uint32_t PredecessorAt(std::uint32_t node, std::size_t ordinal) const {
    return ordinal < original.Count(node) ? original.Target(node, ordinal).value :
                                           static_cast<std::uint32_t>(original.Size());
  }
};

// A row projection borrows the original graph. Optional ValidEdge and
// Exits hooks stay on that projection, including for the indexed view.
template <class View>
concept DominatorRows =
    requires(const View& rows, std::uint32_t node, std::size_t ordinal) {
      { rows.Size() } -> std::convertible_to<std::size_t>;
      { rows.Valid(node) } -> std::convertible_to<bool>;
      { rows.Count(node) } -> std::convertible_to<std::size_t>;
      {
        rows.Target(node, ordinal).value
      } -> std::convertible_to<std::uint32_t>;
    };

template <DominatorRows View>
struct IndexedDominatorAdjacency : View {
  DominatorAdjacency incoming;
  std::size_t PredecessorCount(std::uint32_t node) const {
    return incoming.offsets[node + 1] - incoming.offsets[node];
  }
  std::uint32_t PredecessorAt(std::uint32_t node, std::size_t ordinal) const {
    return incoming.successors[incoming.offsets[node] + ordinal].value;
  }
};

// Before filling, offsets[row + 1] contains the count for row. Turn it
// into a write position. Appending exactly that many edges advances it to
// the final exclusive end, preserving input order without a scratch array.
// The caller proves the total fits before starting the fill.
inline void PrepareRowCursors(std::span<std::uint32_t> offsets) {
  std::uint32_t position = 0;
  for (std::size_t i = 1; i < offsets.size(); ++i) {
    const auto count = offsets[i];
    offsets[i] = position;
    position += count;
  }
}

template <DominatorRows Adjacency>
void IndexDominatorPredecessors(const Adjacency& graph, bool virtual_exit,
                                std::vector<std::uint32_t>& offsets,
                                std::vector<BlockId>& incoming) {
  const auto count = graph.Size();
  if (count >= kAbsent - virtual_exit) throw DominatorError::kResourceLimit;
  const auto size = count + virtual_exit;
  const auto visit = [&](auto record, bool validate) {
    for (std::uint32_t from = 0; from < count; ++from) {
      if (validate && !graph.Valid(from)) throw DominatorError::kInvalidEdge;
      const auto degree = graph.Count(from);
      for (std::size_t edge = 0; edge < degree; ++edge) {
        if constexpr (requires { graph.ValidEdge(from, edge); })
          if (validate && !graph.ValidEdge(from, edge))
            throw DominatorError::kInvalidEdge;
        const auto to = graph.Target(from, edge).value;
        if (validate && to >= count) throw DominatorError::kInvalidEdge;
        record(from, to);
      }
      if (virtual_exit && HasDominatorExit(graph, from, degree)) {
        record(from, count);
      }
    }
  };
  offsets.assign(size + 1, 0);
  std::uint32_t edges = 0;
  visit(
      [&](std::uint32_t, std::size_t to) {
        if (edges == kAbsent - 1) throw DominatorError::kResourceLimit;
        ++edges;
        ++offsets[to + 1];
      },
      true);
  incoming.resize(edges);
  PrepareRowCursors(offsets);
  visit([&](std::uint32_t from,
            std::size_t to) { incoming[offsets[to + 1]++] = {from}; },
        false);
}

template<class Adjacency, class Scratch = std::pmr::monotonic_buffer_resource>
class DominatorBuilder {
  static constexpr bool kLinkedSuccessors = requires(const Adjacency& graph) {
    graph.FirstOutgoing(std::uint32_t{});
  };
  static constexpr bool kLinkedPredecessors = requires(const Adjacency& graph) {
    graph.FirstIncoming(std::uint32_t{});
  };
  static constexpr bool kIndexedPredecessors = requires(const Adjacency& graph) {
    graph.PredecessorCount(std::uint32_t{});
  };
  static constexpr bool kBidirectional = kLinkedPredecessors || kIndexedPredecessors;
 public:
  DominatorBuilder(Adjacency graph, BlockId entry)
      : graph_(graph), entry_(entry.value) {}

  DominatorResult Build() {
    const auto count = graph_.Size();
    if (count == 0) return DominatorError::kEmptyGraph;
    if (entry_ >= count) return DominatorError::kInvalidEntry;
    if (count >= kAbsent) return DominatorError::kResourceLimit;
    std::size_t edges = 0;
    bool entry_reaches_other = false;
    if constexpr (kLinkedPredecessors) {
      edges = graph_.EdgeCount();
      if (edges >= kAbsent || !Allocate(tree_.nodes, count)) return DominatorError::kResourceLimit;
      // The adapter verifies both chains in physical order. Before DFS
      // it can use the result intervals as scratch and restore zeroes.
      if (!graph_.ValidateLinks(tree_.nodes, entry_, entry_reaches_other))
        return DominatorError::kInvalidEdge;
      tree_.work.edge_visits += edges;
    } else if constexpr (kLinkedSuccessors) {
      if (graph_.EdgeCount() >= kAbsent) return DominatorError::kResourceLimit;
      for (std::uint32_t node = 0; node < count; ++node) {
        for (auto edge = graph_.FirstOutgoing(node); edge != kAbsent; edge = graph_.NextOutgoing(edge)) {
          ++tree_.work.edge_visits;
          if (edges == graph_.EdgeCount() || !graph_.ValidOutgoing(node, edge))
            return DominatorError::kInvalidEdge;
          ++edges;
          entry_reaches_other |= node == entry_ && graph_.Successor(edge) != entry_;
        }
      }
    } else {
      for (std::size_t from=0;from<graph_.Size();++from) {
        if (!graph_.Valid(from))
          return DominatorError::kInvalidEdge;
        for (std::size_t i = 0; i < graph_.Count(from); ++i) {
          ++tree_.work.edge_visits;
          if constexpr (requires { graph_.ValidEdge(from, i); })
            if (!graph_.ValidEdge(from, i)) return DominatorError::kInvalidEdge;
          const auto target = graph_.Target(from, i).value;
          if (target >= count)
            return DominatorError::kInvalidEdge;
          entry_reaches_other |= from == entry_ && target != entry_;
        }
        if (edges >= kAbsent - graph_.Count(from))
          return DominatorError::kResourceLimit;
        edges += graph_.Count(from);
      }
    }
    if constexpr (!kLinkedPredecessors) {
      if (edges >= kAbsent || !Allocate(tree_.nodes, count)) return DominatorError::kResourceLimit;
    }
    // With no exit from the entry, self-edges and disconnected components
    // cannot add a reachable node. All edges still passed validation above.
    if (!entry_reaches_other) {
      auto& root = tree_.nodes[entry_];
      root.begin = kFirstTreeStamp;
      root.end = kFirstTreeStamp + 1;
      if constexpr (kLinkedSuccessors) tree_.entry_reaches_cycle = graph_.FirstOutgoing(entry_) != kAbsent;
      else tree_.entry_reaches_cycle = graph_.Count(entry_) != 0;
      return std::move(tree_);
    }
    if (!Allocate(order_, count) || !Allocate(stack_, count))
      return DominatorError::kResourceLimit;
    // An edge to a previously visited vertex may bypass its DFS parent.
    // If every edge respects that parent, no path can enter a proper
    // descendant of a subtree root without visiting the root first.
    // Each DFS parent then dominates its child and is a direct predecessor,
    // hence its immediate dominator. DFS intervals are already final.
    if (Discover()) return std::move(tree_);
    if (!Allocate(nodes_, count)) return DominatorError::kResourceLimit;
    if constexpr (!kBidirectional) {
      if (!Allocate(predecessors_, edges)) return DominatorError::kResourceLimit;
    }
    if constexpr (!kBidirectional) IndexPredecessors();
    ComputeParents();
    IndexTree();
    return std::move(tree_);
  }

 private:
  template <class T, class Allocator>
  bool Allocate(std::vector<T, Allocator>& values, std::size_t count) {
    if (count > values.max_size()) return false;
    values.resize(count);
    return true;
  }

  bool Discover() {
    bool parents_dominate = true;
    tree_.entry_reaches_cycle = false;
    const auto discover = [&](std::uint32_t node) {
      order_[reachable_++] = node;
      tree_.nodes[node].begin = reachable_;
    };
    discover(entry_);
    std::size_t depth = 0;
    const auto first = [&](std::uint32_t node) -> std::uint32_t {
      if constexpr (kLinkedSuccessors) return graph_.FirstOutgoing(node);
      return 0;
    };
    // Keep the active cursor local. Only suspended parents need a stack slot.
    DfsFrame frame{entry_, first(entry_)};
    for (;;) {
      const auto end = [&] {
        if constexpr (kLinkedSuccessors) return frame.next == kAbsent;
        else return frame.next == graph_.Count(frame.node);
      };
      if (end()) {
        tree_.nodes[frame.node].end = reachable_ + kFirstTreeStamp;
        if (!depth) break;
        frame = stack_[--depth];
        continue;
      }
      const auto next = [&] {
        if constexpr (kLinkedSuccessors) {
          const auto edge = frame.next;
          frame.next = graph_.NextOutgoing(edge);
          return graph_.Successor(edge);
        } else return graph_.Target(frame.node,frame.next++).value;
      };
      const auto target = next();
      ++tree_.work.edge_visits;
      auto& successor = tree_.nodes[target];
      if (successor.begin != 0) {
        // The active stack is exactly the ancestor chain of the source.
        // Back edges (including self loops) cannot bypass a parent.
        if (!successor.end) tree_.entry_reaches_cycle = true;
        else if (parents_dominate && tree_.nodes[successor.parent->value].end)
          parents_dominate = false;
        continue;
      }
      successor.parent = BlockId{frame.node};
      discover(target);
      stack_[depth++] = frame;
      frame = {target, first(target)};
    }
    return parents_dominate;
  }

  template<class Visit>
  void VisitSuccessors(std::uint32_t from, Visit visit) {
    if constexpr (kLinkedSuccessors) {
      for (auto edge = graph_.FirstOutgoing(from); edge != kAbsent; edge = graph_.NextOutgoing(edge))
        visit(graph_.Successor(edge));
    } else {
      for (std::size_t i = 0; i < graph_.Count(from); ++i) visit(graph_.Target(from, i).value);
    }
  }

  void IndexPredecessors() {
    for (std::uint32_t from=0;from<graph_.Size();++from) {
      VisitSuccessors(from, [&](std::uint32_t to) {
        ++nodes_[to].pred_count;
        ++tree_.work.edge_visits;
      });
    }
    std::uint32_t offset = 0;
    for (auto& node : nodes_) {
      node.pred_begin = offset;
      offset += node.pred_count;
      node.pred_count = 0;
    }
    for (std::uint32_t from = 0; from < graph_.Size(); ++from) {
      VisitSuccessors(from, [&](std::uint32_t to) {
        auto& target = nodes_[to];
        predecessors_[target.pred_begin + target.pred_count++] = from;
        ++tree_.work.edge_visits;
      });
    }
  }

  std::uint32_t Eval(std::uint32_t vertex) {
    std::size_t length = 0;
    auto cursor = vertex;
    while (nodes_[cursor].ancestor != kAbsent &&
           nodes_[nodes_[cursor].ancestor].ancestor != kAbsent) {
      // ComputeParents runs between the two DFS traversals. Neither has
      // live frames here, and Eval never nests another Eval.
      stack_[length++].node = cursor;
      cursor = nodes_[cursor].ancestor;
      ++tree_.work.eval_steps;
    }
    // Reverse the compress recursion. Updating ancestors on descent would lose
    // the minimum-semidominator label on the remaining path.
    while (length != 0) {
      auto& node = nodes_[stack_[--length].node];
      const auto& ancestor = nodes_[node.ancestor];
      if (nodes_[ancestor.label].semi < nodes_[node.label].semi)
        node.label = ancestor.label;
      node.ancestor = ancestor.ancestor;
      ++tree_.work.eval_steps;
    }
    return nodes_[vertex].label;
  }

  void ComputeParents() {
    for (std::uint32_t i = reachable_ - 1; i != 0; --i) {
      const auto vertex = order_[i];
      auto& node = nodes_[vertex];
      const auto dfs_parent = tree_.nodes[vertex].parent->value;
      node.label = vertex;
      const auto single = [&] {
        if constexpr (kLinkedPredecessors) {
          const auto edge = graph_.FirstIncoming(vertex);
          return edge != kAbsent && graph_.NextIncoming(edge) == kAbsent;
        } else if constexpr (kIndexedPredecessors) {
          return graph_.PredecessorCount(vertex) == 1;
        } else return node.pred_count == 1;
      };
      if (single()) {
        // A reachable non-entry vertex with one incoming edge is discovered
        // through that edge. Its DFS parent is its semidominator and immediate
        // dominator. Other vertices still use the same LINK and parent bucket.
        node.semi = tree_.nodes[dfs_parent].begin;
        // The provisional DFS parent is already final.
      } else {
        node.semi = i + 1;
        const auto consider = [&](std::uint32_t pred) {
          ++tree_.work.edge_visits;
          // Earlier vertices (including the root) are still unlinked.
          // Their EVAL is their own DFS number. Later vertices already
          // have a label and semidominator from this descending pass.
          const auto rank = tree_.nodes[pred].begin;
          if (rank != 0)
            node.semi = std::min(node.semi, rank <= i + 1 ? rank : nodes_[Eval(pred)].semi);
        };
        if constexpr (kLinkedPredecessors) {
          for (auto edge = graph_.FirstIncoming(vertex); edge != kAbsent; edge = graph_.NextIncoming(edge))
            consider(graph_.Predecessor(edge));
        } else if constexpr (kIndexedPredecessors) {
          for (std::size_t j = 0; j < graph_.PredecessorCount(vertex); ++j)
            consider(graph_.PredecessorAt(vertex, j));
        } else {
          for (std::uint32_t j = 0; j < node.pred_count; ++j)
            consider(predecessors_[node.pred_begin + j]);
        }
        auto& bucket = nodes_[order_[node.semi - 1]].head;
        node.next = bucket;
        bucket = vertex;
      }
      node.ancestor = dfs_parent;  // LINK(parent, vertex), simple LT variant.
      auto& parent = nodes_[dfs_parent];
      auto pending = parent.head;
      parent.head = kAbsent;
      while (pending != kAbsent) {
        auto& candidate = nodes_[pending];
        const auto label = Eval(pending);
        // LINK has consumed this vertex's DFS parent. Use the result
        // slot for its tentative dominator until the forward correction.
        tree_.nodes[pending].parent = BlockId{
            nodes_[label].semi < candidate.semi ? label : dfs_parent};
        pending = candidate.next;
      }
    }
    for (std::uint32_t i = 1; i < reachable_; ++i) {
      const auto vertex = order_[i];
      auto& parent = tree_.nodes[vertex].parent;
      if (parent->value != order_[nodes_[vertex].semi - 1])
        parent = tree_.nodes[parent->value].parent;
    }
  }

  void IndexTree() {
    for (std::uint32_t i = reachable_; i > 1; --i) {
      const auto vertex = order_[i - 1];
      auto& node = nodes_[vertex];
      auto& first = nodes_[tree_.nodes[vertex].parent->value].head;
      node.next = first;
      first = vertex;
    }
    std::uint32_t stamp = kFirstTreeStamp;
    tree_.nodes[entry_].begin = stamp++;
    std::size_t depth = 1;
    stack_[0] = {entry_, nodes_[entry_].head};
    while (depth != 0) {
      auto& frame = stack_[depth - 1];
      if (frame.next == kAbsent) {
        tree_.nodes[frame.node].end = stamp;
        --depth;
      } else {
        const auto child = frame.next;
        frame.next = nodes_[child].next;
        tree_.nodes[child].begin = stamp++;
        stack_[depth++] = {child, nodes_[child].head};
      }
    }
  }

  Adjacency graph_;
  std::uint32_t entry_;
  DominatorTree tree_;
  Scratch memory_;
  std::pmr::vector<std::conditional_t<kBidirectional, DfsNode, IndexedDfsNode>> nodes_{&memory_};
  std::pmr::vector<std::uint32_t> order_{&memory_}, predecessors_{&memory_};
  std::pmr::vector<DfsFrame> stack_{&memory_};
  std::uint32_t reachable_ = 0;
};
template<class Scratch = std::pmr::monotonic_buffer_resource, class Adjacency>
DominatorResult BuildPostdominators(Adjacency original) try {
  const auto blocks = original.Size();
  if (blocks >= kAbsent - 1) return DominatorError::kResourceLimit;
  std::vector<std::uint32_t> offsets;
  std::vector<BlockId> predecessors;
  IndexDominatorPredecessors(original, true, offsets, predecessors);
  auto result = DominatorBuilder<TransposedDominatorAdjacency<Adjacency>, Scratch>(TransposedDominatorAdjacency<Adjacency>{original, {offsets, predecessors}},
      {static_cast<std::uint32_t>(blocks)}).Build();
  return result;
} catch (DominatorError error) { return error; }
  catch (const std::bad_alloc&) { return DominatorError::kResourceLimit; }
  catch (const std::length_error&) { return DominatorError::kResourceLimit; }
 }  // namespace abcd::graph
