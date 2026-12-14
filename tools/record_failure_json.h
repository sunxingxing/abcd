// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TOOLS_RECORD_FAILURE_JSON_H_
#define ABCD_TOOLS_RECORD_FAILURE_JSON_H_

#include <nlohmann/json.hpp>

#include "abcd/source/record_source.h"
#include "abcd/source/record_module_context.h"

namespace abcd::structure { struct SourceDetails; }
namespace abcd::tools {
// Manifest (schema 2) fields for a record whose value-tree route produced no
// source. The explicit source_failure_domain names the typed failure family;
// it never exposes a result-variant index whose meaning changes with the
// variant layout. PrintedSource is not a failure and writes nothing.
//   route_refusal:  source_failure {class, reason[, pc], causes, causes_truncated}
//   record_program: source_error (RecordProgramError), source_pc,
//                   source_causes, source_causes_truncated
// causes are typed {domain, value} entries, outermost stage first; the last
// entry is the leaf used for capability (Pareto) aggregation.
void DescribeRecordFailure(const source::RecordSourceResult& result,
                           nlohmann::json& record);
void DescribeModuleContextFailure(const source::RecordModuleFailure&, nlohmann::json&);
void WriteRecordSpan(std::ostream&, const source::GeneratedSpan&,
                     std::optional<abc::EntityOffset> method = {},
                     const structure::SourceDetails* details = nullptr);
void WriteRecordMethodSpans(std::ostream&, std::span<const source::MethodGeneratedSpan>,
                           std::optional<abc::EntityOffset> method = {},
                     const structure::SourceDetails* details = nullptr);
void WriteExportDiagnostic(const nlohmann::json& value);
void ReportSlowMethod(abc::EntityOffset, std::chrono::milliseconds);
[[nodiscard]] bool RecordFailureIsFatal(const source::RecordSourceResult& result,
                                        bool process_fault);
}  // namespace abcd::tools

#endif  // ABCD_TOOLS_RECORD_FAILURE_JSON_H_
