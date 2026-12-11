// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_DOMINATOR_BUILDER_H_
#define ABCD_ANALYSIS_DOMINATOR_BUILDER_H_

#include "abcd/analysis/dominators.h"

#include <algorithm>
#include <type_traits>
#include <utility>

namespace abcd::analysis::detail {
constexpr std::uint32_t kAbsent = UINT32_MAX;
constexpr std::uint32_t kFirstTreeStamp = 1;
struct DfsNode {
  std::uint32_t number = 0;
  std::uint32_t parent = kAbsent;
  std::uint32_t semi = 0;
  std::uint32_t label = kAbsent;
  std::uint32_t ancestor = kAbsent;
  std::uint32_t idom = kAbsent;
  std::uint32_t bucket_head = kAbsent;
  std::uint32_t bucket_next = kAbsent;
  std::uint32_t child_head = kAbsent;
  std::uint32_t child_next = kAbsent;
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

template<class Adjacency, class Array, class Step>
void IndexDominatorPredecessors(const Adjacency& graph, bool virtual_exit, Array array, Step step,
    std::vector<std::uint32_t>& offsets, std::vector<BlockId>& incoming,
    std::vector<std::uint32_t>& cursor) {
  const auto count = graph.Size();
  if (count >= kAbsent - virtual_exit) throw DominatorError::kResourceLimit;
  const auto size = count + virtual_exit;
  const auto visit = [&](auto record, bool validate) {
    for (std::uint32_t from = 0; from < count; ++from) {
      step();
      if (validate && !graph.Valid(from)) throw DominatorError::kInvalidEdge;
      const auto degree = graph.Count(from);
      for (std::size_t edge = 0; edge < degree; ++edge) {
        step();
        if constexpr (requires { graph.ValidEdge(from, edge); })
          if (validate && !graph.ValidEdge(from, edge)) throw DominatorError::kInvalidEdge;
        const auto to = graph.Target(from, edge).value;
        if (validate && to >= count) throw DominatorError::kInvalidEdge;
        record(from, to);
      }
      if (virtual_exit && HasDominatorExit(graph, from, degree)) {
        step();
        record(from, count);
      }
    }
  };
  array(offsets, size + 1);
  std::uint32_t edges = 0;
  visit([&](std::uint32_t, std::size_t to) {
    if (edges == kAbsent - 1) throw DominatorError::kResourceLimit;
    ++edges;
    ++offsets[to + 1];
  }, true);
  array(incoming, edges);
  array(cursor, size);
  for (std::size_t node = 0; node < size; ++node) {
    step();
    cursor[node] = offsets[node];
    offsets[node + 1] += offsets[node];
  }
  visit([&](std::uint32_t from, std::size_t to) { incoming[cursor[to]++] = {from}; }, false);
}

template<class Adjacency>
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
  DominatorBuilder(Adjacency graph, BlockId entry,
                   DominatorBudget budget)
      : graph_(graph), entry_(entry.value), budget_(budget.bytes),
        remaining_work_(budget.work) {}
  [[nodiscard]] std::uint64_t Work() const { return tree_.work.steps; }

