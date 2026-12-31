// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_SKIPPED_BRANCHES_H_
#define ABCD_ANALYSIS_SKIPPED_BRANCHES_H_

#include <optional>

#include "abcd/abc/method_body.h"

namespace abcd::analysis {
// Requires a freshly decoded method. Retain PCs, site indices, live state
// and all live operations when normalizing jumps over unsupported branches
// or isolated unreachable loops. With a checked local and frame size, also
// bypass constant dispatch through an otherwise unread private local and
// discard entry snapshots only when every reload is dead on its arm.
// A split loop entry appends a straight-line copy at fresh working PCs.
// All existing PCs and indices remain stable.
void ProjectSkippedBranches(abc::MethodBody& body, std::uint32_t locals = 0, std::uint64_t frame = 0);
// Borrowed bodies stay immutable. No copy is made unless a projection is proved.
[[nodiscard]] std::optional<abc::MethodBody> CopyWithSkippedBranches(
    const abc::MethodBody& body, std::uint32_t locals = 0, std::uint64_t frame = 0);
}  // namespace abcd::analysis
#endif
