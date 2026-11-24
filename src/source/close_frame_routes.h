#ifndef ABCD_SOURCE_CLOSE_FRAME_ROUTES_H_
#define ABCD_SOURCE_CLOSE_FRAME_ROUTES_H_

#include "abcd/analysis/environment_frame_routes.h"

namespace abcd::source {
struct CloseCompletionRegion;
struct CloseCompletionEntry;

struct CloseFrameActivationPair {
  const CloseCompletionEntry& original;
  const CloseCompletionEntry& lowered;
};

// The caller establishes which two close occurrences implement the same
// source action. Each completion region must belong to its exact phase graph.
struct CloseFrameRegionPair {
  const CloseCompletionRegion& original;
  const CloseCompletionRegion& lowered;
  // These certified arrivals let the proof include the state guard and its
  // bypass. With no arrivals supplied, the region starts at its return read.
  std::span<const CloseFrameActivationPair> activations = {};
};
struct CloseFrameContinuationPair {
  analysis::ExceptionNodeId original_start, lowered_start;
  analysis::ExceptionNodeId original_end, lowered_end;
};
struct CloseFrameCorrespondence {
  std::span<const CloseFrameRegionPair> regions;
  // Continue through an actual close port, up to a proved source boundary
  // such as the iterator advance. All other physical exits remain observable.
  std::span<const CloseFrameContinuationPair> continuations = {};
};

// Derive physical intervals from the verified activations or return reads and
// completion ports, and compare their union in one route query.
// Repeated outcomes and shared handlers need no separate cut per incoming edge.
// The caller still proves scalar/effect correspondence (including payloads)
// and that the matched continuations perform the same source action. Paths
// before the selected entries and after the exits are outside this proof.
[[nodiscard]] std::variant<analysis::EnvironmentFrameRouteProof, analysis::EnvironmentFrameError>
ProveCloseFrameRoutes(const analysis::ExceptionFlow& original, const analysis::ExceptionFlow& lowered,
    const CloseFrameCorrespondence&, const analysis::EnvironmentFrameEventMatch&,
    const analysis::EnvironmentFrameExitMatch&, analysis::SemanticBudget = {});
}  // namespace abcd::source
#endif  // ABCD_SOURCE_CLOSE_FRAME_ROUTES_H_
