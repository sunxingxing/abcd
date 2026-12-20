// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SRC_ABC_DEBUG_FILE_CHANGES_H_
#define ABCD_SRC_ABC_DEBUG_FILE_CHANGES_H_
#include "abcd/abc/debug_scopes.h"

namespace abcd::abc::detail {
// Naming consumes locals and the terminal state. Decode and validate all
// position changes, but do not materialize a line table for this projection.
[[nodiscard]] DebugScopeResult ReadDebugLocals(const corpus::AbcFile&, const Header&,
    const DebugInfo&, std::uint32_t code_bytes);

// Consumes retired capacity only. Validate the complete program before any
// filename is observed, including when consecutive methods share an offset.
[[nodiscard]] DebugScopeResult ReadFileChanges(const corpus::AbcFile&, const Header&,
    const DebugInfo&, std::uint32_t code_bytes, std::vector<DebugPosition> retired);
}  // namespace abcd::abc::detail
#endif
