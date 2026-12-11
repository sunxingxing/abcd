// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PROTOCOL_PERFORMANCE_H_
#define ABCD_SOURCE_PROTOCOL_PERFORMANCE_H_

#include "completion_ports.h"
#include "method_performance.h"

namespace abcd::source {
inline MethodAnalysisInput ProtocolPerformanceInput(const analysis::ValueProgram& graph,
    const analysis::PhasedControlInput& input, analysis::CompletionReplay replay,
    std::optional<analysis::TryId> region = {},
    const std::array<ExceptionExitEvidence, 2>* exits = nullptr) {
  const auto edge = [](const ExceptionExitEvidence& exit) -> std::optional<std::uint32_t> {
    if (const auto* raw = std::get_if<analysis::EdgeId>(&exit.source)) return raw->value;
    return {};
  };
  return {input.flow.nodes.data(), graph.ops.data(), graph.revision.value, graph.cfg_revision.value,
      input.flow.nodes.size(), graph.edges.size(), graph.values.size(), static_cast<std::uint32_t>(replay),
      bool(input.values.GuardedPayloads()), region ? std::optional{region->value} : std::nullopt,
      exits ? edge((*exits)[0]) : std::nullopt, exits ? edge((*exits)[1]) : std::nullopt};
}
}  // namespace abcd::source
#endif
