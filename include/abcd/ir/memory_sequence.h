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
  bool count_is_runtime = false;
  // Each lane keeps its own address even when earlier lanes are inactive.
  bool predicated = false;

  static constexpr MemorySequence Predicated(unsigned step_bytes) {
    return {0, step_bytes, true, true};
  }
  constexpr std::optional<MemoryStep> ActiveLane(unsigned lane, unsigned lanes, bool active) const {
    if (!predicated || !active || lane >= lanes || !step_bytes ||
        lanes > std::numeric_limits<unsigned>::max() / step_bytes) return {};
    return MemoryStep{lane * step_bytes, step_bytes};
  }

  static constexpr MemorySequence Runtime(unsigned step_bytes) {
    return {0, step_bytes, true};
  }

  // Bind only to a count observed for this execution, not an estimated
  // extent from another site. The static descriptor remains unchanged.
  constexpr std::optional<MemorySequence> BindCount(unsigned observed) const {
    if (!count_is_runtime || predicated) return {};
    const MemorySequence bound{observed, step_bytes};
    if (!bound.Bytes()) return {};
    return bound;
  }

  // An opaque effect has no known step. A runtime sequence has a step
  // but no projected extent (or fault ordinal) until it is bound.
  constexpr unsigned Bytes() const {
    if (count_is_runtime || !count || step_bytes > std::numeric_limits<unsigned>::max() / count)
      return 0;
    return count * step_bytes;
  }
  constexpr std::optional<MemoryStep> At(unsigned ordinal) const {
    if (ordinal >= count || !Bytes()) return {};
    return MemoryStep{ordinal * step_bytes, step_bytes};
  }
};
}  // namespace abcd::ir
