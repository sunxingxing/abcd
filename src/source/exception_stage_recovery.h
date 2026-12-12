// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXCEPTION_STAGE_RECOVERY_H_
#define ABCD_SOURCE_EXCEPTION_STAGE_RECOVERY_H_
#include "recovery_flow.h"
namespace abcd::source {
class FlowDominanceCache;
[[nodiscard]] bool IsPatternExceptionSave(const FunctionTree&, const OriginalFlow&, const OriginalSourceDefinition&);
[[nodiscard]] std::vector<FlowStageBoundary> VerifyExceptionStageRecovery(RecoveryFlow&, TreeCheckBudget&,
    const FunctionTree* = nullptr, const LegacyFlowProjection* = nullptr, FlowDominanceCache* = nullptr,
    std::span<const FlowCloseFailureArrival> = {}, std::span<const FlowOptionalId<ExprId>> projected_reads = {});
void VerifyExceptionStageCounts(const RecoveryFlow&, TreeCheckBudget&);
}
#endif
