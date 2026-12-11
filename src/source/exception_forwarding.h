// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXCEPTION_FORWARDING_H_
#define ABCD_SOURCE_EXCEPTION_FORWARDING_H_
#include "for_in_plan.h"
#include "exception_plan.h"
#include <span>

namespace abcd::source {
struct CloseCompletionSummary;
struct ForwardedException {
  analysis::ValueId payload;
  std::optional<analysis::ValueHandler> destination;
  bool operator==(const ForwardedException&) const = default;
};
enum class ForwardingFrames { kIgnore, kCountPops };
enum class ForwardingReturns { kIgnore, kReceiverChecks };
struct ForwardedReceiverReturn {
  analysis::OpId guard, completion;
  auto operator<=>(const ForwardedReceiverReturn&) const = default;
};
struct ExceptionForwarding {
  // Universal normal-path summaries. An absent entry includes nonterminating
  // paths, changed payload/dispatch, observable effects and ordinary returns.
  std::vector<std::optional<ForwardedException>> blocks;
  // Present on request. A count is available only when all forwarding paths
  // pop the same number of frames before the rethrow. Slot selection and the
  // validity of each pop are separate obligations.
  std::vector<std::optional<std::uint32_t>> frame_pops;
  // The return's entire inert suffix has one entry and preserves the guard's
  // exact SSA value. Invocation receiver identity and exceptional forwarding
  // are separate obligations. Present only on request, sorted by guard.
  std::vector<ForwardedReceiverReturn> receiver_returns;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  // Match the universal route against the incoming Catch definition.
  [[nodiscard]] std::optional<ForwardedException> ForCatch(
      CatchBinding binding, std::span<const analysis::ValueId> canonical) const;
};
// Requires verified availability, use chains, effects and original-flow
// correspondence; this query is not an input-graph verifier.
// Original SSA identities and exceptional exits are authoritative. Pure
// branches/joins are allowed; all paths must terminate by rethrowing the same
// value to the same destination. No instruction-sequence matching. This query
// may reuse an identity index already derived for this same graph. This query
// does not authorize handler erasure or control ownership.
[[nodiscard]] std::variant<ExceptionForwarding, ForInFailure> AnalyzeExceptionForwarding(
    const analysis::ValueProgram&, analysis::SemanticBudget = {},
    std::span<const analysis::ValueId> canonical = {}, ForwardingFrames = ForwardingFrames::kIgnore,
    ForwardingReturns = ForwardingReturns::kIgnore);
// A forwarding region owns only its handler paths, never protected user ops.
// Every original incoming exception is indexed separately; no physical Catch
// or iterator event is invented for a transparent path. A supplied close
// summary must have independently verified boundaries and completion ports.
struct ProtocolForwarding {
  std::vector<std::optional<ForwardedException>> regions;
  std::vector<std::optional<analysis::TryId>> blocks, operations, exits;
  // Independently checked protected bodies can enclose close actions. The
  // forwarding handler itself is always disjoint from the close forest.
  std::vector<analysis::TryId> close_enclosures;
  struct ClosedDispatch {
    std::uint32_t original_exit;
    auto operator<=>(const ClosedDispatch&) const = default;
  };
  // Sorted by original exit. These routes reach an alternate completion
  // root after composing the exact selected input at each forwarded Catch.
  std::vector<ClosedDispatch> closed_dispatches;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  bool operator==(const ProtocolForwarding& b) const {
    return regions==b.regions && blocks==b.blocks && operations==b.operations && exits==b.exits &&
        close_enclosures==b.close_enclosures && closed_dispatches==b.closed_dispatches;
  }
};
[[nodiscard]] std::variant<ProtocolForwarding, ForInFailure> AnalyzeProtocolForwarding(
    const analysis::ValueProgram&, const ExceptionPlan&, std::span<const analysis::ExceptionNode> original_nodes,
    std::span<const std::uint8_t> owned_regions, std::span<const std::uint8_t> close_blocks,
    analysis::SemanticBudget = {}, std::span<const std::uint8_t> retained_regions = {},
    std::span<const std::uint8_t> entered_regions = {},
    std::span<const analysis::TryId> loop_bodies = {},
    const CloseCompletionSummary* verified_closes = nullptr);
}  // namespace abcd::source
#endif
