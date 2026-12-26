// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

#include "abcd/artifact/frontend.h"

namespace abcd::native::detail {
// A must-fact for a reached program point. Unknown absorbs later arrivals.
class ParameterOrigin {
 public:
  constexpr ParameterOrigin() = default;
  static constexpr ParameterOrigin Entry(unsigned slot) {
    if (slot >= artifact::ScalarInterface::detailed_slots) return {};
    return ParameterOrigin(static_cast<std::uint8_t>(slot), 64);
  }
  static constexpr ParameterOrigin Zero() { return ParameterOrigin(no_slot, 64); }

  constexpr bool Known() const { return bits_ != 0; }
  constexpr bool IsZero() const { return Known() && slot_ == no_slot; }
  // Only valid for a known, nonzero origin.
  constexpr unsigned Slot() const { return slot_; }
  constexpr unsigned Bits() const { return bits_; }

  constexpr ParameterOrigin LowBits(unsigned bits) const {
    if (bits != 8 && bits != 16 && bits != 32 && bits != 64) return {};
    // Both zero and sign extension preserve an exact zero.
    if (IsZero() || bits >= bits_) return *this;
    return ParameterOrigin(slot_, static_cast<std::uint8_t>(bits));
  }

  constexpr bool Merge(ParameterOrigin other) {
    if (!Known()) return false;
    if (!other.Known() || slot_ != other.slot_) {
      *this = {};
      return true;
    }
    if (bits_ <= other.bits_) return false;
    bits_ = other.bits_;
    return true;
  }
  constexpr bool operator==(const ParameterOrigin&) const = default;

 private:
  static constexpr std::uint8_t no_slot = UINT8_MAX;
  static_assert(artifact::ScalarInterface::detailed_slots <= no_slot);
  constexpr ParameterOrigin(std::uint8_t slot, std::uint8_t bits)
      : slot_(slot), bits_(bits) {}

  std::uint8_t slot_ = no_slot;
  std::uint8_t bits_ = 0;
};
}  // namespace abcd::native::detail
