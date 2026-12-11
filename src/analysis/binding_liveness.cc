// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <memory_resource>
#include <new>

#include "abcd/analysis/phi_placement.h"
#include "idf_marks.h"
#include "idf_scratch.h"

namespace abcd::analysis {
LivenessWork IdfIndex::TraceLiveIn(std::span<const BlockId> definitions,
    std::span<const BlockId> upward_uses, IdfQuota& quota, detail::IdfMarks& marks,
    std::pmr::vector<BlockId>& live) const {
  using Marks = detail::IdfMarks;
  const auto charge = [&] {
    if (!quota.Take(1)) throw detail::IdfWorkLimit{};
  };
  const auto count = nodes_ ? count_ : 0;
  for (const auto id : definitions) {
    charge();
    if (id.value >= count) throw IdfError::kInvalidBlock;
    if (nodes_[id.value].preorder != 0) marks.Mark(id, Marks::kDefinition);
  }
  for (const auto id : upward_uses) {
    charge();
    if (id.value >= count) throw IdfError::kInvalidBlock;
    // An upward use needs the incoming value even in a defining block.
    if (nodes_[id.value].preorder != 0 && !(marks.Mark(id, Marks::kLive) & Marks::kLive))
      live.push_back(id);
  }
  LivenessWork work;
  for (std::size_t cursor = 0; cursor < live.size(); ++cursor) {
    charge();
    ++work.block_visits;
    const auto& node = nodes_[live[cursor].value];
    for (std::size_t i = 0; i < node.pred_count; ++i) {
      charge();
      ++work.edge_visits;
      const auto predecessor = predecessors_[node.pred_begin + i];
      const auto previous = marks.Mark(predecessor, Marks::kLive, Marks::kDefinition);
      if (!(previous & (Marks::kDefinition | Marks::kLive)))
        live.push_back(predecessor);
    }
  }
  work.marked_blocks = marks.Size();
  return work;
}

std::variant<BindingLiveness, IdfError> IdfIndex::LiveIn(
    std::span<const BlockId> definitions, std::span<const BlockId> upward_uses,
    IdfQuota& quota, IdfBudget budget) const {
  try {
    const auto consumed = quota.Consumed();
    detail::IdfScratch memory{budget.bytes};
    detail::IdfMarks marks{&memory};
    std::pmr::vector<BlockId> live{&memory};
    BindingLiveness result;
    result.work = TraceLiveIn(definitions, upward_uses, quota, marks, live);
    if (!quota.Take(live.size())) return IdfError::kWorkLimit;
    std::sort(live.begin(), live.end());
    if (live.size() > (budget.bytes - memory.Live()) / sizeof(BlockId))
      return IdfError::kResourceLimit;
    result.count_ = live.size();
    if (!live.empty()) {
      result.blocks_ = std::make_unique<BlockId[]>(live.size());
      std::copy(live.begin(), live.end(), result.blocks_.get());
    }
    result.work.peak_bytes =
        std::max(memory.Peak(), memory.Live() + result.AllocatedBytes());
    result.work.units = quota.Consumed() - consumed;
    return result;
  } catch (IdfError error) {
    return error;
  } catch (const detail::IdfWorkLimit&) {
    return IdfError::kWorkLimit;
  } catch (const std::bad_alloc&) {
    return IdfError::kResourceLimit;
  }
}
}  // namespace abcd::analysis
