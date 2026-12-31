// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_STABLE_FRAME_CHILDREN_H_
#define ABCD_SOURCE_STABLE_FRAME_CHILDREN_H_

#include "abcd/abc/method_body.h"
#include "abcd/abc/method_lookup.h"

namespace abcd::source {
struct MethodConstants;
// The caller certifies the original parent's first allocation path and
// single, stable this store. Check all possible observers, including raw
// child handlers, in the same immutable file/index. No nested captures.
[[nodiscard]] std::variant<bool, abc::MetadataError, abc::BodyFailure>
VerifyStableFrameChildren(const MethodConstants&, const abc::MethodLookup&, const abc::MethodBody&);
}  // namespace abcd::source
#endif
