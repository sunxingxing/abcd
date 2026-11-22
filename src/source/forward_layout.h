#ifndef ABCD_SOURCE_FORWARD_LAYOUT_H_
#define ABCD_SOURCE_FORWARD_LAYOUT_H_
#include "control_skeleton.h"
namespace abcd::source {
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
// Components are disjoint reachability regions, not arbitrary graph slices.
// IDs in the shared layout retain the borrowed projection's identity.
struct ForwardComponent {
  ControlNodeId entry;
  std::uint32_t first, count;
  bool operator==(const ForwardComponent&) const = default;
};
struct ForwardForestLayout {
  ForwardLayout layout;
  std::vector<ForwardComponent> components;
  bool operator==(const ForwardForestLayout&) const = default;
};
// A transfer inside a nested statement reaches a continuation of the enclosing
// component. Its anchor participates in ordering and label placement only. The
// caller must prove the concrete exit and that it executes within the anchor.
struct NestedForwardExit {
  ControlNodeId anchor, target;
};
[[nodiscard]] ForwardForestLayout BuildForwardForestLayout(ControlGraphView graph,
    std::span<const ControlNodeId> entries, ControlQuota& quota,
    std::span<const NestedForwardExit> exits = {});
void VerifyForwardComponents(ControlGraphView graph,std::span<const ControlNodeId> entries,
    const ForwardLayout& layout,std::span<const ForwardComponent> components,ControlQuota& quota,
    std::span<const NestedForwardExit> exits = {});
void VerifyForwardForestLayout(ControlGraphView graph, std::span<const ControlNodeId> entries,
    const ForwardForestLayout& forest, ControlQuota& quota,
    std::span<const NestedForwardExit> exits = {});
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
