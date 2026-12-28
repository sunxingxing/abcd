// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/native/operation.h"

namespace abcd::arm64 {
// Standard scalar operations, including a single SIMD lane with the same
// exception contract. Packed arithmetic needs a separate lane-order proof.
inline bool ScalarFloatingStep(const native::Operation& op) {
  if (op.bits != 32 && op.bits != 64) return false;
  if (op.element_bits) return op.element_bits == op.bits &&
      (op.op == native::Op::kIntegerToFloat || op.op == native::Op::kFloatToInteger);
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
  if (op.element_bits) {
    if (op.bits != width || op.source_bits != width || op.fractional_bits ||
        op.data_view != kVectorFull || op.left_view != kVectorFull ||
        op.indexed_right || op.lane_pattern != native::LanePattern::kIndependent ||
        op.unsigned_integer != bool(word & (1u << 29))) return false;
    const auto form = word & 0xdfbffc00u;
    if (op.op == kIntegerToFloat)
      return form == 0x5e21d800u && op.rounding == Rounding::kCurrent && !op.signal_inexact;
    if (!op.signal_inexact) return false;
    if (form == 0x5e21c800u) return op.rounding == Rounding::kNearestAway;
    return (word & 0xdf3fec00u) == 0x5e21a800u &&
           unsigned(op.rounding) == (((word >> 11) & 2) | ((word >> 23) & 1));
  }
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
  if (op.op == kFloatConvert)
    return (word & 0xfffffc00u) == (width == 32 ? 0x1e22c000u : 0x1e624000u) &&
           op.source_bits == width && op.bits != width && op.rounding == Rounding::kCurrent;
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
