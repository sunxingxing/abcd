// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_MEMORY_LIMIT_H_
#define ABCD_MEMORY_LIMIT_H_

#include <cstddef>

namespace abcd {
// Decimal GB for the entire process, including every worker and mapped input.
// Legacy APIs with explicit byte bounds use this ceiling during migration.
inline constexpr std::size_t kProcessMemoryBytes = 1'500'000'000;
}
#endif
