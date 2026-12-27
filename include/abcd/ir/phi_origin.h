// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace abcd::ir {
// A sealed projection operand refers to a physical definition or a Phi
// row in that projection. Both absent means an unknown incoming value.
struct PhiOrigin {
  std::uint32_t definition = UINT32_MAX;
  std::uint32_t join = UINT32_MAX;
};
}  // namespace abcd::ir
