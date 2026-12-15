// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXCEPTION_STAGE_RECOVERY_H_
#define ABCD_SOURCE_EXCEPTION_STAGE_RECOVERY_H_
#include "recovery_flow.h"
namespace abcd::source {
class FlowDominanceCache;
// Identity projections retain the original catch slots. Cell access still
// independently checks non-escape before the stage can be used.
[[nodiscard]] std::vector<std::uint8_t> PrivateExceptionSnapshots(const FunctionTree&, const OriginalFlow&);
[[nodiscard]] bool PreservesYieldThrowRelay(const LegacyFlowProjection&, const OriginalYieldThrowRelay&);
[[nodiscard]] bool IsPatternExceptionSave(const FunctionTree&, const OriginalFlow&, const OriginalSourceDefinition&);
[[nodiscard]] std::vector<FlowStageBoundary> VerifyExceptionStageRecovery(RecoveryFlow&, const FunctionTree* = nullptr, const LegacyFlowProjection* = nullptr, FlowDominanceCache* = nullptr,
    std::span<const FlowCloseFailureArrival> = {}, std::span<const FlowOptionalId<ExprId>> projected_reads = {});
// A false result is a changed execution history. Invalid boundary identities
// and resource failures still throw their original typed errors.
[[nodiscard]] bool ExceptionStageCountsMatch(const RecoveryFlow&);
}
#endif
