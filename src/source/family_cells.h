// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FAMILY_CELLS_H_
#define ABCD_SOURCE_FAMILY_CELLS_H_

#include <variant>

#include "family_file.h"

namespace abcd::source {
// An occurrence-local external family requirement. The caller must bind the
// actual class member against the resulting creator Storage before completion.
// This summary is not an instruction access or an initialization certificate.
struct FamilyCellDemand { FamilyId creator; CellDemand demand; };
// Reverse occurrence preorder propagates storage requirements once per edge.
// Re-run after residual projection, before rebinding any capture/evaluation.
[[nodiscard]] std::variant<std::monostate, CaptureCellFailure> PlanFamilyCells(
    FileFamily& family,
    std::span<const FamilyCellDemand> external = {});
}  // namespace abcd::source
#endif
