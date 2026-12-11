// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PARAMETER_RECOVERY_H_
#define ABCD_SOURCE_PARAMETER_RECOVERY_H_
#include "default_signature.h"
#include "recovery_flow.h"
namespace abcd::source {
struct ParameterFlowBoundary {
  std::optional<FlowPoint> start, commit;
};
// A formal can start with an argument test, an invocation allocation, or its
// binding commit. All default checks use the same invocation boundaries.
std::vector<ParameterFlowBoundary> IndexParameterFlow(
    const FunctionTree&, const RecoveryFlow&, TreeCheckBudget&);
void VerifyParameterEntry(const RecoveryFlow&, FlowPoint argument, TreeCheckBudget&);
std::variant<DefaultSignatureProof, DefaultSignatureError> RetainParameterDefaults(
    const DefaultBody&, const FunctionTree&, TreeFlow&, const DefaultSignatureContext&,
    analysis::SemanticBudget);
void BuildParameterExpressionPorts(const FunctionTree&, RecoveryFlow&,
                                   TreeCheckBudget&);
void VerifyParameterExpressionFlow(const FunctionTree&, const RecoveryFlow&,
                                   TreeCheckBudget&);
// Recompute immutable input and actual signature before every recovery trial.
void VerifyParameterDefaultInput(const FunctionTree&, const OriginalParameterDefaults&, TreeCheckBudget&);
void VerifyParameterDefaultFlow(const FunctionTree&, const RecoveryFlow&, TreeCheckBudget&);
}
#endif
