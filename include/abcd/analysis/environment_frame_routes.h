#ifndef ABCD_ANALYSIS_ENVIRONMENT_FRAME_ROUTES_H_
#define ABCD_ANALYSIS_ENVIRONMENT_FRAME_ROUTES_H_

#include "abcd/analysis/environment_frames.h"

namespace abcd::analysis {
enum class EnvironmentFrameRoutePosition : std::uint8_t { kEvent, kEntry, kExit };
struct EnvironmentFrameRouteAnchor {
  ExceptionNodeId original;
  ExceptionNodeId lowered;
  bool inverted_branch = false;
  EnvironmentFrameRoutePosition position = EnvironmentFrameRoutePosition::kEvent;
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
    std::span<const EnvironmentFrameRouteAnchor>, SemanticBudget = {});
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_ENVIRONMENT_FRAME_ROUTES_H_
