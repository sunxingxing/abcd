// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ABC_RECORD_ATTRIBUTES_H_
#define ABCD_ABC_RECORD_ATTRIBUTES_H_

#include "abcd/abc/string_entity.h"

namespace abcd::abc {

struct RecordAttributes {
  // Presence differs from false: the merged runtime uses field presence when
  // deciding which records to publish. Do not collapse these to default bools.
  std::optional<bool> common_js;
  std::optional<bool> shared;
  std::optional<bool> top_level_await;
  std::optional<EntityOffset> json_content;
  std::optional<EntityOffset> module;
  std::optional<EntityOffset> request_phases;
  // JSPandaFile::JSRecordInfo::npmPackageName, independent of imports.
  std::u16string package_name;
};
enum class AttributeError {
  kUnsupportedProfile,
  kFileChanged,
  kFieldRange,
  kOwnerMismatch,
  kName,
  kMissingValue,
  kTypeReference,
  kWideValue,
  kReference,
  kDescriptorRequired,
};
struct AttributeFailure {
  AttributeError kind;
  EntityOffset field;
  std::optional<MetadataError> metadata_error;
};
using AttributeResult = std::variant<RecordAttributes, AttributeFailure>;

enum class FilePackaging { kMerged, kBundle };
using PackagingResult = std::variant<FilePackaging, AttributeFailure>;

// Pinned JSPandaFile default entry name, used by PandaFileTranslator.
inline constexpr std::string_view kDefaultEntryMethod = "func_main_0";

// The pinned VM gives an unnamed normal buffer a decimal memory-hash descriptor.
struct AnonymousBundleBuffer {};
// Source-only hypothesis: the loader selects a module. All possible nonempty
// selections must agree. This supplies no evidence of actual loader ownership.
struct ConditionalBundleModule {};
using BundleDescriptor =
    std::variant<std::monostate, std::string_view, AnonymousBundleBuffer, ConditionalBundleModule>;

// An exact descriptor is the byte string passed to JSPandaFile. Inspection
// uses monostate for unknown descriptors. Callers establish bundle packaging.
[[nodiscard]] AttributeResult ReadBundleRecordAttributes(
    const corpus::AbcFile& file, const Header& header,
    const MetadataIndex& index, BundleDescriptor descriptor = {});

// Requires a local-field index from this immutable file. Mirrors the pinned
// CheckIsBundlePack name-presence rule, independent of values and path names.
[[nodiscard]] PackagingResult DetectFilePackaging(
    const corpus::AbcFile& file, const Header& header,
    const MetadataIndex& index);

// Merged-record field convention only. Does not discover file packaging or
// implement legacy unmerged special classes. Names are decoded one at a time;
// runtime-recognized duplicates overwrite in file order, as in the pinned VM.
[[nodiscard]] AttributeResult ReadMergedRecordAttributes(
    const corpus::AbcFile& file, const Header& header,
    const MetadataIndex& index, const RecordInfo& record);

}  // namespace abcd::abc
#endif  // ABCD_ABC_RECORD_ATTRIBUTES_H_
