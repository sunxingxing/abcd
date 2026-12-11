// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASED_CAPTURE_CELLS_H_
#define ABCD_SOURCE_PHASED_CAPTURE_CELLS_H_

#include "capture_cells.h"
#include "phased_capture_input.h"

namespace abcd::source {
// Fresh unchanged parent/child products, same original-input obligations as
// BindPhasedFunctionInputs. Reuses normal capture targets and their independent
// occurrence verifier; this does not close child ASTs or transitive writes.
[[nodiscard]] std::variant<CaptureCells, CaptureCellFailure> BindPhasedCaptureCells(
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const PhasedBody& parent, const abc::MethodBody& body,
    const analysis::ExceptionLocals& locals, const PhasedCreationSite& creation,
    CaptureChild child, const FunctionContext& owner, analysis::SemanticBudget budget = {},
    const CellPlan* parent_cells = nullptr);
[[nodiscard]] std::variant<std::uint64_t, CaptureCellFailure> VerifyPhasedCaptureCells(
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const PhasedBody& parent, const abc::MethodBody& body,
    const analysis::ExceptionLocals& locals, const PhasedCreationSite& creation,
    CaptureChild child, const FunctionContext& owner, const CaptureCells& plan,
    analysis::SemanticBudget budget = {}, const CellPlan* parent_cells = nullptr);
}  // namespace abcd::source
#endif
