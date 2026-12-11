// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ARRAY_ALLOCATION_MOTION_H_
#define ABCD_SOURCE_ARRAY_ALLOCATION_MOTION_H_
#include "abcd/analysis/value_ir.h"
#include "abcd/source/source_contract.h"
namespace abcd::source {
struct ArrayAllocationMotion {
  std::size_t moved = 0, allocated_bytes = 0;
  std::uint64_t work = 0;
};
enum class ArrayMotionError : std::uint8_t { kInput, kResourceLimit, kWorkLimit };
// The source owner separately checks the literal descriptor and the resource
// failure policy before moving the buffered allocation.
[[nodiscard]] bool BufferedArrayAllocationOnly(const analysis::ValueOp&);
// Source-contract late allocation placement. Preserves every observation and
// input identity. Resource-only allocation and private own-element prefix
// writes may be delayed together; stored expression evaluation stays in place.
// Normal SSA only; repeatable allocation/use sites retain their original place.
// O((B+U) log B + E + O), bounded scratch and no per-allocation CFG walk.
std::variant<ArrayAllocationMotion, ArrayMotionError> SinkArrayAllocations(
    analysis::ValueProgram&, SourceContract, analysis::SemanticBudget = {});
}
#endif
