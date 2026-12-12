// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <memory_resource>
#include <new>

#include "abcd/analysis/phi_placement.h"
#include "idf_marks.h"

namespace abcd::analysis {
void IdfIndex::TraceLiveIn(std::span<const BlockId> definitions,
    std::span<const BlockId> upward_uses, detail::IdfMarks& marks,
    std::pmr::vector<BlockId>& live) const {
  using Marks = detail::IdfMarks;
  const auto count = nodes_ ? count_ : 0;
  for (const auto id : definitions) {
    if (id.value >= count) throw IdfError::kInvalidBlock;
    if (nodes_[id.value].preorder != 0) marks.Mark(id, Marks::kDefinition);
  }
  for (const auto id : upward_uses) {
    if (id.value >= count) throw IdfError::kInvalidBlock;
    // An upward use needs the incoming value even in a defining block.
    if (nodes_[id.value].preorder != 0 && !(marks.Mark(id, Marks::kLive) & Marks::kLive))
      live.push_back(id);
  }
  for (std::size_t cursor = 0; cursor < live.size(); ++cursor) {
    const auto& node = nodes_[live[cursor].value];
    for (std::size_t i = 0; i < node.pred_count; ++i) {
      const auto predecessor = predecessors_[node.pred_begin + i];
      const auto previous = marks.Mark(predecessor, Marks::kLive, Marks::kDefinition);
      if (!(previous & (Marks::kDefinition | Marks::kLive)))
        live.push_back(predecessor);
    }
  }
}

std::variant<BindingLiveness, IdfError> IdfIndex::LiveIn(
    std::span<const BlockId> definitions, std::span<const BlockId> upward_uses) const {
  try {
    std::pmr::memory_resource& memory = *std::pmr::new_delete_resource();
    detail::IdfMarks marks{&memory};
    std::pmr::vector<BlockId> live{&memory};
    BindingLiveness result;
    TraceLiveIn(definitions, upward_uses, marks, live);
    std::sort(live.begin(), live.end());
    result.count_ = live.size();
    if (!live.empty()) {
      result.blocks_ = std::make_unique<BlockId[]>(live.size());
      std::copy(live.begin(), live.end(), result.blocks_.get());
    }
    return result;
  } catch (IdfError error) {
    return error;
  } catch (const std::bad_alloc&) {
    return IdfError::kResourceLimit;
  }
}
}  // namespace abcd::analysis
