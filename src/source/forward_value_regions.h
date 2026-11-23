#ifndef ABCD_SOURCE_FORWARD_VALUE_REGIONS_H_
#define ABCD_SOURCE_FORWARD_VALUE_REGIONS_H_

#include "forward_control.h"

namespace abcd::source {
// Normal acyclic control only. Keep closed value regions structured while
// laying out shared suffixes as forward labels. The original graph is borrowed.
[[nodiscard]] std::optional<ControlPlan> BuildForwardValueRegions(
    const analysis::ValueProgram& graph, ControlQuota& quota);
void VerifyForwardValueRegions(const analysis::ValueProgram& graph,
    const ControlPlan& plan, ControlQuota& quota);
}  // namespace abcd::source
#endif
