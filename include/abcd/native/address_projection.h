// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <bit>
#include <optional>

#include "abcd/ir/memory_range.h"
#include "abcd/native/operation.h"

namespace abcd::native {
// Distinguish the effective address from the writeback address. A missing
// post-index can invalidate the latter without obscuring the former.
struct AddressProjection {
  using Offset = ir::MemoryRange::Offset;
  std::optional<Offset> adjusted;
  std::optional<ir::MemoryRange> bytes;

  static std::optional<AddressProjection> Project(
      const Operation& op, const RegisterRoles& roles,
      const ir::MemoryEffect& effect, Offset base,
      std::optional<std::uint64_t> index) {
    if (op.memory.mode == AddressMode::kLiteral) return {};
    AddressProjection result;
    auto delta = op.displacement;
    if (!op.memory.Indexed() || IndexOffset(op, roles, index, delta))
      result.adjusted = ir::MemoryRange::Shift(base, delta);
    else if (op.memory.stack || op.memory.mode != AddressMode::kPostIndex)
      return {};
    const auto start = op.memory.mode == AddressMode::kPostIndex
                           ? std::optional{base}
                           : result.adjusted;
    if (start && effect.Accesses())
      result.bytes = ir::MemoryRange::Project(*start, effect.sequence);
    return result;
  }
  static std::optional<ir::MemoryRange> InFrame(
      const Operation& op, const RegisterRoles& roles,
      const ir::MemoryEffect& effect, std::uint64_t origin_offset,
      std::optional<std::uint64_t> index, Offset stack) {
    const auto address =
        Project(op, roles, effect, std::bit_cast<Offset>(origin_offset), index);
    if (!address || !address->bytes ||
        !ir::MemoryRange{stack, 0}.Contains(*address->bytes))
      return {};
    return address->bytes;
  }

 private:
  static bool IndexOffset(const Operation& op, const RegisterRoles& roles,
                          std::optional<std::uint64_t> index, Offset& delta) {
    delta = 0;
    if (op.right == roles.zero) return true;
    if (op.right >= roles.size || !index ||
        op.distance > (op.memory.bits == 128 ? 4u : 3u))
      return false;
    auto value = *index;
    if (op.right_extension.width == 32) {
      value &= UINT32_MAX;
      if (op.right_extension.sign && (value >> 31))
        value |= ~std::uint64_t{UINT32_MAX};
    } else if (op.right_extension.width != 64)
      return false;
    delta = std::bit_cast<Offset>(value << op.distance);
    return true;
  }
};
}  // namespace abcd::native
