#ifndef ABCD_ANALYSIS_EXCEPTION_BINDING_VIEW_H_
#define ABCD_ANALYSIS_EXCEPTION_BINDING_VIEW_H_

#include "abcd/analysis/environment_layout_projection.h"

namespace abcd::source { class PhasedBody; }

namespace abcd::analysis {
struct EnvironmentCaptureRoutes {
  EnvironmentCaptureAncestry ancestry;
  std::uint64_t work;
};
// Check direct lexical declarations against all physical phase arrivals,
// including those omitted by a provisional binding view. Preserve creator
// ancestry when a use can no longer be proved to stay local or to select its
// fixed entry-relative depth. The result covers neither slot values nor
// transitive demands from further creations.
[[nodiscard]] std::variant<EnvironmentCaptureRoutes, EnvironmentFrameError>
AnalyzeEnvironmentCaptureRoutes(const ExceptionFlow&, std::span<const BoundLexicalSite>,
    SemanticBudget = {});

struct EnvironmentCaptureObservation {
  enum class State : std::uint8_t { kUnreached, kFixed, kVarying };
  CaptureChain chain{};
  std::uint32_t hops = 0;
  State state = State::kUnreached;
  const CaptureChain* Fixed() const { return state == State::kFixed ? &chain : nullptr; }
  const CaptureChain* Witness() const { return state == State::kUnreached ? nullptr : &chain; }
};
struct EnvironmentCaptureTransitionSite {
  ExceptionNodeId phase;
  EnvironmentCaptureObservation before_transition, after_transition;
};
struct EnvironmentCaptureTransitions {
  std::vector<EnvironmentCaptureTransitionSite> sites;
  std::uint64_t work;
  bool exact;
};
// Observe each requested phase on paths before and after a transition edge.
// For a proof, the caller must establish that the listed Commit phases cannot
// execute in the second state, and that the inactive arcs cannot execute.
// Further crossings stay in the after state and participate in chain joins.
// A varying observation retains one chain along a graph path and its length
// for diagnostics. Only a fixed chain holds for every arrival in its state.
[[nodiscard]] std::variant<EnvironmentCaptureTransitions, EnvironmentFrameError>
AnalyzeEnvironmentCaptureTransitions(const ExceptionFlow&, std::span<const EnvironmentFrameEdge>,
    std::span<const ExceptionNodeId> blocked_commits, std::span<const ExceptionNodeId> observations,
    SemanticBudget = {}, std::span<const EnvironmentFrameEdge> inactive = {});

// Source binding candidates use representative arrivals to identify lexical
// declarations. The physical graph still governs all effects and slot values.
// Keep this view separate from EnvironmentFlow until native scope lowering
// has been checked against the physical frame selectors on every arrival.
class ExceptionBindingView {
 public:
  // Arrivals are exact exceptional arcs, sorted by source and ordinal. The
  // caller derives them from completion evidence on the same frozen flow.
  // All physically reachable phases must still have a binding state.
  [[nodiscard]] static std::variant<ExceptionBindingView, EnvironmentFlowFailure>
  Build(const ExceptionFlow&, const EnvironmentFrames&,
        std::span<const EnvironmentFrameEdge> alternative_arrivals, EnvironmentBudget = {});

  [[nodiscard]] const EnvironmentIndex& Environments() const { return bindings_.environments; }
  [[nodiscard]] std::span<const std::optional<EnvironmentRef>> Before() const { return bindings_.before; }
  [[nodiscard]] std::span<const BoundLexicalSite> Bindings() const { return bindings_.bindings; }
  [[nodiscard]] std::span<const EnvironmentAllocation> Allocations() const { return bindings_.allocations; }
  [[nodiscard]] EnvironmentCaptureAncestry CaptureAncestry() const { return ancestry_; }
  [[nodiscard]] std::size_t AllocatedBytes() const { return bindings_.allocated_bytes; }
  [[nodiscard]] std::uint64_t Work() const { return bindings_.instruction_visits; }

 private:
  friend class abcd::source::PhasedBody;
  ExceptionBindingView(EnvironmentFlow bindings, EnvironmentCaptureAncestry ancestry)
      : bindings_(std::move(bindings)), ancestry_(ancestry) {}
  EnvironmentFlow bindings_;
  EnvironmentCaptureAncestry ancestry_;
};

struct EnvironmentBindingTransitionSite {
  ExceptionNodeId phase;
  std::optional<EnvironmentRef> before, after;
};
struct EnvironmentBindingTransitions {
  std::vector<EnvironmentBindingTransitionSite> sites;
  // No successful local allocation precedes this Commit on ANY original path.
  // Such an installed frame is unique to this invocation, including on reentry.
  std::vector<std::uint8_t> initial_allocations;
  std::uint64_t work;
};
// Replay physical pushes and pops on both sides of the given exceptional
// arrivals. The returned references identify static declarations. A consumer
// must separately prove that its catch can name the same dynamic activation.
[[nodiscard]] std::variant<EnvironmentBindingTransitions, EnvironmentFrameError>
AnalyzeEnvironmentBindingTransitions(const ExceptionFlow&, const ExceptionBindingView&,
    std::span<const EnvironmentFrameEdge>, std::span<const ExceptionNodeId> observations,
    SemanticBudget = {});
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_EXCEPTION_BINDING_VIEW_H_
