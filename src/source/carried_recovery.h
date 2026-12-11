// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CARRIED_RECOVERY_H_
#define ABCD_SOURCE_CARRIED_RECOVERY_H_

#include "expression_observation.h"

namespace abcd::source {
struct OriginalFlow;
class TreeCheckBudget;
enum class CarriedRecoveryKind : std::uint8_t {
  kOrdinary, kStateRead, kPendingRead, kPayload, kWrapper,
  kStore, kRestore, kSeed, kGuard, kTdz,
};
struct CarriedRecoveryIndex {
  std::vector<CarriedRecoveryKind> expressions;
  std::vector<std::uint8_t> bindings, statements, opaque_values;
  // The execution occurrence for each raw read/store. The syntax root can
  // also wrap a read, assignment or composed guard.
  std::vector<std::optional<ExprId>> actions;
  [[nodiscard]] CarriedRecoveryKind Kind(ExprId expression) const;
};

[[nodiscard]] SourceEffects CarriedRecoveryEffects(CarriedRecoveryKind);
// Only the exact uses of a private wrapper may receive reduced effects. This
// rechecks the retained syntax at both correspondence and projection time.
[[nodiscard]] CarriedRecoveryIndex IndexCarriedRecovery(const FunctionTree&,
    const OriginalFlow&, TreeCheckBudget&);
}  // namespace abcd::source
#endif
