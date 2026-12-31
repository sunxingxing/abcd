// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_LOCAL_IMPORT_BRANCH_H_
#define ABCD_SOURCE_LOCAL_IMPORT_BRANCH_H_

#include "abcd/source/method_context.h"
#include "abcd/source/record_module_context.h"

namespace abcd::source {
// Only for V10 after a failed environment join or an irreducible graph.
// A successful change requires a local-resolution assumption on the source.
[[nodiscard]] bool ProjectLocalImportBranch(abc::MethodBody&, const MethodConstants&,
    const RecordModuleContext&, const abc::FrameLayout&);
}  // namespace abcd::source
#endif
