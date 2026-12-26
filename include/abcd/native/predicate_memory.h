// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/ir/memory_sequence.h"

namespace abcd::native {
// Predicate memory uses one logical byte transfer at a time. The target
// binds the count to the active predicate length after its access check.
inline constexpr auto kScalablePredicateMemorySequence = ir::MemorySequence::Runtime(1);
}  // namespace abcd::native
