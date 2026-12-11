// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_SCALAR_H_
#define ABCD_ANALYSIS_SCALAR_H_

#include "abcd/abc/register_access.h"
#include "abcd/analysis/named_read.h"

namespace abcd::analysis {
struct Accumulator {};
enum class SpecialValue { kUndefined, kNull, kTrue, kFalse, kNaN, kInfinity };
struct IntegerLiteral {
  std::int32_t value;
  bool operator==(const IntegerLiteral&) const = default;
};
struct Float64Bits {
  std::uint64_t value;
  bool operator==(const Float64Bits&) const = default;
};
// CREATEEMPTYARRAY creates a fresh ordinary JS array. The encoded operand is
// an inline-cache slot, not an array length; keep it out of source semantics.
struct EmptyArray {};
using ScalarSlot = std::variant<Accumulator, abc::RegisterId>;
using ScalarValue = std::variant<Accumulator, abc::RegisterId, SpecialValue,
                                 IntegerLiteral, Float64Bits, EmptyArray>;
enum class BinaryOperator {
  kAdd,
  kSubtract,
  kMultiply,
  kDivide,
  kRemainder,
  kExponent,
  kEqual,
  kNotEqual,
  kLess,
  kLessEqual,
  kGreater,
  kGreaterEqual,
  kShiftLeft,
  kShiftRightUnsigned,
  kShiftRightSigned,
  kBitAnd,
  kBitOr,
  kBitXor,
  kStrictEqual,
  kStrictNotEqual,
  kIn,
  kInstanceOf
};
enum class UnaryOperator {
  kNegate,
  kBitNot,
  kToBoolean,
  kLogicalNot,
  kTypeOf,
  kToNumber,
  kToNumeric,
  kIncrement,
  kDecrement,
  kFalseOrZero,
  kTrueOrNonzeroNumber,
  kLegacyNegate,
  // VM unary intrinsic. Native syntax requires the private template certificate.
  kTemplateObject,
  // Ark preserves Number, String and Symbol inputs. Other language values
  // use ToPrimitive with a string hint, then retain Symbol or use ToString.
  kToPropertyKey
};
struct UnaryExpression {
  UnaryOperator op;
  ScalarValue input;
};
struct BinaryExpression {
  BinaryOperator op;
  ScalarValue left;
  ScalarValue right;
};
// Computed ordinary property access, not an own-property lookup or a pure
// expression: key coercion, proxies and getters can execute arbitrary code.
// Produces a value, not a call receiver/reference. Fusing a later call must
// preserve that call's explicit this argument, not infer it from this node.
struct PropertyRead {
  ScalarValue receiver;
  ScalarValue key;
  PropertyLookup lookup = PropertyLookup::kObject;
};
enum class CompletionEffect { kNormal, kMayThrow };
using ScalarExpression =
    std::variant<ScalarValue, UnaryExpression, BinaryExpression, PropertyRead>;
struct ScalarAssignment {
  ScalarSlot destination;
  ScalarExpression expression;
  CompletionEffect completion = CompletionEffect::kNormal;
};
enum class ScalarError {
  kUnsupportedOpcode,
  kMalformedInstruction,
  kRegisterRange
};
using ScalarResult = std::variant<ScalarAssignment, ScalarError>;

// A pre-SSA, single-instruction semantic boundary for pinned dynamic
// operations. Slots denote already evaluated values, not source expressions to
// duplicate. A throwing RHS does not publish the destination. VM
// hole/environment values require separate lowering and must never be
// substituted with JS undefined. Requires DecodeInstruction output. No
// allocation, coercion, or constant fold.
[[nodiscard]] ScalarResult LiftScalarInstruction(
    const abc::DecodedInstruction& instruction, std::uint64_t frame_size);
}  // namespace abcd::analysis
#endif
