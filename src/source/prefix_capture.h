// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PREFIX_CAPTURE_H_
#define ABCD_SOURCE_PREFIX_CAPTURE_H_

#include <algorithm>
#include <tuple>

#include "abcd/analysis/environment_index.h"
#include "abcd/source/source_tree.h"

namespace abcd::source {
// A borrow from the verified prefix tree at one original member creation.
// It authorizes conditional member fragments, not executable class placement.
struct PrefixCaptureBinding {
  const FunctionTree* prefix;
  abc::CodeOffset creation, store;
  analysis::CapturedSlot address;
  CapturedSymbol target;
  std::u16string_view name;
};

inline auto PrefixCaptureKey(analysis::CapturedSlot slot) {
  return std::tuple(slot.depth,slot.slot.value);
}

inline const PrefixCaptureBinding* FindPrefixCapture(
    std::span<const PrefixCaptureBinding> bindings, analysis::CapturedSlot cell) {
  const auto key = PrefixCaptureKey(cell);
  const auto found = std::ranges::lower_bound(bindings,key,{},
      [](const auto& binding) { return PrefixCaptureKey(binding.address); });
  return found != bindings.end() && PrefixCaptureKey(found->address) == key ? &*found : nullptr;
}
}  // namespace abcd::source
#endif
