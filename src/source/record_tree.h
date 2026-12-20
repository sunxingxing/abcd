// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RECORD_TREE_H_
#define ABCD_SOURCE_RECORD_TREE_H_
#include "record_context.h"
namespace abcd::source {
// Caller has checked the merged record flags and unique func_main_0 entry.
RecordSourceResult BuildRecordTree(const RecordContext&, abc::MethodPosition, RouteInputIdentity,
    const analysis::MethodRoleIndex&, const analysis::FunctionCreationSites*, const analysis::ClassMethodSites*, const HostOperationBindings* = nullptr,
    RecordSourceMode = RecordSourceMode::kVerified, RecordPositionOutput = RecordPositionOutput::kInclude);
}
#endif
