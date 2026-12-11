// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_REGISTER_VALUE_RULE_H_
#define ABCD_ANALYSIS_REGISTER_VALUE_RULE_H_

#include "abcd/analysis/register_effect.h"
#include "abcd/analysis/register_value_flow.h"
#include "abcd/analysis/arithmetic_semantics.h"
#include "abcd/analysis/call_result.h"
#include "abcd/analysis/frame_receiver.h"
#include "abcd/analysis/iterator.h"
#include "abcd/analysis/value_kinds.h"

namespace abcd::analysis {
struct SemanticInstruction;
}
namespace abcd::analysis::detail {
inline constexpr std::size_t kScalarInputs = 2;
enum class ValueRuleKind {
  kFixed,
  kJoin,
  kLanguageOperation,
  kEquality,
  kAdd,
  kSubtract,
  kNumericUpdate,
  kNegate,
  kLegacyNegate,
  kToNumeric,
  kToNumber,
  kToPropertyKey,
  kNonNaNMultiply,
  kNonNaNDivide,
  kIntegralExponent,
  kBitwise,
  kUnsignedShift,
  kArrayCursor,
  kBitNot
};
struct ValueRule {
  ValueRuleKind kind = ValueRuleKind::kFixed;
  // Fixed definitions seed the solver. For kLanguageOperation/kEquality,
  // this is a conditional normal result; input obligations still run first.
  ValueKinds seed;
  ArithmeticSemantics arithmetic = ArithmeticSemantics::kPinnedRuntime;
  // Some operations return a union of one selected read and an intrinsic value.
  std::optional<std::uint8_t> input;
};
// JSIterator::GetAsyncIterator returns an object on normal completion. The
// current domain can prove Defined Language, not object identity. Preserve
// the weaker legacy RuntimeGetIterator result on the synchronous path.
constexpr ValueRule IteratorAcquisitionRule(IteratorMode mode, CallResultValues calls) {
  return {ValueRuleKind::kFixed, mode == IteratorMode::kAsync ? ValueKinds::Defined() :
      calls == CallResultValues::kLanguage ? ValueKinds::Language() : ValueKinds::Unknown()};
}
// Pinned JSTaggedValue::ToNumber maps Boolean/null to tagged 0/1. A
// coercion fact never reclassifies the original value as Number or authorizes
// dropping its conversion. Arbitrary Language/String/Object/BigInt stay unknown.
constexpr ValueKinds ArithmeticNumber(ValueKinds input) {
  if (input.IsZeroOrOnePrimitive())
    return ValueKinds::FiniteNumber().WithIntegralNumber().WithoutInt32MinTag();
  return input.IsNumber() ? input : ValueKinds::Unknown();
}
// Pinned Add2/Sub2 use IEEE arithmetic after Number conversion. With two
// non-NaN Numbers and at least one finite operand, no infinity cancellation
// can produce NaN. Overflow is allowed; arbitrary NaN payloads remain refused.
constexpr ValueKinds AdditiveNumbers(ValueKinds left, ValueKinds right) {
  left = ArithmeticNumber(left); right = ArithmeticNumber(right);
  return left.IsNonNaNNumber() && right.IsNonNaNNumber() &&
      (left.IsFiniteNumber() || right.IsFiniteNumber()) ? ValueKinds::NonNaNNumber() : ValueKinds::Unknown();
}
// Pinned interpreter SUB2 negates its int32 RHS before its overflow check.
// INT32_MIN makes that C++ path undefined. Do not certify native subtraction
// without evidence that the RHS cannot carry that tag; a double is distinct.
constexpr ValueKinds SubtractNumbers(ValueKinds left, ValueKinds right) {
  right = ArithmeticNumber(right);
  return right.ExcludesInt32MinTag() ? AdditiveNumbers(left, right) : ValueKinds::Unknown();
}
constexpr ValueKinds AddValues(ValueKinds left, ValueKinds right) {
  if (!left.IsLanguage() || !right.IsLanguage()) return ValueKinds::Unknown();
  return left.IsString() || right.IsString() ? ValueKinds::String() : AdditiveNumbers(left, right);
}
// ToNumber normal completion excludes BigInt, but may retain a NaN payload.
// ToNumeric preserves BigInt, so its general bound remains Defined Language.
constexpr ValueKinds ConvertedNumber(ValueKinds input) {
  if (!input.IsLanguage()) return ValueKinds::Unknown();
  return input.IsZeroOrOnePrimitive() ? ArithmeticNumber(input) : input.IsNumber() ? input : ValueKinds::Number();
}
constexpr ValueKinds ConvertedNumericValue(ValueKinds input) {
  if (!input.IsLanguage()) return ValueKinds::Unknown();
  return input.IsZeroOrOnePrimitive() ? ArithmeticNumber(input) : input.IsNumber() ? input : ValueKinds::Defined();
}
// Modern NEG handles the tagged minimum via double overflow; the legacy
// integer path needs its exclusion. Both produce a non-minimum representation
// when proved, and unary sign change retains finite/nonzero information.
constexpr ValueKinds NegatedNumber(ValueKinds input) {
  if (input.IsZeroOrOnePrimitive()) input = ArithmeticNumber(input);
  if (!input.IsNonNaNNumber()) return ValueKinds::Unknown();
  const auto result = (input.IsFiniteNonzeroNumber() ? ValueKinds::FiniteNonzeroNumber() :
      input.IsFiniteNumber() ? ValueKinds::FiniteNumber() : ValueKinds::NonNaNNumber()).WithoutInt32MinTag();
  return input.IsIntegralNumber() ? result.WithIntegralNumber() : result;
}
constexpr ValueKinds LegacyNegatedNumber(ValueKinds input) {
  if (input.IsZeroOrOnePrimitive()) input = ArithmeticNumber(input);
  return input.ExcludesInt32MinTag() ? NegatedNumber(input) : ValueKinds::Unknown();
}
// Pinned modern/deprecated INC/DEC guard int32 overflow and otherwise add or
// subtract one as binary64. Finite inputs stay finite: near the largest finite
// magnitude, one is below half an ULP. Integer inputs remain integral, but zero
// and tagged INT32_MIN can be produced, so neither exclusion is inherited.
constexpr ValueKinds UpdatedNumber(ValueKinds input) {
  if (input.IsZeroOrOnePrimitive()) input = ArithmeticNumber(input);
  if (!input.IsNonNaNNumber()) return ValueKinds::Unknown();
  const auto result = input.IsFiniteNumber() ? ValueKinds::FiniteNumber() : ValueKinds::NonNaNNumber();
  return input.IsIntegralNumber() ? result.WithIntegralNumber() : result;
}
// IEEE Number multiplication cannot create NaN without a NaN input or a
// zero/infinity pair. Two finite inputs exclude that pair even when both may
// be zero (e.g. two int32 coercions). Pinned FastRuntimeStub::FastMul performs
// double multiplication. Overflow and underflow lose finite/nonzero facts.
constexpr ValueKinds MultiplyNumbers(ValueKinds left, ValueKinds right) {
  if (left.IsZeroOrOnePrimitive()) left = ArithmeticNumber(left);
  if (right.IsZeroOrOnePrimitive()) right = ArithmeticNumber(right);
  return left.IsNonNaNNumber() && right.IsNonNaNNumber() &&
                 ((left.IsFiniteNumber() && right.IsFiniteNumber()) ||
                  left.IsFiniteNonzeroNumber() || right.IsFiniteNonzeroNumber())
             ? ValueKinds::NonNaNNumber() : ValueKinds::Unknown();
}
// Pinned FastDiv handles a zero divisor before IEEE division. With no NaN
// input and at least one finite/nonzero input, neither infinity/infinity nor
// zero/zero reaches raw division. Overflow, underflow and signed zero remain
// non-NaN Numbers. This proves the normal result only, never erases effects.
constexpr ValueKinds DivideNumbers(ValueKinds left, ValueKinds right) {
  if (left.IsZeroOrOnePrimitive()) left = ArithmeticNumber(left);
  if (right.IsZeroOrOnePrimitive()) right = ArithmeticNumber(right);
  return left.IsNonNaNNumber() && right.IsNonNaNNumber() &&
                 (left.IsFiniteNonzeroNumber() || right.IsFiniteNonzeroNumber())
             ? ValueKinds::NonNaNNumber() : ValueKinds::Unknown();
}
// Pinned RuntimeShl2/Ashr2/And2/Or2/Xor2 convert left then right with ToNumeric.
// Mixed Number/BigInt is abrupt. One proved Number therefore makes every normal
// result int32; otherwise normal results are Number or BigInt, never undefined.
constexpr ValueKinds BitwiseValues(ValueKinds left, ValueKinds right) {
  if (left.IsZeroOrOnePrimitive()) left = ArithmeticNumber(left);
  if (right.IsZeroOrOnePrimitive()) right = ArithmeticNumber(right);
  if (!left.IsLanguage() || !right.IsLanguage()) return ValueKinds::Unknown();
  return left.IsNumber() || right.IsNumber()
      ? ValueKinds::FiniteNumber().WithIntegralNumber() : ValueKinds::Defined();
}
// Bitwise NOT also preserves BigInt; a proved Number takes ToInt32 and yields
// an integer Number. INT32_MIN remains possible, so no tag exclusion is added.
constexpr ValueKinds BitNotValue(ValueKinds input) {
  if (input.IsZeroOrOnePrimitive()) input = ArithmeticNumber(input);
  if (!input.IsLanguage()) return ValueKinds::Unknown();
  return input.IsNumber() ? ValueKinds::FiniteNumber().WithIntegralNumber() : ValueKinds::Defined();
}
// RuntimeShr2 rejects BigInt unsigned shift. uint32 normal results cannot carry
// the negative tagged INT32_MIN representation; this is not true of other shifts.
constexpr ValueKinds UnsignedShiftValues(ValueKinds left, ValueKinds right) {
  return left.IsLanguage() && right.IsLanguage()
      ? ValueKinds::FiniteNumber().WithIntegralNumber().WithoutInt32MinTag() : ValueKinds::Unknown();
}
// Pinned EXP delegates Number arithmetic to pow after its NaN/infinity guards.
// A non-NaN base with a finite integer exponent cannot enter a NaN domain:
// negative bases, signed zero, overflow/underflow and infinities stay Numbers.
// Fractional exponents and arbitrary NaN payloads require separate evidence.
constexpr ValueKinds ExponentNumbers(ValueKinds base, ValueKinds exponent) {
  base = ArithmeticNumber(base); exponent = ArithmeticNumber(exponent);
  return base.IsNonNaNNumber() && exponent.IsIntegralNumber()
      ? ValueKinds::NonNaNNumber() : ValueKinds::Unknown();
}
// ECMAScript 6.1.6 numeric types: every normal binary result is Number,
// BigInt, or (ADD) String. Preserve existing sound refinements; only replace
// the pinned UB/payload proof gap under an explicit language premise. Input
// obligations, conversions, effects and exceptional completion are unchanged.
constexpr ValueKinds SourceBinaryValue(ValueRuleKind kind, ValueKinds left,
                                       ValueKinds right, ValueKinds pinned) {
  if (!left.IsLanguage() || !right.IsLanguage()) return ValueKinds::Unknown();
  if (pinned.IsLanguage()) return pinned;
  if (kind == ValueRuleKind::kSubtract) {
    const auto additive = AdditiveNumbers(left, right);
    if (additive.IsLanguage()) return additive;
  }
  left = ArithmeticNumber(left); right = ArithmeticNumber(right);
  return left.IsNumber() && right.IsNumber() ? ValueKinds::Number() : ValueKinds::Defined();
}
// Under the explicit numeric-language premise, NEG and INC/DEC have a
// Number/BigInt normal result. Reuse pinned refinements when available; never
// seed a missing operand or classify private markers as language values.
constexpr ValueKinds SourceUnaryValue(ValueKinds input, ValueKinds pinned) {
  if (!input.IsLanguage()) return ValueKinds::Unknown();
  if (pinned.IsLanguage()) return pinned;
  return ArithmeticNumber(input).IsNumber() ? ValueKinds::Number() : ValueKinds::Defined();
}
// Shared literal classification, including the pinned private-tag boundary.
[[nodiscard]] ValueKinds FloatNumberKinds(Float64Bits number);
// Classifies a definite normal-path register definition. Join is one copy;
// language operations have at most two scalar operands. Property/call/lexical
// results stay unknown absent heap/callee/cell evidence, not optimistic JS
// types.
std::variant<ValueRule, ScalarError> DescribeRegisterValue(
    const abc::DecodedInstruction& instruction, std::uint64_t frame_size,
    ArithmeticSemantics arithmetic = ArithmeticSemantics::kPinnedRuntime);
ValueRule DescribeScalarValue(const ScalarAssignment& assignment,
    ArithmeticSemantics arithmetic = ArithmeticSemantics::kPinnedRuntime);
std::variant<ValueRule, ScalarError> DescribeRegisterValue(
    const SemanticInstruction& instruction,
    CallResultValues calls = CallResultValues::kUnknown,
    FrameReceiver receiver = FrameReceiver::kUnknown,
    ArithmeticSemantics arithmetic = ArithmeticSemantics::kPinnedRuntime,
    GlobalReadValues globals = GlobalReadValues::kUnknown);
}  // namespace abcd::analysis::detail
#endif  // ABCD_ANALYSIS_REGISTER_VALUE_RULE_H_
