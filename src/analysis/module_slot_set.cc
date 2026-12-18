// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/module_slot_set.h"

#include <bit>

namespace abcd::analysis {
namespace {
constexpr unsigned kPageSize = std::numeric_limits<std::uint64_t>::digits;
constexpr std::uint64_t Member(std::uint16_t slot) {
  return std::uint64_t{1} << (slot % kPageSize);
}
}
struct ModuleSlotSet::Node {
  // Only materialize branching bits. Each leaf represents 64 consecutive
  // slots; each branch keeps a representative page from its subtree.
  using Ptr = std::shared_ptr<const Node>;
  unsigned page, split;
  std::uint64_t members;
  Ptr zero, one;

  static Ptr Insert(const Ptr& old, unsigned page, std::uint64_t member) {
    if (!old) return std::make_shared<Node>(page, 0u, member, Ptr{}, Ptr{});
    const auto split = std::bit_floor(page ^ old->page);
    if (split > old->split) {
      // The first differing bit lies in the compressed prefix. Reuse the
      // whole subtree as one child of the new branch.
      auto leaf = std::make_shared<Node>(page, 0u, member, Ptr{}, Ptr{});
      const bool right = (page & split) != 0;
      return std::make_shared<Node>(page, split, 0u, right ? old : leaf, right ? leaf : old);
    }
    if (!old->split) {
      if (old->members & member) return old;
      return std::make_shared<Node>(page, 0u, old->members | member, Ptr{}, Ptr{});
    }
    const bool right = (page & old->split) != 0;
    const auto& prior = right ? old->one : old->zero;
    auto child = Insert(prior, page, member);
    if (child == prior) return old;
    auto node = std::make_shared<Node>(*old);
    (right ? node->one : node->zero) = std::move(child);
    return node;
  }
};
bool ModuleSlotSet::Contains(analysis::ModuleSlot slot) const {
  const auto page = slot.value / kPageSize;
  auto* node = root_.get();
  if (!node) return false;
  while (node->split) node = (page & node->split ? node->one : node->zero).get();
  return node->page == page && (node->members & Member(slot.value));
}
ModuleSlotSet ModuleSlotSet::With(analysis::ModuleSlot slot) const {
  ModuleSlotSet result;
  result.root_ = Node::Insert(root_, slot.value / kPageSize, Member(slot.value));
  return result;
}
}
