// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_COMMONJS_TREE_H_
#define ABCD_SOURCE_COMMONJS_TREE_H_

#include "abcd/source/record_source.h"

namespace abcd::source {
// The merged record entry receives the pinned VM's CommonJS arguments. The
// host owns module resolution, the cache and the initial exports object.
RecordSourceResult BuildCommonJsTree(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::RecordInfo&, const RecordModuleContext&, abc::MethodPosition,
    RouteInputIdentity, const abc::MethodLookup&,
    const analysis::MethodRoleIndex&, const analysis::FunctionCreationSites*,
    const analysis::ClassMethodSites*, const HostOperationBindings*, RecordSourceMode);
}  // namespace abcd::source
#endif
