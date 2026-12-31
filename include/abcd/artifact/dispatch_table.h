// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <variant>

#include "abcd/artifact/frontend.h"

namespace abcd::artifact {

// Comparable only within one image. A zero alignment denotes an absolute
// address. Otherwise this is a linked coordinate conditional on an aligned
// load bias, even when that alignment is one. Neither implies valid contents.
struct LoadCoordinate {
  std::uint64_t address;
  std::uint64_t bias_alignment;

  // Address before adding any register index.
  static std::optional<LoadCoordinate> From(const Address& start, const TargetLoad& load) {
    if (!load.table_base) return {};
    return From(start, load, *load.table_base);
  }

  // The caller supplies the base proven in the same projection as the
  // operand. A normal response cannot inherit the entry prefix's proof.
  static std::optional<LoadCoordinate> From(const Address& start, const TargetLoadOperand& load,
                                            const TargetLoad::TableBase& base) {
    // Guest address addition is modular. The PC itself must be locatable.
    LoadCoordinate key{base.value + static_cast<std::uint64_t>(load.displacement), 0};
    if (base.pc_offset) {
      const auto* va = std::get_if<VirtualAddress>(&start);
      if (!va || *base.pc_offset > UINT64_MAX - va->value || base.alignment_shift >= 64)
        return {};
      key.bias_alignment = std::uint64_t{1} << base.alignment_shift;
      key.address += (va->value + *base.pc_offset) & ~(key.bias_alignment - 1);
    }
    return key;
  }
};
struct DispatchTableKey {
  std::uint64_t address;
  std::uint64_t bias_alignment;
  std::uint8_t stride;
  auto operator<=>(const DispatchTableKey&) const = default;

  static std::optional<DispatchTableKey> From(const Address& start, const TargetLoad& load) {
    if (!load.index_width || !load.scale) return {};
    const auto base = LoadCoordinate::From(start, load);
    if (!base) return {};
    return DispatchTableKey{base->address, base->bias_alignment, load.scale};
  }
};
}  // namespace abcd::artifact
