#ifndef ABCD_SOURCE_CLOSE_FRAME_RECEIVERS_H_
#define ABCD_SOURCE_CLOSE_FRAME_RECEIVERS_H_

#include "abcd/analysis/environment_frames.h"
#include "abcd/analysis/value_ir.h"

namespace abcd::source {
class TreeCheckBudget;
struct CloseFramePhase {
  std::uint8_t marker_edges = 0, transition_edges = 0, inactive_edges = 0, reached = 0;
  bool blocked_commit = false, transition_target = false, selected_read = false;
  [[nodiscard]] bool Inactive(std::uint8_t successor) const {
    return successor < analysis::kMaxNormalSuccessors && (inactive_edges & (1U << successor)) != 0;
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
