// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <bit>
#include <cstdint>
#include <optional>

#include "abcd/arm64/access_context.h"

namespace abcd::arm64 {

// Effective block sizes in bytes, supplied by the executing environment.
// GMID_EL1 controls packed tags, DCZID_EL0 controls tag-and-zero operations.
struct TagBlockControls {
  ExceptionLevel level;
  unsigned tag_bytes;
  unsigned zero_bytes;
};

enum class TagBlockAction { kLoad, kStore, kZero };

// An absent result rejects EL0 or an invalid runtime configuration. The
// provider handles SP alignment, translation and per-granule faults. Never
// precommit the destination register or roll back a completed store prefix.
template <TagBlockAction Action, class Memory>
constexpr std::optional<std::uint64_t> TransferTagBlock(
    Memory& memory, TagBlockControls controls, std::uint64_t address,
    bool stack, std::uint64_t source = 0) {
  constexpr bool zero = Action == TagBlockAction::kZero;
  const unsigned size = zero ? controls.zero_bytes : controls.tag_bytes;
  if (controls.level == ExceptionLevel::kEL0 || !std::has_single_bit(size) ||
      size < 16 || (!zero && size > 256))
    return std::nullopt;
  if (stack) memory.CheckStackAlignment(address);
  const auto base = address & ~(std::uint64_t{size} - 1);
  std::uint64_t result = 0;
  for (unsigned offset = 0; offset < size; offset += 16) {
    const auto cursor = base + offset;
    // Address bits 7:4 select the nibble, independently of data byte order.
    const auto shift = zero ? 0 : ((cursor >> 4) & 15) * 4;
    if constexpr (Action == TagBlockAction::kLoad) {
      result |= (std::uint64_t{memory.ReadTag(cursor)} & 15) << shift;
    } else {
      memory.WriteTag(cursor, static_cast<std::uint8_t>((source >> shift) & 15));
      if constexpr (zero) memory.ZeroGranule(cursor);
    }
  }
  return result;
}

}  // namespace abcd::arm64
