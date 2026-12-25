// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>
#include <exception>

namespace abcd::arm64 {
// Masks are always low limb first. Data operands and memory results use
// address order, including for big-endian register pairs.
using DescriptorWords = std::array<std::uint64_t, 2>;

struct DescriptorControls {
  DescriptorWords mask;
  DescriptorWords soft_mask;
  bool protection;
};

struct DescriptorResult {
  DescriptorWords value;
  unsigned nzcv;
  constexpr bool RequiresWrite() const { return nzcv == 2; }
};

// Pure part of a Read-Check-Write transaction. The memory provider owns
// descriptor mode, permissions, atomicity, faults and final flag commit.
template <unsigned Bits, bool Soft, bool BigEndian>
struct DescriptorUpdate {
  static_assert(Bits == 64 || Bits == 128);

  template <class Action>
  constexpr DescriptorResult operator()(DescriptorWords old, Action action,
                                        DescriptorWords operand, DescriptorWords compare,
                                        DescriptorControls controls) const {
    constexpr unsigned count = Bits / 64;
    constexpr unsigned low = count == 2 && BigEndian ? 1 : 0;
    constexpr unsigned high = count - 1 - low;
    constexpr auto protected_bit = std::uint64_t{1} << (Bits == 64 ? 52 : 50);
    DescriptorWords next = old;
    for (unsigned i = 0; i < count; ++i) {
      switch (action) {
        case Action::CompareExchange:
          if (compare[i] != old[i]) return {old, 10};
          [[fallthrough]];
        case Action::Exchange: next[i] = operand[i]; break;
        case Action::Set: next[i] |= operand[i]; break;
        case Action::Clear: next[i] &= ~operand[i]; break;
        default: std::terminate();  // Not an RCW operation.
      }
    }

    const bool valid = old[low] & 1;
    const bool guarded = controls.protection && (old[high] & protected_bit);
    const bool changed_valid = (old[low] ^ next[low]) & 1;
    const bool changed_guard = (old[high] ^ next[high]) & protected_bit;
    const auto forbidden = [&](DescriptorWords mask, bool software) {
      // One mask bit controls the entire output-address field.
      constexpr unsigned start = Bits == 64 ? 17 : 16;
      constexpr unsigned end = Bits == 64 ? 50 : 56;
      constexpr auto field = (std::uint64_t{1} << end) - (std::uint64_t{1} << start);
      mask[0] = (mask[0] & ~field) | ((mask[0] >> start & 1) ? field : 0);
      mask[0] &= ~std::uint64_t{1};
      if constexpr (Bits == 128) {
        mask[0] &= (std::uint64_t{1} << 56) - 4;
        mask[1] &= ~(((std::uint64_t{1} << 27) - 1) |
                     (std::uint64_t{127} << 37) | (std::uint64_t{3} << 55) |
                     (std::uint64_t{3} << 61));
      }
      if (software && (Bits == 128 || controls.protection)) mask[count - 1] &= ~protected_bit;
      return ((old[low] ^ next[low]) & ~mask[0]) ||
             (count == 2 && ((old[high] ^ next[high]) & ~mask[1]));
    };
    const bool hard_fail = (controls.protection && changed_guard) ||
                           (guarded && (changed_valid || (valid && forbidden(controls.mask, false))));
    const bool soft_fail = Soft && (((valid || !guarded) && changed_valid) ||
                                    (valid && forbidden(controls.soft_mask, true)));
    const unsigned flags = (hard_fail ? 4u : 0u) | (soft_fail ? 0u : 2u);
    return {flags == 2 ? next : old, flags};
  }
};
}  // namespace abcd::arm64
