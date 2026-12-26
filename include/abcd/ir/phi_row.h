// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace abcd::ir {
// A non-empty slice of the owner's occurrence table. Zero count means
// unsealed, never an implicit entry operand. Offsets survive table growth.
struct PhiRow {
  std::uint32_t first = 0, count = 0;

  static std::optional<PhiRow> At(std::size_t first, std::size_t count,
                                  std::size_t total) {
    if (!count || total > UINT32_MAX || first > total || count > total - first)
      return std::nullopt;
    return PhiRow{static_cast<std::uint32_t>(first),
                  static_cast<std::uint32_t>(count)};
  }

  template <class Input>
  std::span<const Input> Inputs(std::span<const Input> table) const {
    return table.subspan(first, count);
  }
};
}  // namespace abcd::ir
