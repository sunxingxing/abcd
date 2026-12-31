// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_COMPLETION_PLAN_H_
#define ABCD_SOURCE_COMPLETION_PLAN_H_

#include "evaluation_plan.h"
#include "exception_control.h"

namespace abcd::source {
// The caller has already proved the guard/rethrow payload identity.
[[nodiscard]] std::optional<ControlId> ForwardRethrowScope(
    const ExceptionControl&, ControlId guard, analysis::WorkBlockId rethrow);
// JS completion, not the opcode's ExceptionalCompletion effect classification.
// Absence in Normal means empty completion; it is not the JS undefined value.
struct NormalCompletion { std::optional<analysis::ValueOperand> value; };
struct ReturnCompletion { analysis::ValueOperand value; };
struct ThrowCompletion { analysis::ValueOperand value; };
struct BreakCompletion { LoopId target; };
struct ContinueCompletion { LoopId target; };
using PendingCompletion = std::variant<NormalCompletion, ReturnCompletion,
    ThrowCompletion, BreakCompletion, ContinueCompletion>;
struct CleanupPair { analysis::OpId normal, exceptional; };
struct CleanupTransferPair { ControlId normal, exceptional; };
enum class CleanupPlacement : std::uint8_t { kAfterTry, kBodyTail };
struct FinalizerRegion {
  analysis::TryId region;
  PendingCompletion normal;
  PendingCompletion exceptional;
  // Fallthrough/loop-transfer cases identify the last paired cleanup operation;
  // value completions identify their return/throw. A bare loop transfer has
  // no opcode anchor; its actual control IDs live in transfer.
  std::optional<analysis::OpId> normal_exit;
  std::optional<analysis::OpId> exceptional_exit;
  // Original projected paths, including alias/copy boundaries. Pairing does
  // not erase operations, move edge copies, or publish a rewritten ValueProgram.
  std::vector<ControlId> normal_path;
  std::vector<ControlId> exceptional_path;
  std::vector<CleanupPair> cleanup;
  // Both cleanup paths end with the same overriding completion. Value terminals
  // are included in cleanup; loop terminals have separate control IDs below.
  std::optional<PendingCompletion> replacement;
  // A typed synthetic loop transfer is not an opcode. Keep its separate IDs.
  std::optional<CleanupTransferPair> transfer{};
  CleanupPlacement placement = CleanupPlacement::kAfterTry;
  // Shared pending-Hole protocol: cleanup lies between the normally completing
  // try/catch and this rethrow branch. Keep the payload test/rethrow outside;
  // the finalizer moves existing roots, without duplicated cleanup or new SSA.
  std::optional<analysis::OpId> shared_guard;
};
struct CompletionPlan {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::vector<FinalizerRegion> finalizers;
  struct YieldReturn {
    analysis::OpId yield, branch;
    std::optional<analysis::OpId> completion;
  };
  // These corridors are not presumed equivalent to normal/throw cleanup.
  // Native RETURN executes precisely their already-lifted effects and dispatch.
  std::vector<YieldReturn> yield_returns;
  struct RetainedHandler {
    analysis::TryId region;
    analysis::OpId rethrow;
    std::optional<ControlId> cleanup_guard;
    CleanupPlacement placement = CleanupPlacement::kBodyTail;
    std::vector<ControlId> path;
    std::vector<analysis::OpId> cleanup;
    std::optional<ControlId> forward_scope;
  };
  std::vector<RetainedHandler> retained_handlers;
  struct RetainedReturn {
    ControlId close;
    analysis::OpId terminal;
    analysis::ValueOperand payload;
    analysis::CatchScope protection;
    std::optional<std::uint32_t> finalizer;  // Index in retained_handlers.
    bool shared_rethrow = false;
    std::vector<ControlId> path;
    // A shared rethrow guard can own the return on its normal arm.
    std::optional<analysis::OpId> return_guard;
    // Original effects from the close-success cut up to its terminal.
    // This interval needs an independently matched source finalizer owner.
    std::vector<analysis::OpId> cleanup;
  };
  std::vector<RetainedReturn> retained_returns;
  [[nodiscard]] std::size_t RetainedReturnBytes() const;
};
enum class CompletionError : std::uint8_t { kInput, kWorkLimit, kResourceLimit, kRetainedContinuation };
// Native iterator close may already own the complete injected RETURN arm.
[[nodiscard]] bool NeedsYieldCleanup(const analysis::ValueProgram&, const EvaluationPlan&, analysis::OpId);
// Requires the checked phased graph/control/evaluation. Matches return/rethrow
// cleanup corridors by typed operations, SSA operands and exceptional dispatch.
// Unsupported completion shapes remain unchanged, never guessed finalizers.
// Normalized yield may suspend paired cleanup corridors. Protected-body yield
// requires its injected RETURN cleanup route before finally composition; without
// that route, retain the original complete try/catch source rather than add effects.
// No string/PC-nearness matching. O(V+E+O+U+P), where P is the examined disjoint
// corridor/body topology; matching internal SSA results uses indexed pairing.
// Inline yield RETURN routes add O(O log(O+1)+Y log(O+1)) exact-origin lookup.
[[nodiscard]] std::variant<CompletionPlan, CompletionError> BuildCompletionPlan(
    const analysis::ValueProgram& graph, const ExceptionPlan& exceptions,
    const ExceptionControl& control, const EvaluationPlan& evaluation);
}  // namespace abcd::source
#endif
