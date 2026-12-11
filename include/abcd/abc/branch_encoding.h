// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ABC_BRANCH_ENCODING_H_
#define ABCD_ABC_BRANCH_ENCODING_H_

#include "abcd/abc/instruction.h"

namespace abcd::abc {
// A different displacement leaves all non-target operands and branch
// semantics unchanged. A failure preserves the original instruction.
[[nodiscard]] bool SetRelativeBranchOffset(DecodedInstruction&, std::int64_t displacement);

// The next wider encoding of the same pinned ISA signature in this profile.
// Preserves each non-target operand and the currently encoded displacement.
[[nodiscard]] std::optional<DecodedInstruction> WidenRelativeBranch(
    const DecodedInstruction&, ProfileId);
}  // namespace abcd::abc

#endif  // ABCD_ABC_BRANCH_ENCODING_H_
