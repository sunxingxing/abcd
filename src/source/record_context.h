// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_RECORD_CONTEXT_H_
#define ABCD_SOURCE_RECORD_CONTEXT_H_

#include "abcd/source/record_source.h"
#include "abcd/source/module_exports.h"
#include "abcd/abc/metadata_index.h"
#include "abcd/abc/method_lookup.h"
#include "abcd/abc/record_attributes.h"
#include <span>

namespace abcd::source {
// One synchronous record recovery. The ABC indexes and the module owner
// outlive all attempts; mutable local spellings and emission stay per attempt.
class RecordContext {
 public:
  RecordContext(const corpus::AbcFile& input, const abc::Header& parsed,
                const abc::MetadataIndex& metadata, const abc::MethodLookup& positions,
                const abc::RecordInfo& info, const RecordModuleContext& symbols)
      : file(input), header(parsed), index(metadata), lookup(positions), record(info),
        context(symbols), attributes(symbols.Attributes(input, info.offset)),
        module(symbols.ForOwner(input, info.offset)) {
    if (info.first_method > index.methods.size() ||
        info.method_count > index.methods.size() - info.first_method) return;
    methods = std::span(index.methods).subspan(info.first_method, info.method_count);
    for (const auto& method : methods) {
      if (method.owner_offset != record.offset) invalid_ = true;
      if (method.name != abc::kDefaultEntryMethod) continue;
      if (entry_) invalid_ = true;
      entry_ = &method;
    }
  }
  // Selection asks only for existence. Malformed or duplicate entries must
  // reach the normal typed failure path, not become skipped script records.
  bool HasEntry() const { return entry_ != nullptr; }
  std::optional<abc::MethodPosition> Entry() const {
    if (invalid_ || !entry_ || !entry_->code) return {};
    return lookup.Find(entry_->offset);
  }
  const corpus::AbcFile& file;
  const abc::Header& header;
  const abc::MetadataIndex& index;
  const abc::MethodLookup& lookup;
  const abc::RecordInfo& record;
  const RecordModuleContext& context;
  const abc::RecordAttributes* const attributes;
  const std::shared_ptr<const abc::ModuleInfo> module;
  std::span<const abc::MethodInfo> methods;

 private:
  const abc::MethodInfo* entry_ = nullptr;
  bool invalid_ = false;
};

[[nodiscard]] RecordSourceResult RecoverRecord(
    const RecordContext&, const analysis::MethodRoleIndex&, const RouteInputIdentity&,
    const analysis::FunctionCreationSites*, const analysis::ClassMethodSites*, SlowMethodObserver,
    const HostOperationBindings*, RecordSourceMode, RecordPositionOutput);
}  // namespace abcd::source
#endif
