// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SHARED_CATCH_ENTRY_H_
#define ABCD_SOURCE_SHARED_CATCH_ENTRY_H_

#include "abcd/abc/method_body.h"

namespace abcd::source {
// After the V10 repeated receiver frame proof only. The caller retains the
// original decoded body and runs all phase proofs on the projected body.
// False leaves the working body unchanged.
[[nodiscard]] bool SplitSharedCatchEntries(abc::MethodBody& body);
}  // namespace abcd::source
#endif
