// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PARAMETER_CELL_NAMES_H_
#define ABCD_SOURCE_PARAMETER_CELL_NAMES_H_
#include "function_syntax.h"
namespace abcd::source {
enum class ParameterCellNameError { kInput, kResourceLimit, kWorkLimit };
// Presentation only: a metadata-named cell receiving the exact entry value may
// suggest an unnamed formal. This does not merge storage, prove mutability or
// authorize motion. Existing formal evidence and actual scope checks prevail.
[[nodiscard]] std::variant<std::monostate, ParameterCellNameError> NameCellParameters(
    const analysis::ValueProgram&, const CellPlan&, FunctionSyntax&);
}
#endif
