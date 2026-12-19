// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_STRUCTURE_RECORD_PATH_H_
#define ABCD_STRUCTURE_RECORD_PATH_H_

#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "abcd/abc/metadata_index.h"

namespace abcd::structure {
enum class SourcePathOrigin { kRecordDescriptor, kPackageIdentity, kBundleFileName };
struct RecordPath {
  std::string stem;
  SourcePathOrigin origin = SourcePathOrigin::kRecordDescriptor;
  // Validated embedded source identity, including when a repeated name
  // forced a descriptor fallback. Never dereference this as a host path.
  std::u16string embedded_file;
};
// Build only for records that actually emitted source, before cache storage.
[[nodiscard]] std::string SourceProvenance(const corpus::AbcFile& file, const abc::Header& header,
    const abc::RecordInfo& record, const RecordPath& path, std::u16string_view runtime_package);
enum class PathError {
  kDescriptor,
  kComponentLimit,
  kPathLimit,
  kCollision,
  kResourceLimit,
  kSourceEvidence
};
struct SourceDetails;
// Single-record inspection uses the same filename evidence as path planning,
// without assigning an output path or visiting unrelated records.
[[nodiscard]] std::optional<std::u16string> InspectSourceName(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::RecordInfo&, std::optional<abc::EntityOffset> bundle_owner, SourceDetails&);
// Deterministic relative ASCII path. Descriptor bytes are textual data, not
// host path authority. Entity suffix separates equal descriptors within a file.
[[nodiscard]] std::variant<RecordPath, PathError> PlanRecordPath(
    const abc::RecordInfo& record);
// Source stems follow descriptor components, not debug-sidecar paths. No
// guessed source root/extension. Reject case-folded collisions before writing;
// archive stems remain separately entity-qualified for diagnostic artifacts.
[[nodiscard]] std::variant<std::vector<RecordPath>, PathError>
PlanRecordSourcePaths(std::span<const abc::RecordInfo> records);
// Prefers unique ABC-embedded package filename identities under the pinned
// build-tool format. Multiple entry/version namespaces stay distinct; Unicode
// scalar filenames use reversible UTF-8 percent encoding. Unsupported
// identities retain descriptor paths. A shared exact package filename falls
// back to each descriptor if it can be published without collision. No
// sidecar input is read.
[[nodiscard]] std::variant<std::vector<RecordPath>, PathError>
PlanRecordSourcePaths(const corpus::AbcFile& file, const abc::Header& header,
                      const abc::MetadataIndex& index);
// Per-record form of the above (S3). The outer error is file-wide (allocation
// or container size failure); each record carries its own path or typed error: unreadable identity
// evidence (kSourceEvidence), encoding limits, or membership in a case-folded
// collision group (kCollision, every member). A record whose evidence failed
// is excluded from namespace qualification and never names a file. Whether a
// read failure is process-level is the caller's decision
// (corpus::AbcFile::ReadFailed). A proved Bundle entry may also use the
// basename of its unique embedded source filename.
using RecordSourcePath = std::variant<RecordPath, PathError>;
[[nodiscard]] std::variant<std::vector<RecordSourcePath>, PathError>
PlanRecordSourcePathSet(const corpus::AbcFile& file, const abc::Header& header,
                        const abc::MetadataIndex& index,
                        std::optional<abc::EntityOffset> bundle_owner = {});
// Only independent filename evidence is collected concurrently. Namespace
// qualification and failure reporting retain the original record order.
[[nodiscard]] std::variant<std::vector<RecordSourcePath>, PathError>
PlanRecordSourcePathSet(const corpus::AbcFile& file, const abc::Header& header,
                        const abc::MetadataIndex& index,
                        std::optional<abc::EntityOffset> bundle_owner, unsigned workers);
}  // namespace abcd::structure
#endif
