#ifndef ABCD_SOURCE_FORWARD_LAYOUT_H_
#define ABCD_SOURCE_FORWARD_LAYOUT_H_
#include "control_skeleton.h"
namespace abcd::source {
struct ForwardScopeId {
  std::uint32_t value;
  bool operator==(const ForwardScopeId&) const = default;
};
struct ForwardScope {
  // Half-open interval in order: break exits immediately before target.
  std::uint32_t first;
  ControlNodeId target;
  bool operator==(const ForwardScope&) const = default;
};
struct ForwardLayout {
  std::vector<ControlNodeId> order;
  std::vector<ForwardScope> scopes;
  std::vector<std::optional<ForwardScopeId>> targets;
  // Indexed by order position; linked lists open outer scopes first.
  std::vector<std::optional<ForwardScopeId>> openings, next_opening;
  bool operator==(const ForwardLayout&) const = default;
};
// Acyclic, single-entry control only. No operation or edge is cloned, elided,
// or assigned a new value meaning. Consumers must emit original edge transfers
// before breaks and retain terminal completion. This is layout, not source proof.
[[nodiscard]] ForwardLayout BuildForwardLayout(ControlGraphView graph,
    ControlNodeId entry, ControlQuota& quota);
// Independent coverage, forward-edge and lexical-target check; does not rerun
// topological sorting or interval discovery.
void VerifyForwardLayout(ControlGraphView graph, ControlNodeId entry,
    const ForwardLayout& layout, ControlQuota& quota);
}
#endif
