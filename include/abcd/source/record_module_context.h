// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RECORD_MODULE_CONTEXT_H_
#define ABCD_SOURCE_RECORD_MODULE_CONTEXT_H_

#include "abcd/analysis/module_load.h"

#include <memory>
#include <utility>
#include <variant>

#include "abcd/abc/module_info.h"
#include "abcd/abc/record_attributes.h"

namespace abcd::source {

struct RecordModuleTable;

enum class ModuleStorage : std::uint8_t { kUnproved, kShared, kIsolated };

enum class RecordModuleError {
  kBundleOwnership,
  kCommonJs,
  kResourceLimit
};
struct RecordModuleFailure {
  std::variant<RecordModuleError, abc::AttributeFailure, abc::ModuleFailure>
      reason;
};

// The default Bundle entry is selected once per file. Translators use the
// bare entry name across local records, so conflicting entries cannot safely
// lend the same file-level scope to several physical records.
class BundleSourceEntry {
 public:
  [[nodiscard]] static BundleSourceEntry Find(const abc::MetadataIndex& index);

  const abc::MetadataIndex* index() const { return index_; }
  std::optional<abc::EntityOffset> owner() const { return owner_; }
  bool ambiguous() const { return ambiguous_; }

 private:
  explicit BundleSourceEntry(const abc::MetadataIndex& index) : index_(&index) {}

  const abc::MetadataIndex* index_;
  std::optional<abc::EntityOffset> owner_;
  bool ambiguous_ = false;
};

// Shares the module table for one record. The returned handle keeps that table
// alive across deferred work, but the borrowed AbcFile still needs an owner in
// the task. File identity and indexed method owner must both match.
class RecordModuleContext {
 public:
  bool AmbientStore(std::size_t slot) const { return slot < ambient_count_; }
  abc::EntityOffset record() const { return record_; }
  // Immutable same-owner attributes, including absent versus false shared.
  // Holding these facts does not admit shared source or certify initialization.
  const abc::RecordAttributes* Attributes(const corpus::AbcFile& file, abc::EntityOffset owner) const {
    return &file == file_ && owner == record_ ? &attributes_ : nullptr;
  }
  // Same-file ordinary synchronous module metadata only. This is not a
  // no-reentry, resource-failure or capture-initialization certificate.
  bool OrdinarySynchronous(const corpus::AbcFile& file, abc::EntityOffset owner) const {
    return &file == file_ && owner == record_ && module_ && ordinary_synchronous_;
  }
  // A Sendable head can belong to either synchronous module domain.
  // This only qualifies the owner. Individual stores still need dominance,
  // single initialization and record-wide reader/writer checks.
  bool SupportsSendableSlots(const corpus::AbcFile& file, abc::EntityOffset owner) const {
    if (OrdinarySynchronous(file, owner)) return true;
    return Storage(file, owner) == ModuleStorage::kShared &&
        !attributes_.top_level_await.value_or(false);
  }
  // Runtime storage of the existing same-owner ESM. Source publication
  // still verifies the shared directive and the module's other attributes.
  ModuleStorage Storage(const corpus::AbcFile& file, abc::EntityOffset owner) const {
    const auto* attributes = Attributes(file, owner);
    if (!attributes || !module_ || !attributes->shared.has_value() ||
        attributes->common_js.value_or(false) || attributes->json_content) return ModuleStorage::kUnproved;
    return *attributes->shared ? ModuleStorage::kShared : ModuleStorage::kIsolated;
  }
  analysis::ModuleReadPolicy ExternalReadPolicy(const corpus::AbcFile& file, abc::EntityOffset owner) const {
    const auto* attributes = Attributes(file, owner);
    // Shared ESM also has ordinary eager named reads. Only those reads
    // may acquire a source TDZ check in approximate output. Sendable and
    // lazy accesses still require their own evidence (IsEagerExternalValue).
    return attributes && module_ && HasImports() && !attributes->common_js.value_or(false) &&
        !attributes->json_content ? analysis::ModuleReadPolicy::kApproximateExternal
                                  : analysis::ModuleReadPolicy::kExact;
  }
  bool GlobalScriptOwner(const corpus::AbcFile& file, abc::EntityOffset owner) const {
    const auto* attributes = Attributes(file, owner);
    return attributes && !module_ && !attributes->module && !attributes->common_js.value_or(false) &&
        !attributes->shared.value_or(false) && !attributes->top_level_await.value_or(false) &&
        !attributes->json_content;
  }
  bool CommonJsOwner(const corpus::AbcFile& file, abc::EntityOffset owner) const {
    const auto* attributes = Attributes(file, owner);
    return attributes && !module_ && !attributes->module && attributes->common_js.value_or(false) &&
        !attributes->shared.value_or(false) && !attributes->top_level_await.value_or(false) &&
        !attributes->json_content;
  }
  std::shared_ptr<const abc::ModuleInfo> ForOwner(
      const corpus::AbcFile& file, abc::EntityOffset owner) const;

 private:
  friend class RecordModuleNames;
  friend class RecordStoreProjection;
  // A record-only projection. Never use this as a proof of initialization.
  std::size_t ambient_count_ = 0;
  bool HasImports() const;
  friend std::variant<RecordModuleContext, RecordModuleFailure>
  ReadRecordModuleContext(const corpus::AbcFile&, const abc::Header&,
                          const abc::MetadataIndex&, const abc::RecordInfo&,
                          abc::FilePackaging,
                          const BundleSourceEntry*, abc::BundleDescriptor);
  RecordModuleContext(const corpus::AbcFile& file, abc::EntityOffset record,
                      std::shared_ptr<const RecordModuleTable> module, bool ordinary_synchronous = false,
                      abc::RecordAttributes attributes = {})
      : file_(&file), record_(record), module_(std::move(module)), ordinary_synchronous_(ordinary_synchronous), attributes_(attributes) {}
  const corpus::AbcFile* file_;
  abc::EntityOffset record_;
  std::shared_ptr<const RecordModuleTable> module_;
  bool ordinary_synchronous_ = false;
  abc::RecordAttributes attributes_;
};
using RecordModuleResult =
    std::variant<RecordModuleContext, RecordModuleFailure>;

// Merged records own their module fields. A Bundle lends file-level attributes
// only to the proved default entry owner. Supply a previously selected entry
// when iterating records. A local file path is not a runtime descriptor.
[[nodiscard]] RecordModuleResult ReadRecordModuleContext(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::RecordInfo& record,
    abc::FilePackaging packaging,
    const BundleSourceEntry* bundle_entry = nullptr,
    abc::BundleDescriptor descriptor = {});

}  // namespace abcd::source

#endif  // ABCD_SOURCE_RECORD_MODULE_CONTEXT_H_
