// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_SEMANTIC_REGISTER_EFFECT_H_
#define ABCD_ANALYSIS_SEMANTIC_REGISTER_EFFECT_H_

#include "abcd/analysis/semantic_ir.h"

namespace abcd::analysis::detail {
// Only for an operation just lifted from this instruction, before rewriting.
std::variant<RegisterEffect, ScalarError> SemanticRegisterEffect(
    const SemanticOperation&, const abc::DecodedInstruction&, std::uint64_t);
}  // namespace abcd::analysis::detail
#endif
