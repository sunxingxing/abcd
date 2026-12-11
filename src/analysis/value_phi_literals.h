// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_PHI_LITERALS_H_
#define ABCD_ANALYSIS_VALUE_PHI_LITERALS_H_
#include "abcd/analysis/value_simplify.h"
namespace abcd::analysis {
// Transactional edge splitting for immutable language literal phi inputs.
// Exact payloads, origins, original phi occurrences and normal flow are checked.
// O(B+E+I+U) graph work/storage plus the shared flow verifier. Advances both
// revisions only when changed. Does not move getters or internal VM values.
// SimplifyValues applies the same expansion after its identity-rewrite proof.
[[nodiscard]] std::variant<ValueSimplifyStats, ValueSimplifyError> MaterializePhiLiterals(
    ValueProgram& graph, IrRevision expected, SemanticBudget budget = {});
}
#endif
