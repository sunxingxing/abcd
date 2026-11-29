#ifndef ABCD_ANALYSIS_CAPTURE_FLOW_H_
#define ABCD_ANALYSIS_CAPTURE_FLOW_H_

#include "abcd/analysis/exception_flow.h"

namespace abcd::analysis {
// Private observation graph for lexical storage and raw register uses.
// Raw coroutine sites carry their register effects and resume connectivity.
// The placeholder operations in this projection are not source operations.
[[nodiscard]] ExceptionFlowResult BuildCaptureFlow(
    const abc::MethodBody& body, abc::ProfileId profile,
    std::uint64_t frame_size, ExceptionFlowBudget budget,
    const abc::FrameLayout* frame = nullptr,
    ExceptionDispatch* retained_dispatch = nullptr);
}  // namespace abcd::analysis

#endif  // ABCD_ANALYSIS_CAPTURE_FLOW_H_
