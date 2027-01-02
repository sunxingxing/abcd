// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/native/operation.h"

namespace abcd::native {
// Explicit and implicit inputs to an integer register definition. A
// read-modify-write includes the old destination. Unknown forms fail closed.
struct ScalarReads {
  std::uint32_t registers = 0;
  bool flags = false;
  std::uint32_t wide = 0;
};
std::optional<ScalarReads> DescribeScalarReads(const Operation& op,
                                               const RegisterRoles& roles);

// The integer result depends only on register operands and immediates.
// A simultaneous flag write still belongs to the original instruction.
bool ScalarIntegerResult(const Operation& op, const RegisterRoles& roles);

// A single result without a flag write.
bool PureScalarWriter(const Operation& op, const RegisterRoles& roles);

// Given registers known to be zero before the instruction, identify
// a register whose entire value equals the result. roles.zero denotes
// a proven zero, including a zero-extended narrow result.
std::optional<unsigned> ScalarIdentity(const Operation& op, const RegisterRoles& roles,
                                       std::uint32_t known_zero);

// Both register operands and the condition flags belong to the same
// pre-write snapshot. Reading just the two registers is insufficient.
bool FlagDependentScalarWriter(const Operation& op, const RegisterRoles& roles);

// The decoded mask repeats in each active lane. A 64-bit result still
// clears the upper word, even with a zero mask.
inline bool PreservesMaskedLanes(const Operation& op) {
  return op.immediate && !op.value && (op.op == Op::kOr || op.op == Op::kAndNot) &&
         op.data_view == RegisterView::kVectorFull && op.left_view == RegisterView::kVectorFull &&
         op.left < 32 && (op.bits == 64 || op.bits == 128) &&
         (op.element_bits == 16 || op.element_bits == 32) &&
         op.lane_pattern == LanePattern::kIndependent && !op.input_element_bits &&
         !op.upper_half && !op.indexed_right;
}

// A known low word suffices only when corresponding lanes stay together.
// For equal integer lanes x, both floor((2*x)/2) and floor((2*x+1)/2)
// give x, including negative signed inputs. Halving uses a widened sum.
inline bool PreservesEqualLanes(const Operation& op) {
  if (op.data_view != RegisterView::kVectorFull || op.left_view != RegisterView::kVectorFull ||
      (op.bits != 64 && op.bits != 128) || op.left >= 32 || op.right >= 32 ||
      op.lane_pattern != LanePattern::kIndependent || op.input_element_bits ||
      op.upper_half || op.indexed_right || op.immediate)
    return false;
  switch (op.op) {
    case Op::kAnd:
    case Op::kOr:
    case Op::kBitSelect:
      return op.element_bits == 8;
    case Op::kMinSigned:
    case Op::kMaxSigned:
    case Op::kMinUnsigned:
    case Op::kMaxUnsigned:
    case Op::kHalvingAdd:
    case Op::kRoundedHalvingAdd:
      return op.element_bits == 8 || op.element_bits == 16 || op.element_bits == 32;
    default:
      return false;
  }
}

// The result retains every bit when both unmodified input words are
// equal. The caller proves equality and handles any flag write separately.
inline bool PreservesEqualWords(const Operation& op) {
  if (op.bits != 64 || !op.GeneralData() || op.element_bits || op.immediate ||
      op.left_view != RegisterView::kGeneral || op.left_stack || op.right_stack ||
      op.destination_stack || op.distance || op.left_extension.width || op.right_extension.width)
    return false;
  return op.op == Op::kAnd || op.op == Op::kOr ||
         op.op == Op::kMinSigned || op.op == Op::kMaxSigned ||
         op.op == Op::kMinUnsigned || op.op == Op::kMaxUnsigned;
}

// Synthetic graphs can bypass decoding. Check the lane count before
// projecting either register dependencies or preserved word origins.
inline bool ValidFixedPermutation(const Operation& op) {
  return op.Permutation() && op.op != Op::kScalablePredicateReverse &&
         op.dst < 32 && op.left < 32 && op.right < 32 &&
         op.data_view == RegisterView::kVectorFull && op.left_view == RegisterView::kVectorFull &&
         (op.bits == 64 || op.bits == 128) && std::has_single_bit(op.element_bits) &&
         op.element_bits >= 8 && op.element_bits <= 64 && op.element_bits < op.bits &&
         (op.op != Op::kExtractBytes || (op.element_bits == 8 && op.distance < op.bits / 8));
}

struct VectorWord {
  unsigned reg, half;
};
// A partial insertion preserves the destination word only if the two
// pre-write words also have the same origin. General sources supply
// their low bits. Vector lane numbering spans both 64-bit halves.
inline bool AlignedPartialInsert(const Operation& op) {
  if (op.op != Op::kInsertLane || op.immediate || op.bits != 128 ||
      op.left >= 32 || op.dst >= 32 ||
      (op.element_bits != 8 && op.element_bits != 16 && op.element_bits != 32))
    return false;
  const auto count = 64u / op.element_bits;
  if (op.destination_lane >= 2 * count ||
      op.data_view != (op.destination_lane < count ? RegisterView::kVectorLow : RegisterView::kVectorHigh))
    return false;
  if (op.left_view == RegisterView::kGeneral)
    return op.source_bits == 32 && !op.source_lane && !(op.destination_lane % count);
  return op.left_view == RegisterView::kVectorFull && op.source_lane < 2 * count &&
         op.source_lane % count == op.destination_lane % count;
}

// Require one complete, aligned source word in original lane order.
// Merely reading one half is insufficient when lanes repeat or move.
inline std::optional<VectorWord> PermutedWord(const Operation& op, unsigned half) {
  if (!ValidFixedPermutation(op) || half >= op.bits / 64) return {};
  const auto permutation = op.Permutation();
  const auto lanes = op.bits / op.element_bits;
  const auto count = 64u / op.element_bits;
  const auto begin = half * count;
  const auto first = permutation(begin, lanes);
  if (first % count || first >= 2 * lanes) return {};
  for (unsigned i = 1; i < count; ++i)
    if (permutation(begin + i, lanes) != first + i) return {};
  return VectorWord{first < lanes ? op.left : op.right, (first % lanes) / count};
}

// Register byte offsets increase from the least significant byte, regardless
// of memory endianness. A scalar write includes the architecturally cleared
// bytes. An insert instead preserves every byte outside its lane.
struct VectorAccess {
  unsigned first, size;
  bool Touches(unsigned half) const {
    return first < (half + 1) * 8 && first + size > half * 8;
  }
};
inline VectorAccess VectorDataAccess(const Operation& op) {
  if (op.GeneralData() || op.data_view == RegisterView::kScalablePredicate ||
      op.memory.discard_result)
    return {0, 0};
  if (op.memory.layout == StructureLayout::kLane || op.op == Op::kInsertLane) {
    const unsigned bytes =
        (op.op == Op::kInsertLane ? op.element_bits : op.memory.bits) / 8;
    const unsigned lane =
        op.op == Op::kStore ? op.source_lane : op.destination_lane;
    return {lane * bytes, bytes};
  }
  if (op.data_view == RegisterView::kVectorHigh) return {8, 8};
  if (op.op == Op::kStore)
    return {0, op.memory.layout == StructureLayout::kNone
                   ? unsigned(op.memory.bits) / 8
                   : op.bits / 8};
  return {0, 16};
}
}  // namespace abcd::native
