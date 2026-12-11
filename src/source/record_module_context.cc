// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/record_module_context.h"

#include <algorithm>
#include <new>
#include <span>

#include "abcd/corpus/abc_file.h"

namespace abcd::source {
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
    abc::FilePackaging packaging, RecordModuleBudget budget,
    const BundleSourceEntry* bundle_entry,
    abc::BundleDescriptor descriptor) {
  abc::AttributeResult parsed;
  switch (packaging) {
    case abc::FilePackaging::kMerged:
      parsed = abc::ReadMergedRecordAttributes(file, header, index, record, budget.names);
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
      parsed = abc::ReadBundleRecordAttributes(file, header, index, descriptor, budget.names);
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
                                     budget.module, attributes.request_phases);
  if (const auto* failure = std::get_if<abc::ModuleFailure>(&decoded))
    return RecordModuleFailure{*failure};
  try {
    return RecordModuleContext(
        file, record.offset,
        std::make_shared<const abc::ModuleInfo>(
            std::get<abc::ModuleInfo>(std::move(decoded))),
        !attributes.shared.value_or(false) && !attributes.top_level_await.value_or(false), attributes);
  } catch (const std::bad_alloc&) {
    return RecordModuleFailure{RecordModuleError::kResourceLimit};
  }
}
}  // namespace abcd::source
