// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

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
// A contiguous decision tree. All non-abrupt paths resume at one
// exclusive end. Only the root belongs to the enclosing sequence.
// Incoming edges from outside to the continuation retain their owner.
struct ForwardDecisionRegion {
  std::uint32_t first, end;
  bool resumes = false;
  bool operator==(const ForwardDecisionRegion&) const = default;
};
// A nested fork owns the half-open interval [first,end). All its
// normal paths resume at end, still inside the outer decision.
struct ForwardLocalJoin {
  std::uint32_t first, end;
  bool operator==(const ForwardLocalJoin&) const = default;
};
// A closed branch arm may itself contain labelled regions. The other
// edge proceeds directly to end, outside the arm's lexical scope.
struct ForwardGuard {
  std::uint32_t first, end;
  bool operator==(const ForwardGuard&) const = default;
};
struct ForwardLayout {
  std::vector<ControlNodeId> order;
  std::vector<ForwardScope> scopes;
  std::vector<ForwardDecisionRegion> decisions;
  std::vector<ForwardGuard> guards;  // Increasing first rank, may nest.
  std::vector<ForwardLocalJoin> local_joins;  // Increasing end rank.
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
  // Remaining nonadjacent arcs and normal terminals before port replacement.
  std::size_t transfer_count = 0;
  bool operator==(const ForwardForestLayout&) const = default;
};
struct ForwardOrderGroup { std::uint32_t value; auto operator<=>(const ForwardOrderGroup&) const = default; };
// Optional ready-order preferences for independently proved lexical activations.
// Nodes can belong to several groups, in order of preference at that node.
// Membership imposes no executable edge and does not authorize source transfers.
struct ForwardOrderGroups {
  std::span<const std::uint32_t> offsets;
  std::span<const ForwardOrderGroup> groups;
  std::size_t count = 0;
  [[nodiscard]] bool Valid(std::size_t nodes) const;
  [[nodiscard]] std::span<const ForwardOrderGroup> At(ControlNodeId node) const {
    if (offsets.empty()) return {};
    return groups.subspan(offsets[node.value], offsets[node.value + 1] - offsets[node.value]);
  }
};
struct ForwardOrderGroupIndex {
  std::vector<std::uint32_t> offsets;
  std::vector<ForwardOrderGroup> groups;
  std::size_t count = 0;
  [[nodiscard]] ForwardOrderGroups View() const { return {offsets, groups, count}; }
};
// The optional lexical demand constrains the order within one component.
// It never adds an executable arc. Cell lifetime verification must still
// establish that the resulting declaration scope encloses the creation.
// When present, pinned is indexed by this view's vertex ids. Preserve
// the lexical layout at these sites and at pinned continuation targets.
[[nodiscard]] ForwardForestLayout BuildForwardForestLayout(ControlGraphView graph,
    std::span<const ControlNodeId> entries, std::span<const NestedForwardExit> exits = {},
    std::optional<ForwardCaptureScopeDemand> scope = {}, ForwardOrderGroups groups = {},
    std::span<const std::uint8_t> pinned = {});
std::size_t VerifyForwardComponents(ControlGraphView graph,std::span<const ControlNodeId> entries,
    const ForwardLayout& layout,std::span<const ForwardComponent> components,std::span<const NestedForwardExit> exits = {});
void VerifyForwardForestLayout(ControlGraphView graph, std::span<const ControlNodeId> entries,
    const ForwardForestLayout& forest, std::span<const NestedForwardExit> exits = {});
// Acyclic, single-entry control only. No operation or edge is cloned, elided,
// or assigned a new value meaning. Consumers must emit original edge transfers
// before breaks and retain terminal completion. This is layout, not source proof.
[[nodiscard]] ForwardLayout BuildForwardLayout(ControlGraphView graph,
    ControlNodeId entry);
// Independent coverage, forward-edge and lexical-target check; does not rerun
// topological sorting or interval discovery.
void VerifyForwardLayout(ControlGraphView graph, ControlNodeId entry,
    const ForwardLayout& layout);
}
#endif
