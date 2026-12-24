// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/graph/dominator_builder.h"

namespace abcd::graph {
// Bound to one immutable projection and its entry set. No self-referential
// spans: moving this result or extracting just its trees is safe.
struct DominanceIndex {
  DominatorTree forward, reverse;
  std::vector<std::uint32_t> offsets;
  std::vector<BlockId> predecessors;
  DominatorAdjacency Incoming() const& { return {offsets, predecessors}; }
  DominatorAdjacency Incoming() const&& = delete;
};

enum class DominanceMode { kForward, kBoth };

namespace detail {
// The synthetic entry and exit share a numeric ID in distinct views.
// Neither belongs to the other's graph, including when all entries exit.
template <DominatorRows View, class Id>
struct EntryRows {
  View original;
  std::span<const Id> entries;
  DominatorAdjacency incoming;
  std::span<const std::uint32_t> counts;
  std::size_t Size() const { return original.Size() + 1; }
  bool Valid(std::uint32_t) const {
    return true;
  }  // Validated during indexing.
  std::size_t Count(std::uint32_t node) const {
    return node == original.Size() ? entries.size() : original.Count(node);
  }
  BlockId Target(std::uint32_t node, std::size_t ordinal) const {
    return node == original.Size() ? BlockId{entries[ordinal].value}
                                   : original.Target(node, ordinal);
  }
  std::size_t PredecessorCount(std::uint32_t node) const {
    if (node == original.Size()) return 0;
    return incoming.offsets[node + 1] - incoming.offsets[node] + counts[node];
  }
  std::uint32_t PredecessorAt(std::uint32_t node, std::size_t ordinal) const {
    const auto position = incoming.offsets[node] + ordinal;
    return position < incoming.offsets[node + 1]
               ? incoming.successors[position].value
               : static_cast<std::uint32_t>(original.Size());
  }
};

template <class Scratch, class Rows>
DominatorTree SolveDominance(Rows rows, BlockId root) {
  auto result = DominatorBuilder<Rows, Scratch>(rows, root).Build();
  if (auto* error = std::get_if<DominatorError>(&result)) throw *error;
  return std::get<DominatorTree>(std::move(result));
}
}  // namespace detail

// Pass a BlockId for an existing root or a span of entry IDs for a
// synthetic root. The forward-only mode omits even the virtual exit row.
// Throws DominatorError before publishing any partial analysis.
template <class Scratch = std::pmr::monotonic_buffer_resource,
          DominatorRows View, class Entry>
DominanceIndex BuildDominanceIndex(View view, Entry entry, DominanceMode mode) {
  const auto count = view.Size();
  if (!count) throw DominatorError::kEmptyGraph;
  constexpr bool synthetic = !std::same_as<Entry, BlockId>;
  const bool both = mode == DominanceMode::kBoth;
  if (count >= kAbsent - (synthetic || both))
    throw DominatorError::kResourceLimit;
  const BlockId boundary{static_cast<std::uint32_t>(count)};
  DominanceIndex result;
  IndexDominatorPredecessors(view, both, result.offsets, result.predecessors);
  const auto incoming = result.Incoming();
  if constexpr (synthetic) {
    if (entry.empty()) throw DominatorError::kInvalidEntry;
    if (entry.size() >= kAbsent - result.offsets[count])
      throw DominatorError::kResourceLimit;
    std::vector<std::uint32_t> counts(count);
    for (auto id : entry) {
      if (id.value >= count) throw DominatorError::kInvalidEntry;
      ++counts[id.value];
    }
    const detail::EntryRows<View, typename Entry::value_type> rows{
        view, entry, incoming, counts};
    result.forward = detail::SolveDominance<Scratch>(rows, boundary);
  } else {
    result.forward = detail::SolveDominance<Scratch>(
        IndexedDominatorAdjacency<View>{view, incoming}, entry);
  }
  if (both)
    result.reverse = detail::SolveDominance<Scratch>(
        TransposedDominatorAdjacency<View>{view, incoming}, boundary);
  return result;
}
}  // namespace abcd::graph
