// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SELECTION_CONSTRUCTION_H_
#define ABCD_SOURCE_SELECTION_CONSTRUCTION_H_
#include "logical_regions.h"
namespace abcd::source {
// Bind construction-arm dependencies from original control containment in one
// traversal. Ownership here orders candidate proofs; it does not publish them.
void BindConstructionPrefixes(const analysis::ValueProgram&, const ControlPlan&,
    std::span<SelectionRegion>, TreeCheckBudget&);
// A sealed selection owns both its direct branch and its same-phi descendants.
[[nodiscard]] std::vector<std::optional<analysis::ValueId>> IndexOwnedSelectionBranches(
    const EvaluationPlan&, std::span<const SelectionRegion>, TreeCheckBudget&);
}
#endif
