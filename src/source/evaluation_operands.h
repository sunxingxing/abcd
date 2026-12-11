// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EVALUATION_OPERANDS_H_
#define ABCD_SOURCE_EVALUATION_OPERANDS_H_

#include "member_update.h"

namespace abcd::source {
// A native update evaluates the reference base, computed key and compound RHS
// once in source order. The repeated bytecode operands of the Set are internal.
struct EvaluationOperands {
  const analysis::ValueOp& operation;
  const MemberUpdate* update;
  std::uint32_t Size() const {
    return update ? 1U + update->key.has_value() + update->rhs.has_value() : operation.use_count;
  }
  analysis::UseId operator[](std::uint32_t index) const {
    if (!update) return {operation.first_use.value + index};
    if (index == 0) return update->base;
    if (index == 1 && update->key) return *update->key;
    return *update->rhs;
  }
};
}  // namespace abcd::source
#endif
