// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_CAPTURE_WRITES_H_
#define ABCD_ANALYSIS_CAPTURE_WRITES_H_

#include <algorithm>
#include <tuple>

#include "abcd/analysis/capture_effect.h"
#include "abcd/analysis/linear_lexicals.h"

namespace abcd::analysis {
inline auto LocalCellKey(LocalCell cell) {
  return std::tuple(cell.environment.value, cell.slot.value);
}

// Bind an entry-relative summary at its actual creation. The same slot
// number in two allocated environments never denotes the same cell.
template <class Charge>
bool MarkCaptureWrites(const EnvironmentIndex& index, EnvironmentRef current,
                       std::span<const CapturedSlot> writes,
                       std::span<const LocalCell> cells, std::span<std::uint8_t> affected,
                       Charge charge) {
  for (const auto& write : writes) {
    charge();
    const auto resolved = index.ResolveCapture(current, write.depth, write.slot);
    const auto* binding = std::get_if<LexicalBinding>(&resolved);
    if (!binding) return false;
    const auto* local = std::get_if<EnvironmentId>(&binding->environment);
    if (!local) continue;
    const LocalCell cell{*local, binding->slot};
    const auto found = std::lower_bound(cells.begin(), cells.end(), cell,
        [&](auto a, auto b) { charge(); return LocalCellKey(a) < LocalCellKey(b); });
    if (found != cells.end() && LocalCellKey(*found) == LocalCellKey(cell))
      affected[found - cells.begin()] = 1;
  }
  return true;
}
}  // namespace abcd::analysis
#endif
