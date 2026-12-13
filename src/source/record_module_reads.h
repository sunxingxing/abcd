// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RECORD_MODULE_READS_H_
#define ABCD_SOURCE_RECORD_MODULE_READS_H_

#include "module_reads.h"

namespace abcd::source {
// Preserve adjacent decoded-name equality and the first entity of each
// group. Throws MetadataError on a malformed local name.
std::vector<abc::EntityOffset> DecodeLocalSlots(
    const corpus::AbcFile&, const abc::Header&, const abc::ModuleInfo&);
[[nodiscard]] std::variant<ModuleReads, ModuleReadFailure> ResolveRecordModuleReads(
    const corpus::AbcFile&, const abc::Header&, const abc::ModuleInfo*,
    const analysis::ValueProgram&, SourceContract, const RecordModuleContext&);
}  // namespace abcd::source

#endif
