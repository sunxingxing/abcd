// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_MODULE_BINDING_NAME_H_
#define ABCD_SOURCE_MODULE_BINDING_NAME_H_

#include <string_view>
#include <memory>

#include "abcd/abc/module_info.h"
#include "abcd/analysis/semantic_ir.h"
#include "abcd/source/source_tree.h"

namespace abcd::source {
inline constexpr std::string_view kLocalModulePrefix = "local";
// v7 es2panda/parser/module/sourceTextModuleRecord.h DEFAULT_LOCAL_NAME.
// This is a validated wire boundary, never an emitted identifier or semantic tag.
inline constexpr std::u16string_view kAnonymousDefaultLocal = u"*default*";
struct ModuleBindingNames {
  std::vector<std::u16string> imports; // Regular, then namespace VM slots.
  std::vector<NameEvidence> import_evidence;
  std::vector<std::u16string> locals; // Original adjacent-name VM slot order.
  std::vector<NameEvidence> evidence;
  std::vector<std::size_t> rows; // local-export row -> local VM slot.
};
enum class ModuleBindingNameError : std::uint8_t { kName, kResourceLimit, kWorkLimit };
using ModuleBindingNameFailure = std::variant<ModuleBindingNameError, abc::MetadataError>;
class RecordModuleContext;
using SharedBindingNames = std::shared_ptr<const ModuleBindingNames>;
using SharedLocalSlots = std::shared_ptr<const std::vector<abc::EntityOffset>>;
class RecordModuleNames {
 public:
  // Original wire entities in VM slot order. This does not resolve
  // imports, synthesize aliases, or check the source identifier contract.
  static SharedLocalSlots LocalSlots(const RecordModuleContext&, const corpus::AbcFile&,
                                     const abc::Header&, const abc::ModuleInfo&);
  // Copies of a record context share one immutable inventory. Slot numbering
  // remains tied to the original module table, even for deferred work.
  static std::variant<SharedBindingNames, ModuleBindingNameFailure> Get(
      const RecordModuleContext&, const corpus::AbcFile&, const abc::Header&);
};
// Derive the same slot spelling for record stores and nested reads from the
// complete metadata inventory. Keep each valid identifier on one VM slot,
// preferring local declarations. Conflicts and non-source names receive
// disjoint aliases. Renaming a named slot preserves its declaration form. Guards
// still compare original wire names before this adapter is consulted.
[[nodiscard]] std::variant<ModuleBindingNames, ModuleBindingNameFailure> ResolveModuleBindingNames(
    const corpus::AbcFile& file, const abc::Header& header, const abc::ModuleInfo& module);
}  // namespace abcd::source
#endif
