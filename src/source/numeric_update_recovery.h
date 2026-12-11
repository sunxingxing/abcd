// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_NUMERIC_UPDATE_RECOVERY_H_
#define ABCD_SOURCE_NUMERIC_UPDATE_RECOVERY_H_
namespace abcd::source {
struct FunctionTree;
struct RecoveryFlow;
class TreeCheckBudget;
// Every current read of a paired update's new-value scratch must follow its
// successful writeback, on all completion paths, including catches/cleanup.
void VerifyNumericUpdateRecovery(const FunctionTree&, const RecoveryFlow&, TreeCheckBudget&);
}
#endif
