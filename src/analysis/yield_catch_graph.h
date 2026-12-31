// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_YIELD_CATCH_GRAPH_H_
#define ABCD_ANALYSIS_YIELD_CATCH_GRAPH_H_

#include "abcd/analysis/await_catch.h"
#include "abcd/analysis/exception_flow.h"

namespace abcd::analysis {
enum ReturnTransportSite : std::uint8_t { kPendingCopy = 1, kPendingSettlement };
struct CompletedAsyncExit {
  InstructionId first, last;
};

// Owned by generator normalization on the same decoded layout used for
// the yield/await certificates. The masks distinguish ordinary retained
// writes from protocol commits that native THROW can bypass.
struct ResumeWrite {
  abc::CodeOffset creation;
  abc::RegisterId slot;
};
struct OriginalYieldCatchGraph {
  const ExceptionFlow& flow;
  const ExceptionDispatch& dispatch;
  std::span<const std::uint8_t> retained, interior;
  // Verified disjoint terminal intervals in original instruction order.
  // Entry is allowed only at first. The proved settlement cannot dispatch a
  // language exception to a bytecode handler under the source contract.
  std::span<const CompletedAsyncExit> completed_exits = {};
  // Indexed by original instruction. A matching raw Commit ends the
  // incoming probe if every native bypass that can still observe this
  // slot has an independent probe in the same yield proof.
  std::span<const std::uint8_t> covered_commits = {};
  // Original instruction coordinates, after pending-return SSA verification.
  std::span<const std::uint8_t> return_transport = {};
  // Retained on NEXT, bypassed when native THROW enters a local handler.
  std::span<const ResumeWrite> resume_writes = {};
};

[[nodiscard]] std::variant<AwaitCatchProof, AwaitCatchFailure>
ProveAwaitCatchInputsWithOriginalGraph(const abc::MethodBody&, std::span<const AwaitRegion>,
    abc::ProfileId, std::uint64_t frame_size, abc::CodeOffset completion_handler,
    const OriginalYieldCatchGraph&, abc::CodeOffset settlement);

[[nodiscard]] std::variant<AwaitCatchProof, AwaitCatchFailure>
ProveYieldCatchInputsWithOriginalGraph(const abc::MethodBody&, std::span<const YieldSite>,
    abc::ProfileId, std::uint64_t frame_size, abc::CodeOffset completion_handler,
    const OriginalYieldCatchGraph&,
    std::optional<abc::CodeOffset> settlement = std::nullopt,
    std::span<const AwaitRegion> awaits = {});
}  // namespace abcd::analysis

#endif  // ABCD_ANALYSIS_YIELD_CATCH_GRAPH_H_
