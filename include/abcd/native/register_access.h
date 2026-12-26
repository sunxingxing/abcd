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
