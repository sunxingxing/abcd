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
