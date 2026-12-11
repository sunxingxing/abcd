// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_GUARDED_CATCH_VERIFICATION_H_
#define ABCD_SOURCE_GUARDED_CATCH_VERIFICATION_H_
#include "abcd/analysis/exception_throw_domain.h"
#include "tree_checks.h"

namespace abcd::source {
inline void VerifyGuardedCatchInput(const std::shared_ptr<const analysis::GuardedCatchEvidence>& input) {
  RequireTree(!input || input->HasOwnedInputs(), TreeStructureError::kOwnership);
}
}  // namespace abcd::source
#endif
