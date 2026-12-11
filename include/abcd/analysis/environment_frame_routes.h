// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_ENVIRONMENT_FRAME_ROUTES_H_
#define ABCD_ANALYSIS_ENVIRONMENT_FRAME_ROUTES_H_

#include <functional>

#include "abcd/analysis/environment_frames.h"

namespace abcd::analysis {
enum class EnvironmentFrameRoutePosition : std::uint8_t { kEvent, kEntry, kExit };
struct EnvironmentFrameRouteAnchor {
  ExceptionNodeId original;
  ExceptionNodeId lowered;
  bool inverted_branch = false;
  EnvironmentFrameRoutePosition position = EnvironmentFrameRoutePosition::kEvent;
};

struct EnvironmentFrameRouteConditions {
  // The caller proves these successful instruction commits impossible from
  // the corresponding entries. The Before event and all exceptional ports
  // still execute. IDs belong to the original physical graphs.
  std::span<const ExceptionNodeId> original_blocked_commits = {};
  std::span<const ExceptionNodeId> lowered_blocked_commits = {};
  // Conversely, these Before events cannot throw from these entries. Their
  // successful port still executes, and the caller must compare their values.
  std::span<const ExceptionNodeId> original_nonthrowing = {};
  std::span<const ExceptionNodeId> lowered_nonthrowing = {};
};

// The caller pairs corresponding observable events and establishes scalar
// effects and branch tests. Both flows already express the proposed physical
// layout. Between anchors, only frame pops and effect-free transport may
// move. Compare the exact pop count and destination on every anchored port.
// This checks a shared tail independently of its number of incoming edges.
// Unanchored observable events, diverging routes and cycles fail closed.
// With explicit entries, follow all successors from each paired entry and
// stop before each paired exit. An exit may be a different phase in the other
// layout. Exit correspondence and incoming state at entries remain obligations
// of the caller. All anchors must be reached. An empty entry set checks from
// method entry and does not admit explicit exits.
[[nodiscard]] std::variant<std::uint64_t, EnvironmentFrameError>
VerifyEnvironmentFrameRoutes(const ExceptionFlow& original, const ExceptionFlow& lowered,
    std::span<const EnvironmentFrameRouteAnchor>, SemanticBudget = {},
    const EnvironmentFrameRouteConditions& = {});

enum class EnvironmentFrameBranchOrder : std::uint8_t { kSame, kInverted };
using EnvironmentFrameEventMatch = std::function<std::optional<EnvironmentFrameBranchOrder>(
    ExceptionNodeId original, ExceptionNodeId lowered)>;
struct EnvironmentFrameRouteProof {
  std::vector<EnvironmentFrameRouteAnchor> anchors;
  std::uint64_t work;
};

// Derive the interior event pairs of matched regions. The caller provides
// paired entry/exit boundaries and a matcher for the effects and scalar inputs
// (including branch predicates) at reachable events. The matcher must include
// value/effect equivalence across any skipped scalar transport. The routine
// compares the resulting ports and physical pop counts directly. A transparent
// split or shared tail uses the same route index as explicit verification.
// The result uses one-to-one event IDs so it can be replayed by Verify. A
// layout that duplicates an observable event needs a separate correspondence.
[[nodiscard]] std::variant<EnvironmentFrameRouteProof, EnvironmentFrameError>
ProveEnvironmentFrameRoutes(const ExceptionFlow& original, const ExceptionFlow& lowered,
    std::span<const EnvironmentFrameRouteAnchor> boundaries, const EnvironmentFrameEventMatch&,
    SemanticBudget = {}, const EnvironmentFrameRouteConditions& = {});

using EnvironmentFrameExitMatch = std::function<bool(ExceptionNodeId original, ExceptionNodeId lowered)>;
struct EnvironmentFrameEntryReachability {
  // Each indexed entry must reach at least one of the first destination_count
  // entries without crossing an exit. Indices refer to cuts.entries.
  std::span<const std::uint32_t> starts;
  std::size_t destination_count = 0;
};
struct EnvironmentFrameRouteCuts {
  std::span<const EnvironmentFrameRouteAnchor> entries;
  std::span<const ExceptionNodeId> original_exits;
  std::span<const ExceptionNodeId> lowered_exits;
  EnvironmentFrameEntryReachability reachability = {};
};
// Each layout independently names the first phase outside the region on its
// exit paths. Synchronizing the physical routes pairs these phases; exit_match
// discharges their semantic continuation identities. An exit is never inferred
// by its offset, enumeration order, or ordinal in the two exit lists.
[[nodiscard]] std::variant<EnvironmentFrameRouteProof, EnvironmentFrameError>
ProveEnvironmentFrameRoutes(const ExceptionFlow& original, const ExceptionFlow& lowered,
    const EnvironmentFrameRouteCuts&, const EnvironmentFrameEventMatch&,
    const EnvironmentFrameExitMatch&, SemanticBudget = {}, const EnvironmentFrameRouteConditions& = {});
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_ENVIRONMENT_FRAME_ROUTES_H_
