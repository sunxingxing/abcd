// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_MODULE_SLOT_SET_H_
#define ABCD_ANALYSIS_MODULE_SLOT_SET_H_

#include <limits>
#include <memory>

#include "abcd/analysis/module_load.h"

namespace abcd::analysis {
// Persistent membership only, never a value/identity snapshot. Slot width is
// the pinned ModuleSlot wire type; inserts share all unchanged trie branches.
class ModuleSlotSet {
 public:
  bool Contains(analysis::ModuleSlot slot) const;
  bool Empty() const { return !root_; }
  bool Same(const ModuleSlotSet& other) const { return root_ == other.root_; }
  ModuleSlotSet With(analysis::ModuleSlot slot) const;

 private:
  struct Node;
  static std::shared_ptr<const Node> Insert(std::shared_ptr<const Node>,
                                            std::uint16_t slot, unsigned bits);
  std::shared_ptr<const Node> root_;
};
}  // namespace abcd::analysis
#endif
