// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_DEBUG_NAMES_H_
#define ABCD_SOURCE_DEBUG_NAMES_H_
#include "function_syntax.h"
#include "parameter_names.h"

namespace abcd::source {
// Name already materialized values only. Ranges never introduce declarations.
std::optional<abc::MetadataError> ResolveDebugNames(
    const corpus::AbcFile&, const abc::Header&, const abc::FrameLayout&,
    const abc::MethodBody&, const analysis::ValueProgram&, const abc::DebugScopes&,
    std::vector<std::u16string>&, std::vector<ValueNameSyntax>&);
}
#endif
