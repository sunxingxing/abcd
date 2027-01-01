// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <optional>

#include "abcd/ir/integer_constraint.h"
#include "abcd/native/operation.h"

namespace abcd::native::detail {
// Normalized N,Z,C,V tuples. A set preserves correlations across Phi
// inputs (e.g. N == V can hold even when neither bit is constant).
using FlagSet = std::uint16_t;
constexpr FlagSet Tuple(unsigned flags) { return FlagSet{1} << (flags & 15); }
inline constexpr auto conditions = [] {
  std::array<FlagSet, 16> masks{};
  for (unsigned bits = 0; bits < 16; ++bits) {
    const bool n = bits & 8, z = bits & 4, c = bits & 2, v = bits & 1;
    const bool test[]{
        z,    !z,      c,       !c,     n,      !n,           v,
        !v,   c && !z, !c || z, n == v, n != v, !z && n == v, z || n != v,
        true, true};
    for (unsigned i = 0; i < 16; ++i)
      if (test[i]) masks[i] |= Tuple(bits);
  }
  return masks;
}();

constexpr FlagSet BranchFlags(unsigned condition, bool taken) {
  if (condition >= conditions.size()) return UINT16_MAX;
  const auto mask = conditions[condition];
  return taken ? mask : static_cast<FlagSet>(~mask);
}

// ANDS/BICS clear C and V. Bits in required are always set, bits
// outside possible are always clear. Retain the N/Z correlation even
// when the possible bits cannot all be varied independently.
inline FlagSet LogicalFlags(unsigned bits, std::uint64_t required,
                            std::uint64_t possible) {
  const auto sign = std::uint64_t{1} << (bits - 1);
  FlagSet flags = required ? 0 : Tuple(4);
  if (possible & sign) flags |= Tuple(8);
  if (!(required & sign) && (possible & (sign - 1))) flags |= Tuple(0);
  return flags;
}

// Eligibility only. The reader must still prove the reaching flag writer,
// operand stability and visibility. Only state expressions replay transforms.
// The scalar interval proof requires a plain, unshifted input.
inline bool HasPredicateOperands(const Operation& op, unsigned zero, bool state) {
  if (!op.flags || !op.GeneralData() || (op.bits != 32 && op.bits != 64) ||
      op.left_stack || op.right_stack || op.left_extension.width) return false;
  const bool arithmetic = op.op == Op::kAdd || op.op == Op::kSub;
  if (!arithmetic && !(state && (op.op == Op::kAnd || op.op == Op::kAndNot) && op.dst == zero))
    return false;
  const auto width = op.right_extension.width;
  if (!width && !op.distance) return true;
  return state && !op.immediate && op.distance < op.bits && (!width || (arithmetic && width <= op.bits));
}

inline bool Selects(Op op) {
  return op == Op::kSelect || op == Op::kSelectIncrement ||
         op == Op::kSelectInvert || op == Op::kSelectNegate;
}
inline bool SelectPreservesBase(const Operation& op) {
  return op.bits == 64 && (op.op == Op::kSelect || op.op == Op::kSelectIncrement);
}
inline ir::KnownBits SelectAlternative(const Operation& op, ir::KnownBits value) {
  using ir::KnownBits;
  if (op.op == Op::kSelectIncrement) value = value.Add(KnownBits::Exact(1));
  if (op.op == Op::kSelectNegate) value = KnownBits::Exact(0).Subtract(value);
  if (op.op == Op::kSelectInvert) value = value.Invert();
  return op.bits == 32 ? value.And(KnownBits::Exact(UINT32_MAX)) : value;
}
inline std::uint64_t SelectAlternative(const Operation& op, std::uint64_t value) {
  return SelectAlternative(op, ir::KnownBits::Exact(value)).value;
}
inline bool ConditionalCompare(Op op) {
  return op == Op::kCompareAdd || op == Op::kCompareSub;
}
inline bool UsesCarry(Op op) {
  return op == Op::kAddCarry || op == Op::kSubCarry;
}

inline bool UsesFlagSource(Op op) {
  return op == Op::kEvaluateFlags || op == Op::kRotateFlags;
}
inline bool UpdatesFlags(Op op) {
  return op == Op::kInvertCarry || op == Op::kRotateFlags ||
         op == Op::kEvaluateFlags || op == Op::kToExternalFlags ||
         op == Op::kFromExternalFlags;
}

// SETF preserves only C. For an unknown source the low field is
// positive, zero or negative, and the next bit can toggle V in each case.
// N and Z can never be set together.
inline FlagSet EvaluateFieldFlags(unsigned width, FlagSet prior,
                                  std::optional<std::uint64_t> value) {
  FlagSet outcomes = Tuple(0) | Tuple(1) | Tuple(4) | Tuple(5) | Tuple(8) | Tuple(9);
  if (value) {
    const bool negative = (*value >> (width - 1)) & 1;
    const bool zero = (*value & ((1u << width) - 1)) == 0;
    const bool overflow = negative != bool((*value >> width) & 1);
    outcomes = Tuple((negative ? 8 : 0) | (zero ? 4 : 0) | overflow);
  }
  FlagSet result = 0;
  if (prior & conditions[3]) result |= outcomes;
  if (prior & conditions[2]) result |= outcomes << 2;
  return result;
}

// Only the affected fields lose precision on an unknown source register.
// The small domain has one bit per possible tuple, not one per path.
inline FlagSet UpdateFlags(const Operation& op, FlagSet prior,
                           std::optional<std::uint64_t> value) {
  if (op.op == Op::kEvaluateFlags)
    return EvaluateFieldFlags(op.field.width, prior, value);
  FlagSet result = 0;
  for (unsigned pending = prior; pending; pending &= pending - 1) {
    const unsigned old = std::countr_zero(pending);
    const bool c = old & 2, z = old & 4, v = old & 1;
    switch (op.op) {
      case Op::kInvertCarry:
        result |= Tuple(old ^ 2);
        break;
      case Op::kToExternalFlags:
        result |= Tuple(((z || v) ? 4 : 0) | ((c && !v) ? 2 : 0));
        break;
      case Op::kFromExternalFlags:
        result |= Tuple((c || z ? 2 : 8) | (c && z ? 4 : 0) | (z && !c));
        break;
      case Op::kRotateFlags: {
        const unsigned mask = op.value & 15;
        const unsigned keep = old & ~mask;
        if (!value) {
          for (unsigned bits = mask;; bits = (bits - 1) & mask) {
            result |= Tuple(keep | bits);
            if (!bits) break;
          }
        } else {
          result |= Tuple(
              keep | (std::rotr(*value, static_cast<int>(op.distance)) & mask));
        }
        break;
      }
      default:
        return UINT16_MAX;
    }
  }
  return result;
}

// Unsigned addition models subtraction as a + ~b + carry. Truncate
// both operands before computing carry, including W reads of X values.
struct Sum {
  std::uint64_t result;
  FlagSet flags;
};
inline Sum AddWithFlags(unsigned width, std::uint64_t left, std::uint64_t right,
                        bool carry) {
  const auto mask = width == 32 ? std::uint64_t{UINT32_MAX} : UINT64_MAX;
  const auto sign = std::uint64_t{1} << (width - 1);
  left &= mask;
  right &= mask;
  const auto result = (left + right + carry) & mask;
  const bool out = result < left || (carry && result == left);
  const bool overflow = (~(left ^ right) & (result ^ left) & sign) != 0;
  return {result, Tuple((result & sign ? 8 : 0) | (!result ? 4 : 0) |
                        (out ? 2 : 0) | overflow)};
}
// x = y + difference modulo the word width. The result of x - y - !carry
// is fixed. Unsigned ordering can change only when x wraps, and signed
// overflow depends only on the two operand signs and the result sign.
inline FlagSet DifferenceFlags(unsigned width, std::uint64_t difference, bool carry) {
  const auto sign = std::uint64_t{1} << (width - 1);
  FlagSet result = 0;
  for (auto y : std::array<std::uint64_t, 4>{0, sign, 0 - difference, sign - difference})
    result |= AddWithFlags(width, y + difference, ~y, carry).flags;
  return result;
}
// With both operands unconstrained, opposite signs cannot overflow.
// Two nonnegative inputs can overflow only into a negative result without
// carry out. Two negative inputs can overflow only with carry out.
// A zero sum is either 0 + 0, or wraps once. Wrapping to zero with
// overflow requires min + min. Neither special case admits carry in.
constexpr FlagSet UnconstrainedSumFlags(bool carry) {
  constexpr auto nonzero = Tuple(0) | Tuple(2) | Tuple(3) |
                           Tuple(8) | Tuple(9) | Tuple(10);
  return nonzero | Tuple(6) | (carry ? 0 : Tuple(4) | Tuple(7));
}
// For x + known + carry, the input sign changes at sign, the output
// sign at zero and sign, and carry at the wrap to zero. Overflow depends
// only on the signs. Also include the successor of zero to distinguish Z.
// Interval starts modulo the operation width. Order is immaterial.
inline std::array<std::uint64_t, 5> VariableSumStarts(unsigned width, std::uint64_t known, bool carry) {
  const auto sign = std::uint64_t{1} << (width - 1);
  const auto zero = std::uint64_t{0} - known - carry;
  return {0, sign, zero, zero + 1, zero + sign};
}
inline FlagSet VariableSumFlags(unsigned width, std::uint64_t known, bool carry) {
  FlagSet result = 0;
  for (auto x : VariableSumStarts(width, known, carry))
    result |= AddWithFlags(width, x, known, carry).flags;
  return result;
}

// Within each flag interval the result increases without wrapping.
// The predecessor of each start is therefore a candidate maximum.
inline std::optional<std::uint64_t> VariableSumUpper(unsigned width, std::uint64_t known,
                                                     bool carry, FlagSet selected) {
  std::optional<std::uint64_t> upper;
  for (auto start : VariableSumStarts(width, known, carry)) {
    const auto sum = AddWithFlags(width, start - 1, known, carry);
    if ((sum.flags & selected) && (!upper || sum.result > *upper)) upper = sum.result;
  }
  return upper;
}
}  // namespace abcd::native::detail
