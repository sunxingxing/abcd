// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>

#include "abcd/arm64/decode.h"

namespace abcd::arm64 {
// Immediate and extended ADD/SUB use SP for Rn=31 and for Rd=31
// without flags. A shifted register instruction instead names ZR.
inline bool MatchesStackArithmetic(std::uint32_t word, const native::Operation& op) {
  using native::Op;
  const bool immediate = (word & 0x1f800000u) == 0x11000000u;
  if (!immediate && (word & 0x1fe00000u) != 0x0b200000u) return false;
  const bool subtract = word & (1u << 30), flags = word & (1u << 29);
  const auto base = (word >> 5) & 31, dst = word & 31;
  const bool reads_sp = base == kRegisters.zero;
  const bool writes_sp = dst == kRegisters.zero && !flags;
  const auto kind = writes_sp ? (reads_sp ? Op::kAdjustStack : Op::kSetStack)
                    : reads_sp ? Op::kStackAddress : subtract ? Op::kSub : Op::kAdd;
  const bool negative_offset = (reads_sp || writes_sp) && subtract;
  if (op.op != kind || op.immediate != immediate || op.flags != flags ||
      op.bits != ((word >> 31) ? 64u : 32u) || op.left != base || op.dst != dst ||
      op.subtract_offset != negative_offset || op.left_extension.width ||
      op.shift != native::Shift::kLeft) return false;
  if (immediate) {
    const auto amount = ((word >> 10) & 4095) << ((word & (1u << 22)) ? 12 : 0);
    const auto displacement = reads_sp || writes_sp ? std::int64_t(amount) : 0;
    return !op.right_extension.width && !op.distance && op.value == amount &&
           op.displacement == (negative_offset ? -displacement : displacement);
  }
  const auto option = (word >> 13) & 7;
  return !op.displacement && op.right == ((word >> 16) & 31) &&
         op.distance <= 4 && op.distance == ((word >> 10) & 7) &&
         op.right_extension.width == std::min(op.bits, 8u << (option & 3)) &&
         op.right_extension.sign == bool(option & 4);
}

// The fixed-address lifter folds ADR and ADRP to constants. A matching
// destination alone does not establish either the page or the slide.
inline bool MatchesAddress(std::uint32_t word, const native::Operation& op,
                           std::uint64_t pc) {
  if ((pc & 3) || op.bits != 64 || op.dst != (word & 31) ||
      op.dst == kRegisters.zero || op.immediate) return false;
  const bool page = word >> 31;
  const auto imm = ((word >> 3) & 0x1ffffcu) | ((word >> 29) & 3);
  const auto delta = std::int64_t(imm ^ 0x100000u) - 0x100000;
  if (op.symbolic_pc)
    return op.op == native::Op::kRelativeAddress && op.distance == (page ? 12u : 0u) &&
           op.displacement == delta * (page ? 4096 : 1);
  if (op.op != native::Op::kConstant || op.distance || op.displacement) return false;
  const auto origin = page ? pc & ~std::uint64_t{4095} : pc;
  return op.value == origin + std::uint64_t(delta * (page ? 4096 : 1));
}

// Check the replicated run of ones by rotating one element and doubling
// its period. No dependency on the decoder's per-bit expansion.
inline bool MatchesLogicalMask(std::uint32_t word, const native::Operation& op) {
  using native::Op;
  constexpr Op operations[]{Op::kAnd, Op::kOr, Op::kXor, Op::kAnd};
  const auto kind = (word >> 29) & 3;
  if ((op.bits != 32 && op.bits != 64) || !op.immediate || op.distance ||
      op.left_view != native::RegisterView::kGeneral ||
      op.destination_stack != ((word & 31) == kRegisters.zero && kind != 3) ||
      op.op != operations[kind] || op.flags != (kind == 3) ||
      op.left != ((word >> 5) & 31)) return false;
  const auto last = (word >> 10) & 63;
  const auto period = std::bit_floor(((word >> 16) & 64u) | (63u - last));
  if (period < 2 || period > op.bits) return false;
  const unsigned length = last % period + 1;
  if (length == period) return false;
  const auto shift = ((word >> 16) & 63) % period;
  auto value = (std::uint64_t{1} << length) - 1;
  if (shift) {
    value = (value >> shift) | (value << (period - shift));
    if (period < 64) value &= (std::uint64_t{1} << period) - 1;
  }
  for (auto width = period; width < op.bits; width *= 2) value |= value << width;
  return op.value == value;
}

inline bool MatchesProduct(std::uint32_t word, const native::Operation& op) {
  using native::Op;
  if (op.flags || op.immediate || op.distance || op.left != ((word >> 5) & 31) ||
      op.right != ((word >> 16) & 31) || op.extra != ((word >> 10) & 31)) return false;
  const auto kind = (word >> 21) & 7;
  if (kind == 2 || kind == 6) {
    // The high half has no accumulator, subtraction or narrow variant.
    return op.bits == 64 && op.extra == kRegisters.zero && !(word & 0x8000) &&
           !op.left_extension.width && !op.right_extension.width &&
           op.op == (kind == 2 ? Op::kSignedMultiplyHigh : Op::kUnsignedMultiplyHigh);
  }
  if (op.op != ((word & 0x8000) ? Op::kMultiplySub : Op::kMultiplyAdd)) return false;
  if (!kind) return !op.left_extension.width && !op.right_extension.width;
  if (op.bits != 64 || (kind != 1 && kind != 5)) return false;
  return op.left_extension.width == 32 && op.right_extension.width == 32 &&
         op.left_extension.sign == (kind == 1) && op.right_extension.sign == (kind == 1);
}

// The same opcode reverses a W value or reverses each 32-bit lane of X.
// A missing second source is significant: bits 20:16 must be zero.
inline bool MatchesUnaryStep(std::uint32_t word, const native::Operation& op) {
  using native::Op;
  if ((word & 0x7fff0000u) != 0x5ac00000u || op.flags || op.immediate || op.distance ||
      op.left_view != native::RegisterView::kGeneral || op.left != ((word >> 5) & 31))
    return false;
  switch ((word >> 10) & 63) {
    case 0: return op.op == Op::kRbit;
    case 1: return op.op == Op::kReverse16;
    case 2: return op.op == (op.bits == 32 ? Op::kRev : Op::kReverse32);
    case 3: return op.bits == 64 && op.op == Op::kRev;
    case 4: return op.op == Op::kClz;
    case 5: return op.op == Op::kCountLeadingSign;
    default: return false;
  }
}

// CCMP/CCMN encode the fallback flags where ordinary register operations
// encode Rd. The guard reads the incoming NZCV, never a callee ABI fact.
inline bool MatchesConditionalCompare(std::uint32_t word, const native::Operation& op) {
  using native::Op;
  const auto condition = (word >> 12) & 15;
  const auto rhs = (word >> 16) & 31;
  const bool subtract = word & (1u << 30);
  if (!op.flags || op.dst != kRegisters.zero || op.distance ||
      op.left_view != native::RegisterView::kGeneral ||
      op.left_extension.width || op.right_extension.width ||
      op.left != ((word >> 5) & 31) || op.immediate != bool(word & (1u << 11)) ||
      (op.immediate ? op.value : op.right) != rhs) return false;
  // The lifter removes the fallback only when the predicate always holds.
  if (condition >= 14) return op.op == (subtract ? Op::kSub : Op::kAdd);
  return op.op == (subtract ? Op::kCompareSub : Op::kCompareAdd) &&
         op.condition == condition && op.fallback_flags == (word & 15);
}

// A folded copy can still be a W write. Only an X self-copy may disappear
// from the emitted body. Check the encoded input even for that identity.
inline bool MatchesFoldedCopy(std::uint32_t word, unsigned bits, unsigned dst, unsigned source) {
  if (bits != ((word >> 31) ? 64u : 32u) || dst != (word & 31)) return false;
  const auto left = (word >> 5) & 31, right = (word >> 16) & 31;
  constexpr auto zero = kRegisters.zero;
  const auto distance = (word >> 10) & 63;
  // EXTR #0 takes Rm alone. N must match sf even for a self-copy.
  if ((word & 0x7fa0fc00u) == 0x13800000u)
    return ((word >> 22) & 1) == (word >> 31) && source == right;
  // ADD/SUB #0 permits either immediate shift. Rn and Rd must not
  // denote SP, and a flag-setting variant is not a plain copy.
  if ((word & 0x3fbffc00u) == 0x11000000u)
    return left != zero && dst != zero && source == left;
  if ((word & 0x1f000000u) == 0x0a000000u) {
    // Shifting ZR preserves zero at any legal distance. Equal register
    // numbers alone prove idempotence only for an unshifted operand.
    if (distance >= bits) return false;
    const auto kind = (word >> 29) & 3;
    const bool inverted = word & (1u << 21);
    if (kind == 3) return false;  // ANDS/BICS publish flags.
    if (inverted) return kind == 0 && right == zero && source == left;
    if (kind != 2 && !distance && left == right) return source == left;
    return kind != 0 && ((right == zero && source == left) ||
                         (left == zero && !distance && source == right));
  }
  if ((word & 0x3f200000u) == 0x0b000000u) {
    if (distance >= bits || ((word >> 22) & 3) == 3) return false;
    return (right == zero && source == left) ||
           (!(word & (1u << 30)) && !distance && left == zero && source == right);
  }
  // Extended ADD/SUB name SP in Rn and Rd, but Rm still names ZR.
  if ((word & 0x3fe00000u) == 0x0b200000u)
    return left != zero && dst != zero && source == left && right == zero &&
           ((word >> 10) & 7) <= 4;
  if ((word & 0x7f000000u) == 0x1b000000u) {
    // A zero product leaves Ra unchanged for either accumulator sign.
    const auto kind = (word >> 21) & 7;
    return (kind == 0 || (bits == 64 && (kind == 1 || kind == 5))) &&
           (left == zero || right == zero) && source == ((word >> 10) & 31);
  }
  if (source != left) return false;
  // LSLV, LSRV, ASRV and RORV by a zero register.
  if ((word & 0x7fe0f000u) == 0x1ac02000u) return right == zero;
  if ((word & 0x3fe00800u) == 0x1a800000u) {
    // AL/NV always choose Rn. Only plain CSEL leaves Rm unchanged.
    const bool plain = !(word & ((1u << 30) | (1u << 10)));
    return ((word >> 12) & 15) >= 14 || (plain && source == ((word >> 16) & 31));
  }
  if ((word & 0x1f800000u) != 0x13000000u || ((word >> 22) & 1) != (word >> 31) ||
      ((word >> 16) & 63) != 0) return false;
  const auto kind = (word >> 29) & 3;
  const auto last = (word >> 10) & 63;
  // With zero rotation, BFM preserves all bits outside the low field.
  return kind != 3 && last < bits && (last + 1 == bits || (kind == 1 && source == dst));
}

inline bool MatchesRegisterStep(std::uint32_t word, const native::Operation& op) {
  using native::Op;
  if (op.immediate || op.distance || op.left != ((word >> 5) & 31) ||
      op.right != ((word >> 16) & 31)) return false;
  // ADC/SBC read C even without the S suffix. With S the flag update
  // survives a discarded result, including a write to WZR or XZR.
  if ((word & 0x1fe0fc00u) == 0x1a000000u)
    return op.left_view == native::RegisterView::kGeneral &&
           op.op == ((word & (1u << 30)) ? Op::kSubCarry : Op::kAddCarry) &&
           op.flags == bool(word & (1u << 29));
  if (op.flags) return false;
  if ((word & 0x3fe00800u) == 0x1a800000u) {
    constexpr Op choices[]{Op::kSelect, Op::kSelectIncrement, Op::kSelectInvert, Op::kSelectNegate};
    return op.op == choices[((word >> 29) & 2) | ((word >> 10) & 1)] &&
           op.condition < 14 && op.condition == ((word >> 12) & 15);
  }
  switch (word & 0x7fe0fc00u) {
    case 0x1ac00800: return op.op == Op::kUDiv;
    case 0x1ac00c00: return op.op == Op::kSDiv;
    case 0x1ac02000: return op.op == Op::kLsl;
    case 0x1ac02400: return op.op == Op::kLsr;
    case 0x1ac02800: return op.op == Op::kAsr;
    case 0x1ac02c00: return op.op == Op::kRor;
    default: return false;
  }
}

// EXTR consumes the high and low halves before publishing Rd. Preserve
// the encoded order even when Rd aliases a source. Only identical halves
// permit a rotation, and only two zero registers permit the folded zero.
inline bool MatchesExtract(std::uint32_t word, const native::Operation& op) {
  using native::Op;
  const auto shift = (word >> 10) & 63;
  const auto high = (word >> 5) & 31;
  const auto low = (word >> 16) & 31;
  if (op.flags || op.distance || shift >= op.bits ||
      ((word >> 22) & 1) != (word >> 31)) return false;
  if (op.op == Op::kConstant)
    return (!shift || high == kRegisters.zero) && low == kRegisters.zero &&
           !op.immediate && !op.value;
  if (op.op == Op::kUnsignedField) {
    // Check both ends of the surviving slice against the original pair.
    if (!shift || op.immediate || op.value || (high == kRegisters.zero) == (low == kRegisters.zero))
      return false;
    const auto [source, destination, width] = op.field;
    if (high == kRegisters.zero)
      return op.left == low && source == shift && !destination && width + shift == op.bits;
    return op.left == high && !source && destination + shift == op.bits && width == shift;
  }
  if (op.value != shift || op.left != high || op.right != low) return false;
  if (op.op == Op::kRor) return op.immediate && shift && high == low;
  return op.op == Op::kExtractPair && !op.immediate;
}

// Reconstruct the encoding from the normalized transfer. The opcode
// determines sign fill, preservation of the old destination, or zero fill.
inline bool MatchesFieldTransfer(std::uint32_t word, const native::Operation& op) {
  if (op.op == native::Op::kConstant) {
    // BFM from ZR also gives zero when it overwrites the entire register.
    const auto kind = (word >> 29) & 3;
    if (kind == 1)
      return !op.flags && !op.value && !op.immediate &&
             MatchesFoldedCopy(word, op.bits, op.dst, kRegisters.zero);
    return (kind == 0 || kind == 2) && ((word >> 5) & 31) == kRegisters.zero &&
           ((word >> 22) & 1) == (word >> 31) && ((word >> 16) & 63) < op.bits &&
           ((word >> 10) & 63) < op.bits && !op.flags && !op.value && !op.immediate;
  }
  unsigned opcode;
  switch (op.op) {
    case native::Op::kSignedField: opcode = 0; break;
    case native::Op::kMergeField: opcode = 1; break;
    case native::Op::kUnsignedField: opcode = 2; break;
    default: return false;
  }
  if (((word >> 29) & 3) != opcode || op.flags || op.immediate ||
      op.left != ((word >> 5) & 31) || ((word >> 22) & 1) != (word >> 31)) return false;
  const auto& field = op.field;
  if (!field.width || (field.source && field.destination) ||
      field.source + field.width > op.bits || field.destination + field.width > op.bits)
    return false;
  const auto rotate = field.destination ? op.bits - field.destination : field.source;
  return rotate == ((word >> 16) & 63) &&
         unsigned(field.source + field.width - 1) == ((word >> 10) & 63);
}
}  // namespace abcd::arm64
