// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLOSE_FRAME_RECEIVERS_H_
#define ABCD_SOURCE_CLOSE_FRAME_RECEIVERS_H_

#include "abcd/analysis/exception_binding_view.h"
#include "abcd/analysis/value_ir.h"

namespace abcd::source {
class TreeCheckBudget;
struct CloseFramePhase {
  std::uint8_t marker_edges = 0, transition_edges = 0, inactive_edges = 0, reached = 0;
  // Proven constant branch decisions of routes that already crossed a
  // transition; the first state still follows these arcs.
  std::uint8_t after_inactive_edges = 0;
  bool blocked_commit = false, transition_target = false, selected_read = false;
  [[nodiscard]] analysis::EnvironmentCaptureArc Arc(std::uint8_t successor, bool blocked) const {
    const auto bit = 1U << successor;
    return {(transition_edges & bit) != 0, (inactive_edges & bit) != 0,
            (after_inactive_edges & bit) != 0, blocked};
  }
};
struct CloseReceiverUse {
  analysis::ExceptionNodeId before;
  analysis::ValueId operand;
};
// Check the SSA value at each proposed nullish-receiver cut on the original
// post-transition paths. The caller still has to resolve every selected cell.
[[nodiscard]] bool VerifyCloseReceivers(const analysis::ExceptionFlow&, const analysis::ValueProgram&,
    std::span<const CloseFramePhase>, std::span<const analysis::EnvironmentFrameEdge>,
    std::span<const CloseReceiverUse>, TreeCheckBudget&);
}  // namespace abcd::source
#endif
