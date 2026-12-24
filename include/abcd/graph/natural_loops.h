// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <span>
#include <stdexcept>
#include <utility>

#include "abcd/graph/dominance.h"

namespace abcd::graph {
// Contract inner natural loops in reverse dominator preorder. Borrow the
// validated predecessor rows of the projection. Only the caller decides
// which edges contribute to dominance and which ones may become latches.
// A failed contraction invalidates the entire candidate. Acyclicity after
// removing backedges or independent structural replay is still required.
template <class LoopId, class Node, class Edge, class Forest, class Source,
          class Backedge>
bool DiscoverNaturalLoops(const DominatorTree& tree,
                          std::span<const Node> order,
                          std::span<const std::uint32_t> offsets,
                          std::span<const Edge> predecessors, Forest& result,
                          Source source, Backedge backedge) {
  struct Irreducible {};
  struct Contraction {
    std::span<const Node> order_;
    std::span<const std::uint32_t> offsets_;
    std::span<const Edge> predecessors_;
    Forest& result_;
    Source& source_;
    Backedge& backedge_;
    std::vector<std::uint32_t> ranks_{};
    std::vector<Node> pending_{};
    std::vector<LoopId> sets_{}, labels_{};
    std::size_t pending_count_ = 0;
    void Check(bool condition) {
      if (!condition) throw Irreducible{};
    }
    LoopId Root(LoopId id) {
      auto root = id;
      while (sets_[root.value] != root) {
        root = sets_[root.value];
      }
      while (sets_[id.value] != id) {
        const auto next = sets_[id.value];
        sets_[id.value] = root;
        id = next;
      }
      return root;
    }
    void Attach(LoopId child, LoopId parent) {
      Check(!result_.loops[child.value].parent);
      result_.loops[child.value].parent = parent;
      auto a = Root(child);
      auto b = Root(parent);
      Check(a != b);
      // Union rank bounds depth; the label preserves the semantic outer loop
      // independently of which union-find root wins. Do not walk loop parents.
      if (ranks_[a.value] < ranks_[b.value]) std::swap(a, b);
      sets_[b.value] = a;
      if (ranks_[a.value] == ranks_[b.value]) ++ranks_[a.value];
      labels_[a.value] = parent;
    }
    void Push(Node block) {
      if (pending_count_ >= pending_.size())
        throw std::length_error("loop predecessors");
      pending_[pending_count_++] = block;
    }
    void Predecessors(Node block) {
      for (auto p = offsets_[block.value]; p < offsets_[block.value + 1]; ++p) {
        Push(source_(predecessors_[p]));
      }
    }
    void Discover(const DominatorTree& tree) {
      // Dominator reverse preorder processes nested headers before ancestors.
      // See loop-discovery.md for provenance and the compact ownership
      // invariant.
      for (std::size_t ordinal = order_.size(); ordinal != 0; --ordinal) {
        const auto header = order_[ordinal - 1];
        if (header.value >= result_.owners.size()) continue;
        std::optional<LoopId> loop;
        for (auto p = offsets_[header.value]; p < offsets_[header.value + 1];
             ++p) {
          const auto edge = predecessors_[p];
          const auto source = source_(edge);
          if (!tree.Dominates({header.value}, {source.value})) continue;
          if (!loop) {
            if (result_.loops.empty()) {
              // Acyclic methods never need contraction or a reverse walk.
              sets_.resize(result_.owners.size());
              ranks_.resize(result_.owners.size());
              labels_.resize(result_.owners.size());
              // Each arc can seed a backedge and a predecessor expansion.
              if (predecessors_.size() > pending_.max_size() / 2)
                throw std::length_error("loop predecessors");
              pending_.resize(predecessors_.size() * 2);
            }
            loop = LoopId{static_cast<std::uint32_t>(result_.loops.size())};
            const auto& dominance = tree.nodes[header.value];
            result_.loops.push_back(
                {header, {}, dominance.begin, dominance.end});
            sets_[loop->value] = *loop;
            labels_[loop->value] = *loop;
            Check(!result_.owners[header.value]);
            result_.owners[header.value] = *loop;
          }
          backedge_(edge, header, *loop);
          Push(source);
        }
        if (!loop) continue;
        while (pending_count_ != 0) {
          const auto block = pending_[--pending_count_];
          Check(tree.Dominates({header.value}, {block.value}));
          const auto owner = result_.owners[block.value];
          if (!owner) {
            result_.owners[block.value] = *loop;
            Predecessors(block);
          } else {
            const auto outer = labels_[Root(*owner).value];
            if (outer == *loop) continue;
            Attach(outer, *loop);
            Predecessors(result_.loops[outer.value].header);
          }
        }
      }
    }
  };
  try {
    Contraction{order, offsets, predecessors, result, source, backedge}
        .Discover(tree);
    return true;
  } catch (const Irreducible&) {
    return false;
  }
}

// The inverse rows may include a final virtual-exit row. Natural loops
// use only physical targets. Children are discovered before their parent.
inline std::vector<std::uint32_t> LoopContinuations(
    const DominatorTree& dominance, const DominatorTree& post,
    DominatorAdjacency incoming) {
  struct LoopId {
    std::uint32_t value;
    bool operator==(const LoopId&) const = default;
  };
  struct Loop {
    BlockId header;
    std::optional<LoopId> parent;
    std::uint32_t begin, end;
  };
  struct Forest {
    std::vector<Loop> loops;
    std::vector<std::optional<LoopId>> owners;
  } forest;
  const auto count = dominance.nodes.size();
  if (count >= UINT32_MAX || post.nodes.size() != count + 1 ||
      incoming.offsets.size() <= count ||
      incoming.offsets[count] > incoming.successors.size())
    return {};
  std::vector<BlockId> order(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto stamp = dominance.nodes[i].begin;
    if (!stamp || stamp > count ||
        incoming.offsets[i] > incoming.offsets[i + 1])
      return {};
    order[stamp - 1] = {i};
  }
  forest.owners.resize(count);
  if (!DiscoverNaturalLoops<LoopId, BlockId, BlockId>(
          dominance, order, incoming.offsets, incoming.successors, forest,
          [](BlockId source) { return source; },
          [](BlockId, BlockId, LoopId) {}))
    return {};
  std::vector<std::uint32_t> follows(count, UINT32_MAX);
  for (std::uint32_t i = 0; i < forest.loops.size(); ++i) {
    auto header = forest.loops[i].header.value;
    auto at = header;
    for (;;) {
      if (!post.nodes[at].parent) return {};
      const auto parent = post.nodes[at].parent->value;
      if (parent > count || post.nodes[parent].begin >= post.nodes[at].begin)
        return {};
      at = parent;
      if (at == count || !forest.owners[at]) break;
      const auto owner = *forest.owners[at];
      if (owner.value == i) continue;
      // A nested loop has one entry. Skip its already solved interior.
      if (forest.loops[owner.value].parent != LoopId{i}) break;
      if (follows[at] == UINT32_MAX ||
          post.nodes[follows[at]].begin >= post.nodes[at].begin)
        return {};
      at = follows[at];
      if (at == count || forest.owners[at] != LoopId{i}) break;
    }
    follows[header] = at;
  }
  // A child may leave the whole nest or resume in its immediate parent.
  // In that case postdominance alone selects the outer exit. Recover the
  // unique local continuation from the already indexed incoming rows.
  // Process children first so comparison uses the original postdominators.
  if (forest.loops.size() > 1) {
    const auto ambiguous = static_cast<std::uint32_t>(count);
    std::vector<std::uint32_t> local(forest.loops.size(), UINT32_MAX);
    for (std::uint32_t target = 0; target < count; ++target) {
      const auto parent = forest.owners[target];
      if (!parent) continue;
      for (auto p = incoming.offsets[target]; p < incoming.offsets[target + 1];
           ++p) {
        const auto from = incoming.successors[p].value;
        if (from >= count) return {};
        const auto owner = forest.owners[from];
        if (!owner || forest.loops[owner->value].parent != parent) continue;
        auto& candidate = local[owner->value];
        if (candidate == UINT32_MAX)
          candidate = target;
        else if (candidate != target)
          candidate = ambiguous;
      }
    }
    for (std::size_t i = 0; i < forest.loops.size(); ++i) {
      const auto& loop = forest.loops[i];
      if (!loop.parent || local[i] >= count) continue;
      const auto outer = forest.loops[loop.parent->value].header.value;
      const auto header = loop.header.value;
      if (follows[header] == follows[outer] && follows[outer] < count)
        follows[header] = local[i];
    }
  }
  return follows;
}
}  // namespace abcd::graph
