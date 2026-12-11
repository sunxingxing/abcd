// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_ENVIRONMENT_LAYOUT_PROJECTION_H_
#define ABCD_ANALYSIS_ENVIRONMENT_LAYOUT_PROJECTION_H_

#include "abcd/analysis/environment_flow.h"
#include "abcd/analysis/environment_frames.h"

namespace abcd::analysis {
enum class EnvironmentRenewalResources : std::uint8_t;
class ExceptionSsa;

enum class EnvironmentCaptureAncestry { kRebaseCells, kPreserveChain };

struct EnvironmentCreationCaptures {
  ExceptionNodeId creation;
  // Include forwarded cells and writes. If descendants can observe entry
  // ancestry beyond the fixed captures, preserve the creator's whole chain.
  std::span<const CapturedSlot> cells;
  EnvironmentCaptureAncestry ancestry = EnvironmentCaptureAncestry::kRebaseCells;
};
struct EnvironmentLayoutBindings {
  const EnvironmentIndex& environments;
  std::span<const std::optional<EnvironmentRef>> before;
  std::span<const EnvironmentAllocation> allocations;
};
struct EnvironmentDepthChange {
  ExceptionNodeId phase;
  CapturedSlot original;
  CapturedDepth projected;
};
struct EnvironmentLayoutProjection {
  std::vector<ExceptionNodeId> erased_allocations;
  std::vector<ExceptionNodeId> erased_stores;
  std::vector<EnvironmentDepthChange> lexical_depths;
  std::vector<EnvironmentDepthChange> capture_depths;
  // Retained pops whose current frame is not proved present on both layouts.
  // Source admission requires an empty list. An unchanged layout makes no
  // claim about original pop validity.
  std::vector<ExceptionNodeId> unresolved_pops;
  std::uint64_t work = 0;
};

// Start from verified source declaration bindings and a complete creation
// census. Propose eliminating the allocations with no source cell observer,
// rebase lexical depths, then verify each retained read/write and transitive
// capture against the original physical frame selectors. Only private stores
// to the erased allocation can disappear. Preserve every physical phase and
// edge, including suspension and exception dispatch, for the comparison.
// Check pop validity separately from cell selection. This does not certify
// that a particular source lowering realizes the projected frame layout.
// The input frame and register SSA proofs must belong to flow; binding
// coordinates are raw phases and name individual allocation sites. Live
// accumulator results and known consumers of a retained pop keep their allocations.
// Captures are ordered by creation phase, including empty creation witnesses.
[[nodiscard]] std::variant<EnvironmentLayoutProjection, EnvironmentFrameError>
ProjectEnvironmentLayout(const ExceptionFlow& flow, const EnvironmentFrames& frames,
    const ExceptionSsa&, const EnvironmentLayoutBindings&, std::span<const EnvironmentCreationCaptures>,
    EnvironmentRenewalResources, SemanticBudget = {});
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_ENVIRONMENT_LAYOUT_PROJECTION_H_
