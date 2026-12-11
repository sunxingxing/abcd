// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_CAPTURE_FLOW_H_
#define ABCD_ANALYSIS_CAPTURE_FLOW_H_

#include "abcd/analysis/environment_flow.h"
#include "abcd/analysis/exception_flow.h"

namespace abcd::analysis {
// Normal topology for the same raw observation. Keep private environment
// coordinates available to capture proof without admitting a source name.
[[nodiscard]] SemanticResult BuildCaptureSemanticMethod(
    const abc::MethodBody&, abc::ProfileId, std::uint64_t frame_size, SemanticBudget);

// Raw frame effects for source-ineligible coroutine instructions. Proofs can
// borrow these effects without admitting their placeholder as a source op.
[[nodiscard]] std::optional<SemanticInstruction> ObserveCoroutine(
    const abc::BodyInstruction&, std::uint64_t frame_size);

// Private observation graph for lexical storage and raw register uses.
// Raw coroutine sites carry their register effects and resume connectivity.
// The placeholder operations in this projection are not source operations.
// Opt-in private observation retains typed operations without admitting
// private bindings or certifying captured lexical writes for the caller.
// An optional normal output takes the existing topology used during lifting.
// Its allocation is separate from the retained phased graph.
[[nodiscard]] ExceptionFlowResult BuildCaptureFlow(
    const abc::MethodBody& body, abc::ProfileId profile,
    std::uint64_t frame_size, ExceptionFlowBudget budget,
    const abc::FrameLayout* frame = nullptr,
    ExceptionDispatch* retained_dispatch = nullptr,
    PrivateNameUse private_names = PrivateNameUse::kRejectUnproved);
[[nodiscard]] ExceptionFlowResult BuildCaptureFlow(
    const abc::MethodBody& body, abc::ProfileId profile,
    std::uint64_t frame_size, ExceptionFlowBudget budget, const abc::FrameLayout* frame,
    ExceptionDispatch* retained_dispatch, PrivateNameUse private_names,
    NormalFlow* retained_normal);

struct CaptureEnvironmentBindings {
  // In the demand projection, definitions describe layouts. Their IDs do
  // not encode physical allocation identity, and cannot name source cells.
  EnvironmentIndex environments;
  std::vector<std::optional<EnvironmentRef>> before;
  std::vector<BoundLexicalSite> bindings;
  std::size_t allocated_bytes;
  std::uint64_t instruction_visits;
};
// Binds every access and creator that can observe the frame. An otherwise
// unobserved cleanup may pop caller frames. This view certifies captured
// writes only and carries no source binding or frame availability proof.
[[nodiscard]] std::variant<CaptureEnvironmentBindings, EnvironmentFlowFailure>
AnalyzeCaptureEnvironmentBindings(const ExceptionFlow&, EnvironmentBudget = {});
}  // namespace abcd::analysis

#endif  // ABCD_ANALYSIS_CAPTURE_FLOW_H_
