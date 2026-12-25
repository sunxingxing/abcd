// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace abcd::arm64 {
// The caller supplies a field already masked to its encoded width.
constexpr std::int64_t SignedField(unsigned field, unsigned width) {
  const auto sign = 1u << (width - 1);
  return static_cast<std::int64_t>(field ^ sign) - sign;
}
}  // namespace abcd::arm64
