// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <bit>
#include <cstdint>

namespace abcd::arm64 {
// Effective allocation-tag access and exclusion bitmap at the operation.
// The target profile alone establishes neither of these runtime facts.
struct TagControl {
  bool enabled;
  std::uint16_t excluded;
};

constexpr std::uint64_t TaggedOffset(std::uint64_t address, int displacement,
                                     unsigned increment, TagControl control) {
  constexpr auto tag_mask = std::uint64_t{15} << 56;
  const auto base = (address + static_cast<std::uint64_t>(displacement)) & ~tag_mask;
  const auto allowed = static_cast<std::uint16_t>(~control.excluded);
  if (!control.enabled || !allowed) return base;
  auto tag = static_cast<unsigned>((address >> 56) & 15);
  // Offset zero includes the original tag. Each positive step searches
  // strictly after the previous tag, even for a negative byte displacement.
  auto select = [allowed](unsigned start) {
    const auto rotated = std::rotr(allowed, static_cast<int>(start));
    return (start + static_cast<unsigned>(std::countr_zero(rotated))) & 15;
  };
  if (!increment) tag = select(tag);
  for (unsigned i = 0; i < increment; ++i) tag = select(tag + 1);
  return base | (std::uint64_t{tag} << 56);
}
}  // namespace abcd::arm64
