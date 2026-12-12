// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_OBJECT_CONSTANTS_H_
#define ABCD_SOURCE_OBJECT_CONSTANTS_H_

#include "tree_constants.h"

namespace abcd::source {
// Appends typed primitive object properties and dense array elements to the same constant arenas.
// Failure discards the partially constructed TreeConstants.
[[nodiscard]] std::variant<std::monostate, TreeConstantError, abc::MetadataError>
ResolveObjectConstants(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, abc::EntityOffset method,
    const analysis::ValueProgram& graph, TreeConstants& constants,
    std::span<const SignatureConstant> signature = {});
}  // namespace abcd::source
#endif
