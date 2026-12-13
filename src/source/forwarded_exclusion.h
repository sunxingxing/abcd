// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FORWARDED_EXCLUSION_H_
#define ABCD_SOURCE_FORWARDED_EXCLUSION_H_

#include "recovery_flow.h"

namespace abcd::source {
inline bool IsUnconditionalExceptionExclusion(const FlowOriginalFailure& route) {
  return std::holds_alternative<FlowExcludedResourceFailure>(route) ||
      std::holds_alternative<FlowExcludedArrayCursorFailure>(route) ||
      std::holds_alternative<FlowExcludedReceiverCheckFailure>(route) ||
      std::holds_alternative<FlowExcludedEnumerationTestFailure>(route) ||
      std::holds_alternative<FlowExcludedYieldReturnTestFailure>(route) ||
      std::holds_alternative<FlowExcludedCloseFailure>(route);
}

// A forwarded raw exit may already be proved impossible under the source
// contract. Preserve that proof at the resolved target instead of inventing
// an action for the removed guard or conversion.
inline bool RecoverForwardedExclusion(RecoveryFlow& flow, std::size_t exit,
                                      FlowPoint target) {
  auto& route = flow.original_exceptions[exit];
  if (route && IsUnconditionalExceptionExclusion(*route)) return true;
  const auto operation = flow.original->exceptional_exits[exit].op;
  const auto& raw = flow.original->operations[operation.value];
  if (raw.evidence.Read().number_identity) {
    const auto input = FindFlowOriginalNumberIdentity(flow, operation);
    RequireTree(input.has_value(), TreeStructureError::kOwnership);
    route = FlowExcludedNumberFailure{input->expression, input->input, target};
    return true;
  }
  if (!raw.evidence.Read().initialized_guard) return false;
  const auto input = FindFlowOriginalGuard(flow, operation);
  RequireTree(input && input->expression.value < flow.actions.size() &&
      flow.actions[input->expression.value], TreeStructureError::kOwnership);
  const auto& action = *flow.actions[input->expression.value];
  RequireTree(action.exceptions.thrown == target && !action.exceptions.finalizer,
      TreeStructureError::kOwnership);
  route = FlowExcludedGuardFailure{input->expression, input->entry, target};
  flow.original_exception_evaluations[exit] = action.before;
  return true;
}
}  // namespace abcd::source
#endif
