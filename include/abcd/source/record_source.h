// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RECORD_SOURCE_H_
#define ABCD_SOURCE_RECORD_SOURCE_H_
#include "abcd/source/method_limits.h"

#include "abcd/source/record_module_context.h"
#include "abcd/analysis/method_roles.h"
#include "abcd/analysis/function_creation_sites.h"
#include "abcd/analysis/class_method_sites.h"
#include "abcd/source/record_program.h"
#include "abcd/source/printed_source.h"
#include "abcd/source/iterator_host.h"
#include "abcd/source/source_route.h"

namespace abcd::source {
struct RecordPrintDiagnostics {
  std::size_t reservation=0, printer_scratch=0, available=0;
  std::size_t counted_bytes=0, counted_peak=0;
  std::size_t methods=0, expressions=0, statements=0, operations=0, anchors=0;
  bool reached_print=false, count_complete=false;
  std::optional<TreePrintFailure> count_failure;
};
// A binding draft infers declaration placement pending native-frame proof.
// Only the verified route may return a complete record.
enum class RecordSourceMode : std::uint8_t { kVerified, kBindingDraft };
// Select whether to assemble the record-level diagnostic source maps.
enum class RecordPositionOutput : std::uint8_t { kInclude, kOmit };
// Result of the value-tree record route: printed source, a typed record-level
// failure, or a typed route refusal from a recovery stage.
using RecordSourceResult = std::variant<PrintedSource, RecordProgramFailure, RouteRefusal>;
// Value-tree record source: the single production route. The record entry
// checks merged record flags and the unique func_main_0 entry, then builds the
// FunctionTree family for the whole record. Unsupported input is a typed
// failure or RouteRefusal; there is no alternative writer to fall back to.
// Context proves same-file module ownership. Metadata/lookup/roles/context are
// caller-owned; budget covers decoded body, exports and analysis. Output has
// its separate allowance. The caller must stage publication and recheck file.
// Creation indexes are built once per file and borrowed across records; a
// record containing classes or created functions requires them.
// The optional host bindings are borrowed from an embedding that guarantees
// the specified immutable lexical capabilities at the destination. The
// result owns the names it actually uses.
[[nodiscard]] RecordSourceResult BuildRecordSource(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const abc::RecordInfo& record, const RecordModuleContext& context,
    const analysis::MethodRoleIndex& roles,
    const RouteInputIdentity& identity,
    const analysis::FunctionCreationSites* functions = nullptr,
    const analysis::ClassMethodSites* classes = nullptr,
    RecordPrintDiagnostics* diagnostics = nullptr,
    SlowMethodObserver slow_method = nullptr,
    const HostOperationBindings* host = nullptr,
    RecordSourceMode mode = RecordSourceMode::kVerified,
    RecordPositionOutput positions = RecordPositionOutput::kInclude);
}  // namespace abcd::source
#endif
