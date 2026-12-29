// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

#include "abcd/ir/memory_range.h"

namespace abcd::native {
// Predicate memory uses one logical byte transfer at a time. The target
// binds the count to the active predicate length after its access check.
inline constexpr auto kScalablePredicateMemorySequence = ir::MemorySequence::Runtime(1);

// Runtime-scaled transfers use the operation's immediate payload for the
// target's legal byte counts. These are not an observed transfer size.
struct ScaledByteLimits {
  std::uint32_t minimum, maximum;

  // For length n and multiplier d, the transfer touches [d*n, (d+1)*n).
  // Linear endpoints reach their extrema at one of the two legal limits.
  // Preserve a conservative hull even when intermediate lengths have gaps.
  constexpr std::optional<ir::MemoryRange> Envelope(std::int64_t d) const {
    if (!minimum || minimum > maximum || d < INT32_MIN || d > INT32_MAX) return {};
    return ir::MemoryRange{d * (d < 0 ? maximum : minimum),
                           (d + 1) * (d < -1 ? minimum : maximum)};
  }
};
}  // namespace abcd::native
