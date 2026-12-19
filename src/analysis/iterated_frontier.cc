// Adapted traversal strategy from LLVM llvmorg-19.1.7
// llvm/include/llvm/Support/GenericIteratedDominanceFrontier.h.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// See docs/licenses/llvm-19.1.7.txt and docs/design/phi-placement.md.
#include "../phase_arena.h"
#include <algorithm>
#include <limits>
#include <map>
#include <memory_resource>
#include <new>
#include <tuple>

#include "abcd/analysis/phi_placement.h"
#include "idf_marks.h"

namespace abcd::analysis {
std::variant<PhiPlacement, IdfError> IdfIndex::Place(
    std::span<const BlockId> definitions, std::optional<std::span<const BlockId>> live_in) const {
  try {
    PhaseArena arena;
    std::pmr::vector<BlockId> placed{&arena};
    auto marked = PlaceInto(definitions, live_in, {}, nullptr, placed);
    if (const auto* error = std::get_if<IdfError>(&marked)) return *error;
    PhiPlacement result;
    result.marked_blocks = std::get<std::size_t>(marked);
    std::sort(placed.begin(), placed.end());
    result.count_ = placed.size();
    if (!placed.empty()) {
      result.blocks_ = std::make_unique<BlockId[]>(placed.size());
      std::copy(placed.begin(), placed.end(), result.blocks_.get());
    }
    return result;
  } catch (const std::bad_alloc&) {
    return IdfError::kResourceLimit;
  }
}

std::variant<std::size_t, IdfError> IdfIndex::PlaceInto(
    std::span<const BlockId> definitions,
    std::optional<std::span<const BlockId>> live_in,
    std::optional<std::span<const BlockId>> upward_uses,
    detail::IdfMarks* workspace, std::pmr::vector<BlockId>& placed) const {
  placed.clear();
  using Marks = detail::IdfMarks;
  try {
    PhaseArena arena;
    auto* memory = &arena;
    Marks sparse_marks{memory};
    auto& marks = workspace ? *workspace : sparse_marks;
    if (workspace) workspace->NextBinding();
    if (upward_uses) {
      std::pmr::vector<BlockId> live{memory};
      TraceLiveIn(definitions, *upward_uses, marks, live);
    }
    const bool pruned = live_in || upward_uses;
    std::pmr::map<std::uint32_t, std::uint32_t> covered{memory};
    std::pmr::vector<BlockId> roots{memory};
    const auto count = nodes_ ? count_ : 0;
    const auto shallower = [&](BlockId a, BlockId b) {
      return std::tie(nodes_[a.value].depth, nodes_[a.value].preorder) <
             std::tie(nodes_[b.value].depth, nodes_[b.value].preorder);
    };
    const auto enqueue = [&](BlockId id) {
      roots.push_back(id);
      std::push_heap(roots.begin(), roots.end(), shallower);
    };
    for (const auto id : definitions) {
      if (id.value >= count) return IdfError::kInvalidBlock;
      if (nodes_[id.value].preorder == 0) continue;
      // RegisterUses supplies each defining block once. TraceLiveIn already
      // marked these definitions for the combined SSA query.
      if (upward_uses || !(marks.Mark(id, Marks::kDefinition) & Marks::kDefinition)) enqueue(id);
    }
    if (live_in)
      for (const auto id : *live_in) {
        if (id.value >= count) return IdfError::kInvalidBlock;
        if (nodes_[id.value].preorder != 0) marks.Mark(id, Marks::kLive);
      }
    const auto report = [&](std::uint32_t begin, std::uint32_t end,
                            std::uint32_t depth) {
      if (begin == end) return;
      struct Range {
        std::size_t node;
        std::size_t begin;
        std::size_t end;
      };
      // Explicit binary-tree DFS has at most one deferred sibling per level.
      // The bound follows the address-sized leaf domain, not input recursion.
      constexpr auto kRangeFrames =
          std::numeric_limits<std::size_t>::digits + 1;
      std::array<Range, kRangeFrames> stack;
      std::size_t size = 1;
      stack[0] = {1, 0, leaves_};
      while (size != 0) {
        const auto range = stack[--size];
        if (range.end <= begin || range.begin >= end ||
            min_depth_[range.node] > depth)
          continue;
        if (range.end - range.begin != 1) {
          const auto middle = range.begin + (range.end - range.begin) / 2;
          stack[size++] = {2 * range.node + 1, middle, range.end};
          stack[size++] = {2 * range.node, range.begin, middle};
          continue;
        }
        const auto& node = nodes_[preorder_[range.begin].value];
        for (std::size_t i = 0; i < node.successor_count; ++i) {
          const auto target = node.successors[i];
          if (nodes_[target.value].depth > depth) continue;
          const auto previous = marks.Mark(target, Marks::kFrontier);
          if (previous & Marks::kFrontier) continue;
          if (pruned && !(previous & Marks::kLive)) continue;
          placed.push_back(target);
          if (!(previous & Marks::kDefinition)) enqueue(target);
        }
      }
    };
    while (!roots.empty()) {
      const auto root = roots.front();
      std::pop_heap(roots.begin(), roots.end(), shallower);
      roots.pop_back();
      const auto& node = nodes_[root.value];
      const auto begin = node.preorder - 1;
      const auto end = node.end - 1;
      auto next = covered.upper_bound(begin);
      if (next != covered.begin() && std::prev(next)->second >= end) continue;
      auto cursor = begin;
      next = covered.lower_bound(begin);
      // Dominator subtrees are laminar. Deepest-first roots let us subtract
      // already processed descendant intervals, then merge them into this
      // root's interval. Each interval is inserted/erased at most once; source
      // vertices are never rescanned under a later shallower threshold.
      while (next != covered.end() && next->first < end) {
        report(cursor, next->first, node.depth);
        cursor = next->second;
        next = covered.erase(next);
      }
      report(cursor, end, node.depth);
      covered.emplace(begin, end);
    }
    return marks.Size();
  } catch (IdfError error) {
    return error;
  } catch (const std::bad_alloc&) {
    return IdfError::kResourceLimit;
  }
}
}  // namespace abcd::analysis