  DominatorResult Build() {
    const auto count = graph_.Size();
    if (count == 0) return DominatorError::kEmptyGraph;
    if (entry_ >= count) return DominatorError::kInvalidEntry;
    if (count >= kAbsent) return DominatorError::kResourceLimit;
    std::size_t edges = 0;
    bool entry_reaches_other = false;
    if constexpr (kLinkedSuccessors) {
      if (graph_.EdgeCount() >= kAbsent) return DominatorError::kResourceLimit;
      std::size_t outgoing = 0, incoming = 0;
      for (std::uint32_t node = 0; node < count; ++node) {
        Step();
        for (auto edge = graph_.FirstOutgoing(node); edge != kAbsent; edge = graph_.NextOutgoing(edge)) {
          Step();
          ++tree_.work.edge_visits;
          if (outgoing == graph_.EdgeCount() || !graph_.ValidOutgoing(node, edge))
            return DominatorError::kInvalidEdge;
          ++outgoing;
          entry_reaches_other |= node == entry_ && graph_.Successor(edge) != entry_;
        }
        if constexpr (kLinkedPredecessors) {
          for (auto edge = graph_.FirstIncoming(node); edge != kAbsent; edge = graph_.NextIncoming(edge)) {
            Step();
            ++tree_.work.edge_visits;
            if (!graph_.ValidIncoming(node, edge)) return DominatorError::kInvalidEdge;
            ++incoming;
          }
        }
      }
      if constexpr (kLinkedPredecessors) {
        if (outgoing != graph_.EdgeCount() || incoming != graph_.EdgeCount())
          return DominatorError::kInvalidEdge;
      }
      edges = outgoing;
    } else {
      for (std::size_t from=0;from<graph_.Size();++from) {
        Step();
        if (!graph_.Valid(from))
          return DominatorError::kInvalidEdge;
        for (std::size_t i = 0; i < graph_.Count(from); ++i) {
          Step();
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
    if (edges >= kAbsent || !Allocate(tree_.nodes, count))
      return DominatorError::kResourceLimit;
    // With no exit from the entry, self-edges and disconnected components
    // cannot add a reachable node. All edges still passed validation above.
    if (!entry_reaches_other) {
      Step();
      auto& root = tree_.nodes[entry_];
      root.begin = kFirstTreeStamp;
      root.end = kFirstTreeStamp + 1;
      if constexpr (kLinkedSuccessors) tree_.entry_reaches_cycle = graph_.FirstOutgoing(entry_) != kAbsent;
      else tree_.entry_reaches_cycle = graph_.Count(entry_) != 0;
      return std::move(tree_);
    }
    if (!Allocate(nodes_, count) || !Allocate(order_, count) ||
        !Allocate(stack_, count) || !Allocate(path_, count))
      return DominatorError::kResourceLimit;
    if constexpr (!kBidirectional) {
      if (!Allocate(predecessors_, edges)) return DominatorError::kResourceLimit;
    }
    Discover();
    if constexpr (!kBidirectional) IndexPredecessors();
    ComputeParents();
    IndexTree();
    return std::move(tree_);
  }

 private:
  void Step(std::size_t count = 1) {
    if (remaining_work_) {
      if (count > *remaining_work_) throw DominatorError::kWorkLimit;
      *remaining_work_ -= count;
    }
    tree_.work.steps += count;
  }
  template <class T>
  bool Allocate(std::vector<T>& values, std::size_t count) {
    Step(count);
    auto& spent = tree_.work.allocated_bytes;
    if (count > values.max_size() || count > (budget_ - spent) / sizeof(T))
      return false;
    // Every vector is allocated exactly once; no old/new growing buffers.
    values.resize(count);
    if (values.capacity() > (budget_ - spent) / sizeof(T)) return false;
    spent += values.capacity() * sizeof(T);
    return true;
  }

  void Discover() {
    tree_.entry_reaches_cycle = false;
    const auto discover = [&](std::uint32_t node) {
      order_[reachable_++] = node;
      nodes_[node].number = reachable_;
      nodes_[node].semi = reachable_;
      nodes_[node].label = node;
    };
    discover(entry_);
    std::size_t depth = 1;
    const auto first = [&](std::uint32_t node) -> std::uint32_t {
      if constexpr (kLinkedSuccessors) return graph_.FirstOutgoing(node);
      return 0;
    };
    stack_[0] = {entry_, first(entry_)};
    while (depth != 0) {
      Step();
      auto& frame = stack_[depth - 1];
      const auto end = [&] {
        if constexpr (kLinkedSuccessors) return frame.next == kAbsent;
        else return frame.next == graph_.Count(frame.node);
      };
      if (end()) {
        // `end` has no tree-interval meaning until IndexTree. Reuse it to
        // distinguish a completed DFS vertex from one still on the stack.
        tree_.nodes[frame.node].end = kFirstTreeStamp;
        --depth;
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
      if (nodes_[target].number != 0) {
        tree_.entry_reaches_cycle |= tree_.nodes[target].end == 0;
        continue;
      }
      nodes_[target].parent = frame.node;
      discover(target);
      stack_[depth++] = {target, first(target)};
    }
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
      Step();
      VisitSuccessors(from, [&](std::uint32_t to) {
        Step();
        ++nodes_[to].pred_count;
        ++tree_.work.edge_visits;
      });
    }
    std::uint32_t offset = 0;
    for (auto& node : nodes_) {
      Step();
      node.pred_begin = offset;
      offset += node.pred_count;
      node.pred_count = 0;
    }
    for (std::uint32_t from = 0; from < graph_.Size(); ++from) {
      Step();
      VisitSuccessors(from, [&](std::uint32_t to) {
        Step();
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
      Step();
      path_[length++] = cursor;
      cursor = nodes_[cursor].ancestor;
      ++tree_.work.eval_steps;
    }
    // Reverse the compress recursion. Updating ancestors on descent would lose
    // the minimum-semidominator label on the remaining path.
    while (length != 0) {
      Step();
      auto& node = nodes_[path_[--length]];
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
      Step();
      const auto vertex = order_[i];
      auto& node = nodes_[vertex];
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
        node.semi = nodes_[node.parent].number;
        node.idom = node.parent;
      } else {
        const auto consider = [&](std::uint32_t pred) {
          Step();
          ++tree_.work.edge_visits;
          if (nodes_[pred].number != 0)
            node.semi = std::min(node.semi, nodes_[Eval(pred)].semi);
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
        auto& bucket = nodes_[order_[node.semi - 1]].bucket_head;
        node.bucket_next = bucket;
        bucket = vertex;
      }
      node.ancestor = node.parent;  // LINK(parent, vertex), simple LT variant.
      auto& parent = nodes_[node.parent];
      auto pending = parent.bucket_head;
      parent.bucket_head = kAbsent;
      while (pending != kAbsent) {
        Step();
        auto& candidate = nodes_[pending];
        const auto label = Eval(pending);
        candidate.idom =
            nodes_[label].semi < candidate.semi ? label : node.parent;
        pending = candidate.bucket_next;
      }
    }
    for (std::uint32_t i = 1; i < reachable_; ++i) {
      Step();
      auto& node = nodes_[order_[i]];
      if (node.idom != order_[node.semi - 1])
        node.idom = nodes_[node.idom].idom;
      tree_.nodes[order_[i]].parent = BlockId{node.idom};
    }
  }

  void IndexTree() {
    for (std::uint32_t i = reachable_; i > 1; --i) {
      Step();
      const auto vertex = order_[i - 1];
      auto& node = nodes_[vertex];
      node.child_next = nodes_[node.idom].child_head;
      nodes_[node.idom].child_head = vertex;
    }
    std::uint32_t stamp = kFirstTreeStamp;
    tree_.nodes[entry_].begin = stamp++;
    std::size_t depth = 1;
    stack_[0] = {entry_, nodes_[entry_].child_head};
    while (depth != 0) {
      Step();
      auto& frame = stack_[depth - 1];
      if (frame.next == kAbsent) {
        tree_.nodes[frame.node].end = stamp;
        --depth;
      } else {
        const auto child = frame.next;
        frame.next = nodes_[child].child_next;
        tree_.nodes[child].begin = stamp++;
        stack_[depth++] = {child, nodes_[child].child_head};
      }
    }
  }

  Adjacency graph_;
  std::uint32_t entry_;
  std::size_t budget_;
  std::optional<std::uint64_t> remaining_work_;
  DominatorTree tree_;
  std::vector<std::conditional_t<kBidirectional, DfsNode, IndexedDfsNode>> nodes_;
  std::vector<std::uint32_t> order_, path_, predecessors_;
  std::vector<DfsFrame> stack_;
  std::uint32_t reachable_ = 0;
};
}  // namespace abcd::analysis::detail

#endif
