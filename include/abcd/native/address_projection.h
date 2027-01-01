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

  // A register offset can make a frame-derived address as uncertain as
  // an external pointer. Never reinterpret a known offset or the zero
  // register as dynamic when a fixed frame projection fails.
  static bool CheckableAlias(const Operation& op, const RegisterRoles& roles,
                             std::optional<std::uint64_t> base,
                             std::optional<std::uint64_t> index, Offset stack) {
    if (!op.CheckableFieldStore()) return false;
    if (!base) return true;
    const auto origin = std::bit_cast<Offset>(*base);
    return op.memory.mode == AddressMode::kRegisterOffset && !index &&
           op.right != roles.zero && stack <= origin && origin < 0;
  }

  // For an aligned but unknown entry address, only the low offset bits
  // are known. Any mask that touches a higher bit loses the frame proof.
  static std::optional<std::uint64_t> MaskedStackOffset(
      const Operation& op, const RegisterRoles& roles, std::uint64_t offset) {
    if (!std::has_single_bit(roles.entry_stack_alignment) || op.bits != 64)
      return {};
    const auto changed = op.op == Op::kAnd ? ~op.value : op.value;
    if (changed >= roles.entry_stack_alignment) return {};
    if (op.op == Op::kAnd) return offset & op.value;
    if (op.op == Op::kOr) return offset | op.value;
    if (op.op == Op::kXor) return offset ^ op.value;
    return {};
  }

  static std::optional<AddressProjection> Project(
      const Operation& op, const RegisterRoles& roles,
      const ir::MemoryEffect& effect, Offset base,
      std::optional<std::uint64_t> index) {
    if (op.TruncatesStack() || op.memory.mode == AddressMode::kLiteral ||
        op.memory.mode == AddressMode::kRuntimeScaled || op.memory.Authenticated())
      return {};
    AddressProjection result;
    if (op.LogicalStackWrite()) {
      const auto offset = MaskedStackOffset(op, roles, std::bit_cast<std::uint64_t>(base));
      if (!offset) return {};
      result.adjusted = std::bit_cast<Offset>(*offset);
      return result;
    }
    auto delta = op.displacement;
    if ((!op.memory.Indexed() && !op.StackRegisterOffset()) ||
        IndexOffset(op, roles, index, delta))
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

  // Both local accesses and closed single-store calls first extend
  // the index, then scale it in the guest's modular address domain.
  static std::uint64_t ScaledIndex(std::uint64_t index, unsigned width, bool sign, unsigned shift) {
    const auto high = std::uint64_t{1} << (width - 1);
    auto value = index & (high | (high - 1));
    if (sign) value = (value ^ high) - high;
    return value << shift;
  }

  // Split at the highest varying bit that reaches the address. Within
  // either half the sign is fixed and scaling is monotone. This preserves
  // the gap between the halves without enumerating assignments of bits.
  template<class Accept>
  static bool CheckIndexOffsets(ir::KnownBits index, unsigned width, bool sign, unsigned shift,
                                Accept accept) {
    if ((width != 32 && width != 64) || shift > 4) return false;
    const auto live = (UINT64_MAX >> (64 - width)) & (UINT64_MAX >> shift);
    const auto varying = live & ~index.known;
    const auto split = std::bit_floor(varying);
    const auto fixed = index.value & index.known & live;
    const auto offset = [&](std::uint64_t bits) {
      return std::bit_cast<Offset>(ScaledIndex(bits, width, sign, shift));
    };
    if (!split) return accept(offset(fixed), offset(fixed), true);
    const auto last = fixed | (varying ^ split);
    return accept(offset(fixed), offset(last), false) &&
           accept(offset(fixed | split), offset(last | split), false);
  }

  // Each interval is a may-write, even if its width equals one transfer.
  template<class Accept>
  static bool CheckIndexedStore(const Operation& op, const RegisterRoles& roles,
                                Offset base, ir::KnownBits index, Accept accept) {
    if (op.op != Op::kStore || op.memory.mode != AddressMode::kRegisterOffset ||
        op.memory.pair || op.memory.register_post_index || op.destination_stack ||
        op.right >= roles.size || op.right == roles.zero ||
        op.distance > (op.memory.bits == 128 ? 4u : 3u) ||
        !(op.PlainScalarTransfer() || op.PlainVectorDataTransfer())) return false;
    const auto bytes = ir::MemoryRange::Project(base, op.TransferSequence());
    if (!bytes) return false;
    return CheckIndexOffsets(index, op.right_extension.width, op.right_extension.sign,
                             op.distance, [&](Offset low, Offset high, bool) {
      const auto range = bytes->Translated(low, high);
      return range && accept(*range);
    });
  }

  static bool IndexOffset(const Operation& op, const RegisterRoles& roles,
                          std::optional<std::uint64_t> index, Offset& delta) {
    const bool arithmetic = op.StackRegisterOffset();
    const auto width = op.right_extension.width;
    if (op.right >= roles.size ||
        op.distance > (arithmetic || op.memory.bits == 128 ? 4u : 3u) ||
        (width != 64 && width != 32 &&
         !(arithmetic && (width == 16 || width == 8))))
      return false;
    if (op.right == roles.zero) index = 0;
    if (!index) return false;
    auto value = ScaledIndex(*index, width, op.right_extension.sign, op.distance);
    if (arithmetic && op.subtract_offset) value = 0 - value;
    delta = std::bit_cast<Offset>(value);
    return true;
  }
};
}  // namespace abcd::native
