// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/module_exports.h"

#include <algorithm>
#include <new>
#include <numeric>
#include <stdexcept>


namespace abcd::source {
namespace {
bool Supported(abc::ProfileId profile) {
  switch (profile) {
    case abc::ProfileId::kDynamic9:
    case abc::ProfileId::kDynamic1102:
    case abc::ProfileId::kDynamic1202:
    case abc::ProfileId::kDynamic1206:
    case abc::ProfileId::kDynamic1301:
    case abc::ProfileId::kDynamic2400:
      return true;
    case abc::ProfileId::kUnknown:
    case abc::ProfileId::kStatic0107:
      return false;
  }
  return false;
}
}  // namespace

const ModuleExports::Alias* ModuleExports::Find(std::u16string_view exported) const {
  const auto found = std::lower_bound(by_name_.begin(), by_name_.end(), exported,
      [&](std::size_t row, std::u16string_view name) { return aliases_[row].exported < name; });
  if (found == by_name_.end() || aliases_[*found].exported != exported) return nullptr;
  return &aliases_[*found];
}

ModuleExportResult BuildModuleExports(const corpus::AbcFile& file,
                                      const abc::Header& header,
                                      const abc::ModuleInfo& module) {
  if (header.kind != abc::AbcKind::kDynamic || !Supported(header.profile))
    return ModuleExportError::kProfile;
  try {
    const auto count = module.local_exports.size();
    ModuleExports result;
    result.aliases_.reserve(count);
    auto& order = result.by_name_;
    order.resize(count);
    std::u16string previous;
    const auto read_name = [&](abc::EntityOffset offset) -> abc::StringResult {
      return abc::ReadStringEntity(file, header, offset);
    };
    for (const auto& entry : module.local_exports) {
      auto local = read_name(entry.local);
      if (const auto* error = std::get_if<abc::MetadataError>(&local))
        return *error;
      auto& name = std::get<std::u16string>(local);
      if (result.aliases_.empty() || name != previous) {
        if (result.slot_count_ > UINT16_MAX) return ModuleExportError::kSlot;
        ++result.slot_count_;
      }
      const auto slot = static_cast<std::uint16_t>(result.slot_count_ - 1);
      previous = std::move(name);
      auto exported = read_name(entry.exported);
      if (const auto* error = std::get_if<abc::MetadataError>(&exported))
        return *error;
      auto& alias = std::get<std::u16string>(exported);
      result.aliases_.push_back({{slot}, std::move(alias)});
    }
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
      return result.aliases_[a].exported < result.aliases_[b].exported;
    });
    for (std::size_t i = 1; i < order.size(); ++i)
      if (result.aliases_[order[i - 1]].exported ==
          result.aliases_[order[i]].exported)
        return ModuleExportError::kDuplicateExport;
    return result;
  } catch (const std::bad_alloc&) {
    return ModuleExportError::kResourceLimit;
  } catch (const std::length_error&) {
    return ModuleExportError::kResourceLimit;
  }
}

}  // namespace abcd::source
