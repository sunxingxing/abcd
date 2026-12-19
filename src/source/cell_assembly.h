// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CELL_ASSEMBLY_H_
#define ABCD_SOURCE_CELL_ASSEMBLY_H_

#include "cell_initialization.h"

namespace abcd::source {
enum class CellAssemblyMode { kNormal, kPhased };
struct InitializedCellPlan {
  CellPlan cells;
  CellInitializations initialization;
};
// The checked plan remains private until its initialization witnesses have
// also passed verification. Neither product certifies another revision.
[[nodiscard]] std::variant<InitializedCellPlan, CellError, CellInitializationError> BuildInitializedCellPlan(
    const analysis::ValueProgram&, const analysis::ValueEnvironments&, analysis::ClosureWrites,
    CellAssemblyMode, std::span<const CellDemand>, std::span<const IncomingCell>,
    std::span<const CellStorage>);
}  // namespace abcd::source
#endif
