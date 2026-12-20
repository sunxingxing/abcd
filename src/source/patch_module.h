// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PATCH_MODULE_H_
#define ABCD_SOURCE_PATCH_MODULE_H_
#include "record_context.h"
namespace abcd::source {
// A patch may omit both the normal module entry and unchanged target bodies.
// Only the patch-owned fragment is eligible, never a complete replacement module.
std::optional<PrintedSource> RecoverPatchModule(const RecordContext&, const RouteInputIdentity&);
}
#endif
