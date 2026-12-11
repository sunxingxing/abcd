// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ENVIRONMENT_RENEWAL_BINDING_H_
#define ABCD_SOURCE_ENVIRONMENT_RENEWAL_BINDING_H_
#include "abcd/analysis/environment_renewal.h"
#include "cell_plan.h"
#include "tree_checks.h"
namespace abcd::source {
struct OriginalFlow;
void VerifyRenewalBindings(const FunctionTree&, const OriginalFlow&,
                           TreeCheckBudget&);
void VerifyRenewalInput(const analysis::ValueProgram&, TreeCheckBudget&);
// Early cell/evaluation stages can consume the sealed carried topology. Final
// binding/source checks continue to require source renewal evidence.
void VerifyRenewalTopologyInput(const analysis::ValueProgram&, TreeCheckBudget&);
// Rebind a retained snapshot or restore to its original frame transfer.
[[nodiscard]] analysis::EnvironmentRenewalRole CarriedTransferRole(
    const analysis::ValueProgram&, analysis::OpId);
[[nodiscard]] bool IsCarriedRestoreOperand(const analysis::ValueProgram&,
    analysis::OpId, const analysis::OperandUse&);
}  // namespace abcd::source
#endif
