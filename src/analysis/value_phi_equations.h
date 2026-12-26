// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_PHI_EQUATIONS_H_
#define ABCD_ANALYSIS_VALUE_PHI_EQUATIONS_H_

#include "abcd/analysis/value_simplify.h"
#include "abcd/graph/phi_incoming.h"
#include "abcd/ir/value_inputs.h"
#include <span>

namespace abcd::analysis {
// One incoming occurrence of a live phi. Entry is a separate key from every
// CFG edge (including edge zero).
using PhiEquationInput = ir::PhiInput<ValueId, EdgeId, UseId>;
using PhiEquationRange = ir::PhiRow;
struct PhiEquationInputs {
  std::vector<PhiEquationInput> inputs;
  std::vector<PhiEquationRange> ranges;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
[[nodiscard]] std::variant<PhiEquationInputs, ValueSimplifyError> IndexPhiEquationInputs(
    const ValueProgram&, const graph::PhiIncoming* verified = nullptr,
    std::size_t verified_inputs = 0);
// A key preserves the actual operand kind and its exact bits. It is only
// ordered for hashing-free equation indexing, never for source arithmetic.
[[nodiscard]] std::pair<std::size_t, std::uint64_t> PhiOperandKey(
    const ValueOperand&, std::span<const ValueId> representatives);
}  // namespace abcd::analysis
#endif
