// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SRC_SPARSE_ID_SET_H_
#define ABCD_SRC_SPARSE_ID_SET_H_

#include <bitset>
#include <cstdint>
#include <map>
#include <memory_resource>

namespace abcd {
// Membership only. Callers keep traversal order in their own worklists.
// One tree entry per touched group avoids clearing a method- or file-sized
// bitmap for a small region. All 32 bits of the original ID participate.
template <class Id>
class SparseIdSet {
 public:
  explicit SparseIdSet(std::pmr::memory_resource* memory) : groups_(memory) {}

  bool Insert(Id id) {
    auto& group = groups_.try_emplace(id.value / kWidth).first->second;
    const auto bit = id.value % kWidth;
    if (group[bit]) return false;
    group[bit] = true;
    return true;
  }

  [[nodiscard]] bool Contains(Id id) const {
    const auto it = groups_.find(id.value / kWidth);
    return it != groups_.end() && it->second[id.value % kWidth];
  }

 private:
  static constexpr std::uint32_t kWidth = 256;
  std::pmr::map<std::uint32_t, std::bitset<kWidth>> groups_;
};
}  // namespace abcd
#endif
