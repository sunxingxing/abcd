// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <optional>

#include "abcd/arm64/open_vector.h"
#include "abcd/native/operation.h"

namespace abcd::arm64 {
inline bool ConversionLanes(const native::Operation& op) {
  return (op.element_bits == 16 || op.element_bits == 32 || op.element_bits == 64) &&
         (op.op == native::Op::kIntegerToFloat || op.op == native::Op::kFloatToInteger);
}

inline bool FusedFloatingStep(const native::Operation& op) {
  using enum native::Op;
  if (op.lane_pattern != native::LanePattern::kIndependent || op.input_element_bits) return false;
  const auto precision = op.element_bits ? op.element_bits : op.bits;
  return (precision == 16 || precision == 32 || precision == 64) &&
         (op.op == kFloatMultiplyAdd || op.op == kFloatMultiplySubtract ||
          (!op.element_bits && (op.op == kFloatNegatedMultiplyAdd || op.op == kFloatNegatedMultiplySubtract)));
}

inline bool ScalarFloatingStep(const native::Operation& op) {
  if (!op.element_bits && FusedFloatingStep(op)) return true;
  if (!op.element_bits && op.op == native::Op::kFloatConvert && op.bits == 16)
    return op.source_bits == 32 || op.source_bits == 64;
  if (op.element_bits || (op.bits != 32 && op.bits != 64)) return false;
  using enum native::Op;
  switch (op.op) {
    case kFloatAbs:
    case kFloatNegate:
    case kFloatRound:
    case kFloatSquareRoot:
    case kFloatSelect:
    case kFloatConditionalCompare:
    case kFloatCompare:
    case kFloatConvert:
    case kIntegerToFloat:
    case kFloatToInteger:
    case kFloatMultiply:
    case kFloatDivide:
    case kFloatAdd:
    case kFloatSubtract:
    case kFloatMax:
    case kFloatMin:
    case kFloatMaxNumber:
    case kFloatMinNumber:
    case kFloatNegatedMultiply:
      return true;
    default:
      return false;
  }
}

// The pair and reduction encodings share the operation selector, but
// only a two-element reduction supports addition.
inline constexpr std::optional<unsigned> FloatingGroupSelector(native::Op operation) {
  using enum native::Op;
  switch (operation) {
    case kFloatMaxNumber: return 0u;
    case kFloatMinNumber: return 0x800000u;
    case kFloatMax: return 0x3000u;
    case kFloatMin: return 0x803000u;
    case kFloatAdd: return 0x1000u;
    default: return {};
  }
}

// U, size[1] and the low three opcode bits select the same operation
// across the FP16 and FP32/64 three-same encoding spaces.
inline constexpr std::optional<unsigned> FloatingBinarySelector(native::Op operation, bool scalar) {
  using enum native::Op;
  switch (operation) {
    case kFloatAbsoluteDifference: return 0x20801000u;
    case kFloatMultiplyExtended: return 0x1800u;
    case kFloatReciprocalStep: return 0x3800u;
    case kFloatReciprocalSquareRootStep: return 0x803800u;
    default: break;
  }
  if (scalar) return {};
  switch (operation) {
    case kFloatMultiply: return 0x20001800u;
    case kFloatDivide: return 0x20003800u;
    case kFloatSubtract: return 0x801000u;
    default: return FloatingGroupSelector(operation);
  }
}

inline bool PackedFloatingBinary(const native::Operation& op) {
  const auto bits = op.element_bits;
  if (bits != 16 && bits != 32 && bits != 64) return false;
  if (op.lane_pattern == native::LanePattern::kPairs ||
      op.lane_pattern == native::LanePattern::kTreeReduction)
    return !op.indexed_right && op.bits > bits && FloatingGroupSelector(op.op).has_value();
  if (op.lane_pattern != native::LanePattern::kIndependent) return false;
  if (op.indexed_right)
    return op.op == native::Op::kFloatMultiply || op.op == native::Op::kFloatMultiplyExtended;
  return FloatingBinarySelector(op.op, op.bits == bits).has_value();
}

inline bool PackedPrecisionChange(const native::Operation& op) {
  return op.op == native::Op::kFloatConvert && op.element_bits &&
         op.lane_pattern == native::LanePattern::kIndependent;
}

inline bool MatchesPrecisionChange(std::uint32_t word, const native::Operation& op) {
  using enum native::RegisterView;
  if (!PackedPrecisionChange(op) || (word & 0xbfffec00u) != 0x0e616800u ||
      op.indexed_right || op.immediate || op.flags || op.rounding != native::Rounding::kCurrent ||
      op.left_view != kVectorFull || op.left != ((word >> 5) & 31) || op.dst != (word & 31))
    return false;
  const bool upper = word & (1u << 30);
  if (word & 0x1000)
    return op.bits == 128 && op.input_element_bits == 32 && op.element_bits == 64 &&
           op.upper_half == upper && op.data_view == kVectorFull;
  return op.bits == 64 && op.input_element_bits == 64 && op.element_bits == 32 &&
         !op.upper_half && op.data_view == (upper ? kVectorHigh : kVectorLow);
}

inline bool FloatingMaskStep(const native::Operation& op) {
  using enum native::Op;
  if (!op.element_bits || op.indexed_right || op.lane_pattern != native::LanePattern::kIndependent)
    return false;
  switch (op.op) {
    case kFloatEqualMask: case kFloatGreaterMask: case kFloatGreaterEqualMask:
    case kFloatLessMask: case kFloatLessEqualMask:
    case kFloatMagnitudeGreaterMask: case kFloatMagnitudeGreaterEqualMask: return true;
    default: return false;
  }
}

// Reconstruct the compare form from the lane domain and operands. The
// immediate form reads +0, never a second vector (even if Rm looks valid).
inline bool MatchesFloatingMask(std::uint32_t word, const native::Operation& op) {
  using enum native::Op;
  if (!FloatingMaskStep(op) || op.flags || op.input_element_bits ||
      op.left_view != native::RegisterView::kVectorFull ||
      op.data_view != native::RegisterView::kVectorFull ||
      op.left >= 32 || op.dst >= 32 || op.left_extension.width || op.right_extension.width)
    return false;
  const auto bits = op.element_bits;
  if (bits != 16 && bits != 32 && bits != 64) return false;
  const bool scalar = op.bits == bits;
  if (!scalar && op.bits != 64 && op.bits != 128) return false;
  unsigned expected = (scalar ? 0x5e000000u : op.bits == 128 ? 0x4e000000u : 0x0e000000u) |
                      (op.left << 5) | op.dst;
  if (op.immediate) {
    expected |= bits == 16 ? 0xf80000u : bits == 64 ? 0xe00000u : 0xa00000u;
    switch (op.op) {
      case kFloatEqualMask: return word == (expected | 0xd800u);
      case kFloatGreaterMask: return word == (expected | 0xc800u);
      case kFloatGreaterEqualMask: return word == (expected | 0x2000c800u);
      case kFloatLessEqualMask: return word == (expected | 0x2000d800u);
      case kFloatLessMask: return word == (expected | 0xe800u);
      default: return false;
    }
  }
  if (op.right >= 32) return false;
  expected |= (op.right << 16) | (bits == 16 ? 0x402400u : bits == 64 ? 0x60e400u : 0x20e400u);
  switch (op.op) {
    case kFloatEqualMask: return word == expected;
    case kFloatGreaterMask: return word == (expected | 0x20800000u);
    case kFloatGreaterEqualMask: return word == (expected | 0x20000000u);
    case kFloatMagnitudeGreaterMask: return word == (expected | 0x20800800u);
    case kFloatMagnitudeGreaterEqualMask: return word == (expected | 0x20000800u);
    default: return false;
  }
}

inline bool PackedSquareRoot(const native::Operation& op) {
  return op.op == native::Op::kFloatSquareRoot && op.element_bits &&
         op.lane_pattern == native::LanePattern::kIndependent && !op.input_element_bits;
}

inline bool MatchesPackedSquareRoot(std::uint32_t word, const native::Operation& op) {
  using enum native::RegisterView;
  const auto width = word & (1u << 30) ? 128u : 64u;
  if (!PackedSquareRoot(op) || op.bits != width || op.element_bits >= width ||
      op.flags || op.immediate || op.indexed_right || op.data_view != kVectorFull ||
      op.left_view != kVectorFull || op.dst != (word & 31) || op.left != ((word >> 5) & 31))
    return false;
  switch (word & 0xbffffc00u) {
    case 0x2ef9f800u: return op.element_bits == 16;
    case 0x2ea1f800u: return op.element_bits == 32;
    case 0x2ee1f800u: return op.element_bits == 64;
    default: return false;
  }
}

inline bool FloatingStep(const native::Operation& op) {
  return (op.element_bits ? FusedFloatingStep(op) : ScalarFloatingStep(op)) || PackedFloatingBinary(op) ||
         PackedSquareRoot(op) || ConversionLanes(op) || PackedPrecisionChange(op) || FloatingMaskStep(op);
}

// Indexed FMUL, FMULX, FMLA and FMLS share the shape and lane fields.
// Scalar writes also set Q. A 64-bit vector cannot hold two doubles.
inline bool MatchesIndexedFloatingProduct(std::uint32_t word, const native::Operation& op) {
  using enum native::Op;
  unsigned form;
  switch (op.op) {
    case kFloatMultiply: form = 0x0f009000u; break;
    case kFloatMultiplyExtended: form = 0x2f009000u; break;
    case kFloatMultiplyAdd: form = 0x0f001000u; break;
    case kFloatMultiplySubtract: form = 0x0f005000u; break;
    default: return false;
  }
  if (op.bits == op.element_bits) form |= 0x50000000u;
  else if (op.bits == 128) form |= 0x40000000u;
  else if (op.bits != 64 || op.element_bits >= 64) return false;
  if (op.element_bits == 64) form |= 0x00c00000u;
  else if (op.element_bits == 32) form |= 0x00800000u;
  else if (op.element_bits != 16) return false;
  return op.indexed_right && (word & 0xffc0f400u) == form &&
         MatchesIndexedFactor(word, op, op.element_bits);
}

// Scalar FMADD names a separate addend. FMLA reads the old destination
// and may select a factor from any lane of the full source register.
inline bool MatchesFusedFloating(std::uint32_t word, const native::Operation& op) {
  using enum native::Op;
  using enum native::RegisterView;
  if (!FusedFloatingStep(op) || op.flags || op.immediate || op.left_extension.width ||
      op.right_extension.width || op.dst != (word & 31) || op.left != ((word >> 5) & 31))
    return false;
  const auto right = (word >> 16) & 31;
  const auto size = (word >> 22) & 3;
  if (!op.element_bits) {
    const bool negate_sum = word & (1u << 21);
    const bool subtract = word & (1u << 15);
    const auto kind = negate_sum ? (subtract ? kFloatNegatedMultiplySubtract : kFloatNegatedMultiplyAdd)
                                 : (subtract ? kFloatMultiplySubtract : kFloatMultiplyAdd);
    return (word >> 24) == 0x1f && size != 2 && op.bits == (size == 3 ? 16u : size ? 64u : 32u) &&
           op.op == kind && op.left_view == kVectorLow && op.data_view == kVectorLow &&
           !op.indexed_right && op.right == right && op.extra == ((word >> 10) & 31);
  }
  if (op.left_view != kVectorFull || op.data_view != kVectorFull || op.extra != op.dst) return false;
  const bool wide = word & (1u << 30);
  const bool subtract = op.op == kFloatMultiplySubtract;
  if (!op.indexed_right) {
    if (op.bits != (wide ? 128u : 64u) || op.bits <= op.element_bits ||
        op.right != right || subtract != bool(word & (1u << 23))) return false;
    const auto form = word & 0xbf60fc00u;
    return form == (op.element_bits == 16 ? 0x0e400c00u :
                    op.element_bits == 32 ? 0x0e20cc00u : 0x0e60cc00u);
  }
  return MatchesIndexedFloatingProduct(word, op);
}

// SelectedLane snapshots the multiplier before MapLanes visits low to high.
// BuildLanes stages the whole result until the last exception check returns.
inline bool MatchesPackedFloatingBinary(std::uint32_t word, const native::Operation& op) {
  using enum native::RegisterView;
  if (!PackedFloatingBinary(op) ||
      op.immediate || op.flags || op.input_element_bits || op.left_extension.width ||
      op.right_extension.width || op.data_view != kVectorFull || op.left_view != kVectorFull ||
      op.dst != (word & 31) || op.left != ((word >> 5) & 31)) return false;
  if (op.lane_pattern == native::LanePattern::kTreeReduction) {
    // Bits describes the source, not the scalar write. Bits 20:16
    // belong to the opcode and cannot name another input.
    const bool pair = op.bits == 2u * op.element_bits;
    const bool across = (op.bits == 64 || op.bits == 128) && op.bits >= 4u * op.element_bits;
    if (op.right || (!pair && (!across || op.op == native::Op::kFloatAdd))) return false;
    const unsigned form = pair ? 0x5e30c800u : op.bits == 128 ? 0x4e30c800u : 0x0e30c800u;
    const unsigned precision = op.element_bits == 16 ? 0u :
                               op.element_bits == 32 ? 0x20000000u : 0x20400000u;
    return word == (form | precision | *FloatingGroupSelector(op.op) | (op.left << 5) | op.dst);
  }
  if (op.indexed_right) return MatchesIndexedFloatingProduct(word, op);
  if (op.right != ((word >> 16) & 31)) return false;
  const unsigned width = (word & (1u << 30)) ? 128 : 64;
  const bool scalar = op.bits == op.element_bits;
  if (!scalar && op.bits != width) return false;
  const unsigned form = scalar ? 0x5e000000u : width == 128 ? 0x4e000000u : 0x0e000000u;
  const unsigned precision = op.element_bits == 16 ? 0x400400u :
                             op.element_bits == 64 ? 0x60c400u : 0x20c400u;
  const unsigned selector = op.lane_pattern == native::LanePattern::kPairs
                                ? 0x20000000u | *FloatingGroupSelector(op.op)
                                : *FloatingBinarySelector(op.op, scalar);
  return word == (form | precision | selector |
                  (op.right << 16) | (op.left << 5) | op.dst);
}

inline bool MatchesConversionLanes(std::uint32_t word, const native::Operation& op) {
  using enum native::RegisterView;
  using native::Rounding;
  const unsigned width = op.element_bits;
  const bool scalar = word & (1u << 28), wide = word & (1u << 30);
  if (!ConversionLanes(op) || op.source_bits != width ||
      (scalar ? !wide || op.bits != width : op.bits != (wide ? 128 : 64) || op.bits <= width) ||
      op.left != ((word >> 5) & 31) || op.dst != (word & 31) || op.immediate || op.flags ||
      op.left_extension.width || op.right_extension.width || op.input_element_bits ||
      op.data_view != kVectorFull || op.left_view != kVectorFull ||
      op.indexed_right || op.lane_pattern != native::LanePattern::kIndependent ||
      op.unsigned_integer != bool(word & (1u << 29))) return false;
  const bool from_integer = op.op == native::Op::kIntegerToFloat;
  if (op.signal_inexact == from_integer || (from_integer && op.rounding != Rounding::kCurrent))
    return false;
  // The fixed-point immediate encodes both the element width and scale.
  // Its top bit must remain set even at the maximum fractional count.
  const auto form = word & 0x8ffffc00u;
  if (op.fractional_bits) {
    if (op.fractional_bits > width || (!from_integer && op.rounding != Rounding::kZero)) return false;
    const unsigned scale = 2 * width - op.fractional_bits;
    return form == ((from_integer ? 0x0f00e400u : 0x0f00fc00u) | (scale << 16));
  }
  const unsigned base = width == 16 ? 0x0e790000u : width == 64 ? 0x0e610000u : 0x0e210000u;
  if (from_integer) return form == (base | 0xd800u);
  if (op.rounding == Rounding::kNearestAway) return form == (base | 0xc800u);
  const unsigned mode = static_cast<unsigned>(op.rounding);
  return mode < 4 && form == (base | 0xa800u | ((mode & 2) << 11) | ((mode & 1) << 23));
}

// Check the physical request independently of the decoder. The operand
// order matters even for nominally commutative operations (NaN selection).
inline bool MatchesScalarFloating(std::uint32_t word, const native::Operation& op) {
  using enum native::Op;
  using enum native::RegisterView;
  using native::Rounding;
  if (!ScalarFloatingStep(op) || op.left != ((word >> 5) & 31) ||
      op.input_element_bits || op.left_extension.width || op.right_extension.width) return false;
  const unsigned width = word & (1u << 22) ? 64 : 32;
  const unsigned second = (word >> 16) & 31;
  if (op.op == kFloatConditionalCompare || op.op == kFloatSelect) {
    const auto guard = (word >> 12) & 15;
    if (guard >= 14 || op.condition != guard || op.left_view != kVectorLow ||
        op.bits != width || op.right != second || op.immediate) return false;
    if (op.op == kFloatSelect)
      return (word & 0xffa00c00u) == 0x1e200c00u && op.data_view == kVectorLow &&
             op.dst == (word & 31) && !op.flags;
    return (word & 0xffa00c00u) == 0x1e200400u && op.flags && op.dst == 31 &&
           op.fallback_flags == (word & 15) && op.signal_all_nans == bool(word & 16);
  }
  if (op.op == kFloatCompare) {
    return (word & 0xffa0fc07u) == 0x1e202000u && op.bits == width &&
           op.left_view == kVectorLow && op.flags && op.dst == 31 &&
           op.signal_all_nans == bool(word & 16) && op.immediate == bool(word & 8) &&
           op.right == second && (!op.immediate || !second);
  }
  if (op.flags || op.immediate || op.dst != (word & 31)) return false;
  if (op.op == kIntegerToFloat || op.op == kFloatToInteger) {
    const unsigned integer = word >> 31 ? 64 : 32;
    const bool fixed = !(word & (1u << 21));
    const unsigned fraction = fixed ? 64 - ((word >> 10) & 63) : 0;
    if ((word & 0x7f800000u) != 0x1e000000u || (!fixed && (word & 0xfc00)) ||
        fraction > integer || op.fractional_bits != fraction ||
        op.unsigned_integer != bool(second & 1)) return false;
    const auto kind = second & ~1u;
    if (op.op == kIntegerToFloat)
      return kind == 2 && op.left_view == kGeneral && op.data_view == kVectorLow &&
             op.bits == width && op.source_bits == integer &&
             op.rounding == Rounding::kCurrent && !op.signal_inexact;
    if (kind != 24 && (fixed || (kind != 0 && kind != 4 && kind != 8 && kind != 16)))
      return false;
    return op.left_view == kVectorLow && op.data_view == kGeneral &&
           op.bits == integer && op.source_bits == width && op.signal_inexact &&
           op.rounding == (kind == 4 ? Rounding::kNearestAway : static_cast<Rounding>(kind >> 3));
  }
  if (op.left_view != kVectorLow || op.data_view != kVectorLow) return false;
  if (op.op == kFloatConvert) {
    // FCVT independently encodes both precisions. Type 2 is reserved
    // here, including the separate BFCVT encoding.
    constexpr unsigned precision[]{32, 64, 0, 16};
    const auto from = precision[(word >> 22) & 3];
    const auto to = precision[(word >> 15) & 3];
    return (word & 0xff3e7c00u) == 0x1e224000u && from && to && from != to &&
           op.source_bits == from && op.bits == to && op.rounding == Rounding::kCurrent;
  }
  if (op.bits != width) return false;
  if (op.op == kFloatRound) {
    const auto mode = (word >> 15) & 7;
    return (word & 0xffbc7c00u) == 0x1e244000u && mode != 5 && !op.signed_range_bits &&
           op.rounding == (mode >= 6 ? Rounding::kCurrent : static_cast<Rounding>(mode)) &&
           op.signal_inexact == (mode == 6);
  }
  switch (word & 0xffbffc00u) {
    case 0x1e20c000u: return op.op == kFloatAbs;
    case 0x1e214000u: return op.op == kFloatNegate;
    case 0x1e21c000u: return op.op == kFloatSquareRoot;
  }
  constexpr native::Op binary[]{kFloatMultiply, kFloatDivide, kFloatAdd, kFloatSubtract,
                                kFloatMax, kFloatMin, kFloatMaxNumber, kFloatMinNumber,
                                kFloatNegatedMultiply};
  const auto code = (word >> 12) & 15;
  return (word & 0xffa00c00u) == 0x1e200800u && code < std::size(binary) &&
         binary[code] == op.op && op.right == second && op.bits == width;
}
}  // namespace abcd::arm64
