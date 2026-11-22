#ifndef ABCD_SOURCE_EXCEPTION_STAGE_RECOVERY_H_
#define ABCD_SOURCE_EXCEPTION_STAGE_RECOVERY_H_
#include "recovery_flow.h"
namespace abcd::source {
[[nodiscard]] std::vector<FlowStageBoundary> VerifyExceptionStageRecovery(RecoveryFlow&, TreeCheckBudget&,
    const FunctionTree* = nullptr, const LegacyFlowProjection* = nullptr);
void VerifyExceptionStageCounts(const RecoveryFlow&, TreeCheckBudget&);
}
#endif
