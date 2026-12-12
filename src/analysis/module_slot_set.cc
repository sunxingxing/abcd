// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/module_slot_set.h"

#include <limits>
#include <stdexcept>

namespace abcd::analysis {
namespace {
constexpr unsigned kSlotBits = std::numeric_limits<decltype(analysis::ModuleSlot::value)>::digits;
}
struct ModuleSlotSet::Node {
  std::shared_ptr<const Node> zero, one;
};
bool ModuleSlotSet::Contains(analysis::ModuleSlot slot) const {
  auto node = root_;
  for (unsigned bits = kSlotBits; node && bits; --bits)
    node = slot.value & (std::uint16_t{1} << (bits - 1)) ? node->one : node->zero;
  return node != nullptr;
}
std::shared_ptr<const ModuleSlotSet::Node> ModuleSlotSet::Insert(
    std::shared_ptr<const Node> old, std::uint16_t slot, unsigned bits) {
  if (!bits) return old ? old : std::make_shared<Node>();
  const bool one = slot & (std::uint16_t{1} << (bits - 1));
  const auto prior = old ? (one ? old->one : old->zero) : nullptr;
  auto child = Insert(prior, slot, bits - 1);
  if (old && prior == child) return old;
  auto node = std::make_shared<Node>();
  if (old) { node->zero = old->zero; node->one = old->one; }
  (one ? node->one : node->zero) = std::move(child);
  return node;
}
ModuleSlotSet ModuleSlotSet::With(analysis::ModuleSlot slot) const {
  ModuleSlotSet result;
  result.root_ = Insert(root_, slot.value, kSlotBits);
  return result;
}
}
