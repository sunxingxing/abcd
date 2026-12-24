// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <limits>
#include <optional>

namespace abcd::ir {
// Contiguous logical accesses in address order. These are failure points
// of the lifted operation, not cache transactions or atomicity guarantees.
struct MemoryStep {
  unsigned offset, bytes;
};
struct MemorySequence {
  unsigned count = 0;
  unsigned step_bytes = 0;

  // An opaque effect (including a call) has no known extent or step.
  constexpr unsigned Bytes() const {
    if (!count || step_bytes > std::numeric_limits<unsigned>::max() / count)
      return 0;
    return count * step_bytes;
  }
  constexpr std::optional<MemoryStep> At(unsigned ordinal) const {
    if (ordinal >= count || !Bytes()) return {};
    return MemoryStep{ordinal * step_bytes, step_bytes};
  }
};
}  // namespace abcd::ir
