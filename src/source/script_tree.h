// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SCRIPT_TREE_H_
#define ABCD_SOURCE_SCRIPT_TREE_H_
#include "record_tree.h"
namespace abcd::source {
// Separate script entry: no ModuleEnclosure, imports, exports or module cells.
RecordSourceResult BuildScriptTree(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    abc::EntityOffset, std::span<const abc::MethodInfo>, const RecordModuleContext&, abc::MethodPosition,
    RouteInputIdentity, const abc::MethodLookup&,
    const analysis::MethodRoleIndex&, const analysis::FunctionCreationSites*,
    const analysis::ClassMethodSites*, const HostOperationBindings*);
}  // namespace abcd::source
#endif
