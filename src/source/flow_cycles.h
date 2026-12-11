// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_CYCLES_H_
#define ABCD_SOURCE_FLOW_CYCLES_H_
#include "recovery_flow.h"
namespace abcd::source {
struct FlowComponentId {std::uint32_t value;auto operator<=>(const FlowComponentId&)const=default;};
struct FlowCycles {
  std::vector<std::uint8_t> cyclic;
  // Condensation topological order: every cross-component edge goes forward.
  std::vector<FlowComponentId> components;
  std::size_t allocated_bytes=0;
  std::uint64_t work=0;
};
// Iterative Tarjan on every retained completion edge. A cyclic point may
// repeat; absence of a graph cycle proves finite traversal only, never that
// calls/coercions/suspension are inert. No per-region or per-binding graph walk.
[[nodiscard]] std::variant<FlowCycles,TreeStructureError> AnalyzeFlowCycles(
    const RecoveryFlow&,analysis::SemanticBudget = {});
[[nodiscard]] std::variant<FlowCycles,TreeStructureError> AnalyzeFlowCycles(
    const analysis::ValueProgram&,analysis::SemanticBudget = {});
[[nodiscard]] std::variant<FlowCycles,TreeStructureError> AnalyzeFlowCycles(
    const analysis::ExceptionFlow&,analysis::SemanticBudget = {});
}
#endif
