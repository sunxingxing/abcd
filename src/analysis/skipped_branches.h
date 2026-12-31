// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_SKIPPED_BRANCHES_H_
#define ABCD_ANALYSIS_SKIPPED_BRANCHES_H_

#include <optional>

#include "abcd/abc/method_body.h"

namespace abcd::analysis {
// Requires a freshly decoded method. Retain PCs, site indices, register state
// and all live operations when normalizing jumps over unsupported branches
// or isolated unreachable loops.
void ProjectSkippedBranches(abc::MethodBody& body);
// Borrowed bodies stay immutable. No copy is made unless a projection is proved.
[[nodiscard]] std::optional<abc::MethodBody> CopyWithSkippedBranches(const abc::MethodBody& body);
}  // namespace abcd::analysis
#endif
