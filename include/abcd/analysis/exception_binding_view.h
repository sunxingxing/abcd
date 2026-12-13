// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_EXCEPTION_BINDING_VIEW_H_
#define ABCD_ANALYSIS_EXCEPTION_BINDING_VIEW_H_

#include "abcd/analysis/environment_layout_projection.h"

namespace abcd::source { class PhasedBody; }
namespace abcd::analysis { class ExceptionSsa; }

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
AnalyzeEnvironmentCaptureRoutes(const ExceptionFlow&, std::span<const BoundLexicalSite>);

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
enum class EnvironmentCaptureStage : std::uint8_t { kBeforeTransition, kAfterTransition };
struct EnvironmentCaptureArc {
  bool crosses, inactive, after_inactive, blocked_commit;
  [[nodiscard]] std::optional<EnvironmentCaptureStage> Follow(EnvironmentCaptureStage source) const {
    using enum EnvironmentCaptureStage;
    // A branch proof describes the state at its source. A blocked Commit
    // describes the state at its destination, including the first crossing.
    if (inactive || (source == kAfterTransition && after_inactive)) return {};
    const auto target = crosses ? kAfterTransition : source;
    if (target == kAfterTransition && blocked_commit) return {};
    return target;
  }
};
struct EnvironmentCaptureTransitions {
  std::vector<EnvironmentCaptureTransitionSite> sites;
  // Listed transitions whose arriving chain equals the before-transition
  // chain of the same target. They stay in the first state.
  std::vector<EnvironmentFrameEdge> neutral;
  // Arcs no route takes from an after-transition source. The same arc may
  // still take a before-transition source into the after-transition state.
  std::vector<EnvironmentFrameEdge> after_inactive;
  std::uint64_t work = 0;
  bool exact = true;
  // Changed paths can pop only the invocation entry and cannot otherwise
  // observe the frame. The caller proves that this original pop is in bounds.
  bool entry_pop_unobserved = false;
};
enum class EnvironmentCaptureCheck : std::uint8_t { kObservations, kUnobservedEntryPop };
// Observe each requested phase on paths before and after a transition edge.
// For a proof, the caller must establish that the listed Commit phases cannot
// execute in the second state, and that the inactive arcs cannot execute.
// Further crossings stay in the after state and participate in chain joins.
// A crossing that arrives with the chain that leaves its source equal to the
// chain recorded before the same target adds no after-transition observation
// and keeps the first state. Both refinements only serve an observation that
// stays varying.
// With the method's register SSA, a branch that the second state reaches is
// decided when every route of that state to its read carries one constant in
// the tested scalar. A route reads a definition in that state, or read it in
// the first state and carried the value across a transition. The arc such a
// branch does not take is reported instead of followed. Every branch is
// decided in one pass, on the routes of one trace.
// A varying observation retains one chain along a graph path and its length
// for diagnostics. Only a fixed chain holds for every arrival in its state.
[[nodiscard]] std::variant<EnvironmentCaptureTransitions, EnvironmentFrameError>
AnalyzeEnvironmentCaptureTransitions(const ExceptionFlow&, std::span<const EnvironmentFrameEdge>,
    std::span<const ExceptionNodeId> blocked_commits, std::span<const ExceptionNodeId> observations, std::span<const EnvironmentFrameEdge> inactive = {},
    const ExceptionSsa* ssa = nullptr, EnvironmentCaptureCheck = EnvironmentCaptureCheck::kObservations);

// Propose the exceptional arrivals that disagree with the deepest reachable
// frame height of their destination. The result is for declaration inference
// only. Equal height says nothing about frame identity or available values.
// A different height on ordinary control cannot partition declarations here.
struct RepresentativeFrameArrivals {
  std::vector<EnvironmentFrameEdge> alternatives;
  std::uint64_t work;
};
[[nodiscard]] std::variant<RepresentativeFrameArrivals, EnvironmentFrameError>
ProposeEnvironmentFrameArrivals(const ExceptionFlow&,
    void (*checkpoint)() = nullptr);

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
        std::span<const EnvironmentFrameEdge> alternative_arrivals);

  [[nodiscard]] const EnvironmentIndex& Environments() const { return bindings_.environments; }
  [[nodiscard]] std::span<const std::optional<EnvironmentRef>> Before() const { return bindings_.before; }
  [[nodiscard]] std::span<const BoundLexicalSite> Bindings() const { return bindings_.bindings; }
  [[nodiscard]] std::span<const EnvironmentAllocation> Allocations() const { return bindings_.allocations; }
  [[nodiscard]] EnvironmentCaptureAncestry CaptureAncestry() const { return ancestry_; }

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
  // Successful installations reachable after any selected exceptional edge.
  // An absent installation cannot replace the frame retained at that edge.
  std::vector<std::uint8_t> later_allocations;
  std::uint64_t work;
};
// Replay physical pushes and pops on both sides of the given exceptional
// arrivals. The returned references identify static declarations. A consumer
// must separately prove that its catch can name the same dynamic activation.
[[nodiscard]] std::variant<EnvironmentBindingTransitions, EnvironmentFrameError>
AnalyzeEnvironmentBindingTransitions(const ExceptionFlow&, const ExceptionBindingView&,
    std::span<const EnvironmentFrameEdge>, std::span<const ExceptionNodeId> observations);
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_EXCEPTION_BINDING_VIEW_H_
