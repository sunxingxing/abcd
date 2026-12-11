// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_NEXT_ANCHORS_H_
#define ABCD_SOURCE_FLOW_NEXT_ANCHORS_H_
#include "effect_order.h"
#include "recovery_flow.h"
namespace abcd::source {
struct FlowNextAnchors {
  // Includes the point itself when it is an anchor. Otherwise every path
  // reaches this same first anchor. A terminal, divergent outcomes or a
  // possible infinite transparent cycle leave the entry absent.
  std::vector<std::optional<FlowPoint>> first;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
// Reverse dependency elimination (Kahn), O(events + edges), bounded memory.
// All supplied edges participate: predicate/exception feasibility belongs to
// the common flow refinement owner. Anchor classification remains the caller's
// semantic obligation. No block layout or adjacency restrictions are imposed.
[[nodiscard]] std::variant<FlowNextAnchors, TreeStructureError>
AnalyzeFlowNextAnchors(const RecoveryFlow&, std::span<const ExecutionAnchor>,
                       analysis::SemanticBudget = {});
}  // namespace abcd::source
#endif
