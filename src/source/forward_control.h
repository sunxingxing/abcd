#ifndef ABCD_SOURCE_FORWARD_CONTROL_H_
#define ABCD_SOURCE_FORWARD_CONTROL_H_
#include "forward_layout.h"
namespace abcd::source {
struct ForwardRegion {
  ControlId wrapper,body;
  // Absent only for the outer normal-completion boundary.
  std::optional<analysis::WorkBlockId> target;
};
struct ForwardRegions {
  ForwardLayout layout;
  std::vector<ForwardRegion> regions;
  ForwardScopeId outer;
};
// Normal single-entry DAG only. Does not alter original blocks, operations,
// edges or phi inputs. Not enabled as a fallback until source/flow integration.
[[nodiscard]] ControlPlan BuildForwardControl(const analysis::ValueProgram& graph,ControlQuota& quota);
void VerifyForwardControl(const analysis::ValueProgram& graph,const ControlPlan& plan,ControlQuota& quota);
}
#endif
