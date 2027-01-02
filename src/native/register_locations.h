// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <bit>
#include <cstdint>

#include "abcd/native/register_access.h"

namespace abcd::native::detail {
constexpr unsigned flags = 32;
// SP and the zero register share an encoding, never an SSA identity.
constexpr unsigned stack_pointer = flags + 1;
constexpr unsigned vector_start = stack_pointer + 1;
constexpr unsigned location_count = vector_start + 64;
constexpr unsigned Half(unsigned reg, unsigned half) {
  return vector_start + reg * 2 + half;
}
struct RegisterSet {
  std::uint64_t core = 0, vectors = 0;
  bool Empty() const { return !(core | vectors); }
  bool Has(unsigned id) const {
    return id < vector_start
               ? (core >> id) & 1
               : id < location_count && ((vectors >> (id - vector_start)) & 1);
  }
  void Add(unsigned id) {
    if (id < vector_start)
      core |= std::uint64_t{1} << id;
    else if (id < location_count)
      vectors |= std::uint64_t{1} << (id - vector_start);
  }
  unsigned Pop() {
    auto& bits = core ? core : vectors;
    const unsigned id = (core ? 0 : vector_start) + std::countr_zero(bits);
    bits &= bits - 1;
    return id;
  }
  void Include(RegisterSet other) {
    core |= other.core;
    vectors |= other.vectors;
  }
};

// These operations never mix the two 64-bit halves. Operand order
// matters even when physical registers alias. Immediate masks have a
// different expansion and do not read a second register.
inline unsigned VectorWordArity(const Operation& op) {
  if (op.GeneralData()) return 0;
  if (op.immediate)
    return op.op == Op::kOr || op.op == Op::kAndNot ? 1 : 0;
  switch (op.op) {
    case Op::kAnd:
    case Op::kAndNot:
    case Op::kOr:
    case Op::kOrNot:
    case Op::kXor:
    case Op::kXorRotatedRightOperand:
    case Op::kRotateXorResult:
      return 2;
    case Op::kBitSelect:
    case Op::kXorThree:
    case Op::kXorAndNot:
      return 3;
    default:
      return PreservesEqualLanes(op) ? 2 : 0;
  }
}

inline std::array<unsigned, 3> VectorWordSources(const Operation& op, unsigned half) {
  return {Half(op.left, half), Half(op.right, half), Half(op.extra, half)};
}

// One output half of ZIP/TRN alternates between two input halves.
// UZP and EXT read a monotone slice spanning at most two halves. Thus
// the first and last lanes name every half needed, even under aliasing.
struct PermutedHalf {
  const Operation& op;
  LanePermutation permutation;
  unsigned half;
  unsigned Count() const { return 64 / op.element_bits; }
  struct Lane {
    unsigned location;
    unsigned shift;
  };
  Lane At(unsigned i) const {
    const auto lanes = op.bits / op.element_bits;
    const auto source = permutation(half * Count() + i, lanes);
    const auto reg = source < lanes ? op.left : op.right;
    const auto bit = (source % lanes) * op.element_bits;
    return {Half(reg, bit / 64), bit % 64};
  }
  std::array<unsigned, 2> Sources() const {
    return {At(0).location, At(Count() - 1).location};
  }
};

inline bool TransfersBits(Op op) {
  return op == Op::kBitMove || op == Op::kInsertLane ||
         op == Op::kExtractLane || op == Op::kBroadcast;
}
inline unsigned SourceLocation(const Operation& op) {
  if (op.left_view == RegisterView::kGeneral) return op.left;
  const unsigned half = op.op == Op::kBitMove
                            ? op.left_view == RegisterView::kVectorHigh
                            : op.source_lane * op.element_bits / 64;
  return Half(op.left, half);
}
}  // namespace abcd::native::detail
