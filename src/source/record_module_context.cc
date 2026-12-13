// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/record_module_context.h"

#include "module_binding_name.h"
#include "record_module_reads.h"
#include <mutex>
#include <algorithm>
#include <new>
#include <span>

#include "abcd/corpus/abc_file.h"

namespace abcd::source {
struct RecordModuleTable {
  RecordModuleTable(abc::ModuleInfo info, const abc::Header& header)
      : module(std::move(info)), version(header.version), profile(header.profile) {}
  abc::ModuleInfo module;
  abc::AbcVersion version;
  abc::ProfileId profile;
  mutable std::once_flag ready;
  mutable ModuleBindingNames names;
  mutable std::once_flag slots_ready;
  mutable std::vector<abc::EntityOffset> local_slots;
};

bool RecordModuleContext::HasImports() const {
  return !module_->module.imports.empty();
}

std::shared_ptr<const abc::ModuleInfo> RecordModuleContext::ForOwner(
    const corpus::AbcFile& file, abc::EntityOffset owner) const {
  if (&file != file_ || owner != record_ || !module_) return {};
  return {module_, &module_->module};
}

SharedLocalSlots RecordModuleNames::LocalSlots(const RecordModuleContext& context,
    const corpus::AbcFile& file, const abc::Header& header, const abc::ModuleInfo& module) {
  const auto& table = context.module_;
  if (!table || context.file_ != &file || &table->module != &module ||
      header.kind != abc::AbcKind::kDynamic || !std::holds_alternative<abc::DynamicLayout>(header.layout) ||
      table->version != header.version || table->profile != header.profile)
    throw abc::MetadataError::kReference;
  if (header.file_size != file.Size() || file.CheckReadConsistency())
    throw abc::MetadataError::kFileChanged;
  std::call_once(table->slots_ready, [&] {
    auto slots = DecodeLocalSlots(file, header, module);
    if (file.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    table->local_slots = std::move(slots);
  });
  return {table, &table->local_slots};
}

std::variant<SharedBindingNames, ModuleBindingNameFailure> RecordModuleNames::Get(
    const RecordModuleContext& context, const corpus::AbcFile& file, const abc::Header& header) {
  const auto& table = context.module_;
  if (!table || context.file_ != &file || header.kind != abc::AbcKind::kDynamic ||
      !std::holds_alternative<abc::DynamicLayout>(header.layout) ||
      table->version != header.version || table->profile != header.profile)
    return ModuleBindingNameFailure{abc::MetadataError::kReference};
  if (header.file_size != file.Size() || file.CheckReadConsistency())
    return ModuleBindingNameFailure{abc::MetadataError::kFileChanged};
  try {
    // Publish successes only. A transient allocation/read failure cannot
    // poison a second independent consumer of the module.
    std::call_once(table->ready, [&] {
      auto result = ResolveModuleBindingNames(file, header, table->module);
      if (const auto* failure = std::get_if<ModuleBindingNameFailure>(&result)) throw *failure;
      table->names = std::get<ModuleBindingNames>(std::move(result));
    });
    if (file.CheckReadConsistency())
      return ModuleBindingNameFailure{abc::MetadataError::kFileChanged};
    return SharedBindingNames{table, &table->names};
  } catch (const ModuleBindingNameFailure& failure) {
    return failure;
  }
}

BundleSourceEntry BundleSourceEntry::Find(const abc::MetadataIndex& index) {
  BundleSourceEntry entry(index);
  for (const auto& method : index.methods) {
    if (method.name != abc::kDefaultEntryMethod) continue;
    if (!method.code || entry.owner_) {
      entry.owner_.reset();
      entry.ambiguous_ = true;
      break;
    }
    entry.owner_ = method.owner_offset;
  }
  return entry;
}

RecordModuleResult ReadRecordModuleContext(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::RecordInfo& record,
    abc::FilePackaging packaging,
    const BundleSourceEntry* bundle_entry,
    abc::BundleDescriptor descriptor) {
  abc::AttributeResult parsed;
  switch (packaging) {
    case abc::FilePackaging::kMerged:
      parsed = abc::ReadMergedRecordAttributes(file, header, index, record);
      break;
    case abc::FilePackaging::kBundle: {
      const auto current = bundle_entry ? std::nullopt : std::optional{BundleSourceEntry::Find(index)};
      const auto& entry = bundle_entry ? *bundle_entry : *current;
      if (entry.index() != &index || record.first_method > index.methods.size() ||
          record.method_count > index.methods.size() - record.first_method)
        return RecordModuleFailure{RecordModuleError::kBundleOwnership};
      if (entry.owner() != record.offset) {
        if (entry.ambiguous()) {
          const auto methods = std::span(index.methods).subspan(record.first_method, record.method_count);
          if (std::ranges::any_of(methods, [](const auto& method) { return method.name == abc::kDefaultEntryMethod; }))
            return RecordModuleFailure{RecordModuleError::kBundleOwnership};
        }
        if (file.Size() != header.file_size || file.CheckUnchanged())
          return RecordModuleFailure{abc::AttributeFailure{abc::AttributeError::kFileChanged, record.offset, {}}};
        // Auxiliary records do not inherit the entry's module or flags.
        return RecordModuleContext(file, record.offset, {});
      }
      parsed = abc::ReadBundleRecordAttributes(file, header, index, descriptor);
      break;
    }
  }
  if (const auto* failure = std::get_if<abc::AttributeFailure>(&parsed))
    return RecordModuleFailure{*failure};
  const auto& attributes = std::get<abc::RecordAttributes>(parsed);
  if (attributes.common_js.value_or(false) && attributes.module)
    return RecordModuleFailure{RecordModuleError::kCommonJs};
  if (!attributes.module)
    return RecordModuleContext(file, record.offset, {}, false, attributes);
  auto decoded = abc::ReadModuleInfo(file, header, *attributes.module,
                                     attributes.request_phases);
  if (const auto* failure = std::get_if<abc::ModuleFailure>(&decoded))
    return RecordModuleFailure{*failure};
  try {
    return RecordModuleContext(
        file, record.offset,
        std::make_shared<const RecordModuleTable>(
            std::get<abc::ModuleInfo>(std::move(decoded)), header),
        !attributes.shared.value_or(false) && !attributes.top_level_await.value_or(false), attributes);
  } catch (const std::bad_alloc&) {
    return RecordModuleFailure{RecordModuleError::kResourceLimit};
  }
}
}  // namespace abcd::source
