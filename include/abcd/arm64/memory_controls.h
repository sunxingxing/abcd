// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "abcd/arm64/access_context.h"

namespace abcd::arm64 {

// Instruction checks precede alignment and the memory transaction. Control
// fields are effective values sampled by the provider at this instruction.
struct MemoryTrapControls {
  bool el2_enabled;
  bool route_el0_to_el2;
  bool have_el3;

  constexpr ExceptionLevel UserTrapTarget() const {
    return el2_enabled && route_el0_to_el2 ? ExceptionLevel::kEL2 : ExceptionLevel::kEL1;
  }
};

struct GuardedStoreControls {
  MemoryTrapControls traps;
  bool store_enabled;  // STREn for the current exception level.
  bool el3_allows_fine_grained_traps;
  bool trap_el1_store;
};

struct GuardedStoreAccess {
  unsigned base;
  unsigned source;
  bool unprivileged;

  constexpr unsigned Syndrome() const {
    return (2u << 20) | (base << 10) | (source << 5);
  }

  constexpr ExceptionLevel EffectiveLevel(AccessContext context) const {
    return context.ResolveDataPrivilege(unprivileged) == DataPrivilege::kPrivileged
               ? context.level : ExceptionLevel::kEL0;
  }

  constexpr std::optional<ExceptionLevel> TrapTarget(AccessContext context,
                                                      GuardedStoreControls controls) const {
    if (EffectiveLevel(context) != context.level) return std::nullopt;
    if (!controls.store_enabled) {
      if (context.level == ExceptionLevel::kEL0) return controls.traps.UserTrapTarget();
      return context.level;
    }
    if (context.level == ExceptionLevel::kEL1 && controls.traps.el2_enabled &&
        (!controls.traps.have_el3 || controls.el3_allows_fine_grained_traps) &&
        controls.trap_el1_store)
      return ExceptionLevel::kEL2;
    return std::nullopt;
  }
};

enum class BlockTransfer { kPlain, kStatus, kAccessData };

struct BlockControls {
  MemoryTrapControls traps;
  // Provider selects EnALS, EnASR or EnAS0 for the requested transfer.
  bool el1_user_enabled;
  bool el2_user_enabled;
  bool extended_controls_enabled;
  bool el2_guest_enabled;
  bool el3_access_data_enabled;
  bool undefined_priority;
  bool undefined_at_el3;
};

struct BlockTrap {
  // No target denotes architectural UNDEFINED, distinct from no trap.
  std::optional<ExceptionLevel> target;
  unsigned syndrome;
};

constexpr std::optional<BlockTrap> CheckBlockTransfer(BlockTransfer transfer,
                                                     AccessContext context,
                                                     BlockControls controls) {
  using enum ExceptionLevel;
  const bool restricted = transfer == BlockTransfer::kAccessData &&
                          context.level != kEL3 && controls.traps.have_el3 &&
                          !controls.el3_access_data_enabled;
  const unsigned syndrome = transfer == BlockTransfer::kPlain ? 2u
                            : transfer == BlockTransfer::kAccessData ? 1u : 0u;
  if (restricted && controls.undefined_priority) return BlockTrap{std::nullopt, 0};
  if (context.level == kEL0) {
    if (context.el0_in_host && !controls.el2_user_enabled)
      return BlockTrap{kEL2, syndrome};
    if (!context.el0_in_host && !controls.el1_user_enabled)
      return BlockTrap{controls.traps.UserTrapTarget(), syndrome};
  }
  if (controls.traps.el2_enabled &&
      (context.level == kEL1 || (context.level == kEL0 && !context.el0_in_host)) &&
      (!controls.extended_controls_enabled || !controls.el2_guest_enabled))
    return BlockTrap{kEL2, syndrome};
  if (!restricted) return std::nullopt;
  if (controls.undefined_at_el3) return BlockTrap{std::nullopt, 0};
  return BlockTrap{kEL3, syndrome};
}

// LS64 always preserves register order. Byte reversal is local to each
// doubleword. The caller performs exactly one access with the resulting bytes.
using BlockBytes = std::array<std::uint8_t, 64>;
using BlockRegisters = std::array<std::uint64_t, 8>;

template <bool BigEndian>
constexpr BlockBytes EncodeBlock(BlockRegisters values,
                                 std::optional<std::uint32_t> access_data = {}) {
  if (access_data) values[0] = (values[0] & 0xffffffff00000000ULL) | *access_data;
  BlockBytes bytes{};
  for (unsigned i = 0; i < bytes.size(); ++i) {
    const auto shift = 8 * (BigEndian ? 7 - i % 8 : i % 8);
    bytes[i] = static_cast<std::uint8_t>(values[i / 8] >> shift);
  }
  return bytes;
}

template <bool BigEndian>
constexpr BlockRegisters DecodeBlock(const BlockBytes& bytes) {
  BlockRegisters values{};
  for (unsigned i = 0; i < bytes.size(); ++i) {
    const auto shift = 8 * (BigEndian ? 7 - i % 8 : i % 8);
    values[i / 8] |= std::uint64_t{bytes[i]} << shift;
  }
  return values;
}

}  // namespace abcd::arm64
