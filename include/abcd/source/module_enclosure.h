// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_MODULE_ENCLOSURE_H_
#define ABCD_SOURCE_MODULE_ENCLOSURE_H_

#include "abcd/source/module_imports.h"
#include "abcd/source/record_module_context.h"
#include "abcd/source/source_tree.h"

namespace abcd::source {
struct GlobalScope;
struct ModuleBindingNames;
struct ModuleStorePlan;
enum class ModuleEnclosureError : std::uint8_t {
  kIdentity, kMissingModule, kName, kDuplicate, kBinding, kShadowed,
  kResourceLimit, kWorkLimit, kFileChanged, kMetadata, kContract, kModuleKind, kRequestPhases
};
enum class ModuleRole : std::uint8_t { kReader, kInitializer };
struct ModuleDestination { std::uint64_t work; };

// Native ESM import inventory, not a promise that imports are initialized.
// Emit this exact prelude in the destination record. Native reads preserve TDZ
// and live bindings; local module slots require a separate declaration proof.
// File lifetime/input fingerprint are caller-owned, as for RecordModuleContext.
class ModuleEnclosure {
 public:
  ModuleEnclosure(ModuleEnclosure&&) noexcept = default;
  ModuleEnclosure& operator=(ModuleEnclosure&&) noexcept = default;
  // The record initializer can take the same resolved slot names on success.
  // Their allocation has already been charged to this build.
  [[nodiscard]] static std::variant<ModuleEnclosure, ModuleEnclosureError> Build(
      const corpus::AbcFile& file, const abc::Header& header,
      const RecordModuleContext& context, RouteInputIdentity identity,
      ModuleOwnerId owner, ModuleBindingNames* names = nullptr);
  const ModuleStorePlan* Stores() const { return stores_.get(); }
  const RecordModuleContext& Context() const { return context_; }
  const RouteInputIdentity& Identity() const { return identity_; }
  ModuleOwnerId Owner() const { return owner_; }
  std::span<const std::string> Names() const { return names_; }
  // The first names and loadings correspond to these exact regular bindings.
  // The immutable module context keeps this borrowed table alive.
  std::span<const abc::ModuleImport> RegularImports() const { return regular_imports_; }
  std::span<const NameEvidence> Evidence() const { return evidence_; }
  bool HasLazy() const { return has_lazy_; }
  bool Shared() const { return storage_ == ModuleStorage::kShared; }
  ModuleStorage Storage() const { return storage_; }
  std::span<const analysis::ModuleLoading> Loadings() const { return loadings_; }
  std::span<const std::string_view> SortedNames() const { return sorted_; }
  std::size_t AllocatedBytes() const { return allocated_bytes_; }
  [[nodiscard]] ModuleImportResult WriteImports(const corpus::AbcFile& file,
      const abc::Header& header, std::ostream& output) const;

 private:
  ModuleEnclosure(RecordModuleContext context, RouteInputIdentity identity,
      ModuleOwnerId owner, std::span<const abc::ModuleImport> regular_imports)
      : context_(std::move(context)), identity_(identity), owner_(owner), regular_imports_(regular_imports) {}
  friend class RecordStoreProjection;
  std::shared_ptr<const ModuleStorePlan> stores_;
  RecordModuleContext context_;
  RouteInputIdentity identity_;
  ModuleOwnerId owner_;
  std::span<const abc::ModuleImport> regular_imports_;
  std::vector<std::string> names_;
  std::vector<NameEvidence> evidence_;
  std::vector<analysis::ModuleLoading> loadings_;
  bool has_lazy_ = false;
  ModuleStorage storage_ = ModuleStorage::kUnproved;
  // Views point into the moved vector buffer. Copying this owner is forbidden.
  std::vector<std::string_view> sorted_;
  std::size_t allocated_bytes_ = 0;
};
// Recheck actual aliases and complete intervening lexical bindings at every
// publication. Local read aliases additionally require GlobalScope's record
// declaration premise. Mutable child references additionally need the separately
// verified callable-entry initialization/write proof; never early initialization.
// The initializer role additionally admits its own mutable local declarations;
// callers must establish their original first-store and slot/name correspondence.
// It never grants that role to nested functions.
// Input tree must already have passed shared scope validation.
[[nodiscard]] std::variant<ModuleDestination, ModuleEnclosureError> VerifyModuleDestination(
    const FunctionTree& tree, abc::EntityOffset record, const GlobalScope* scope, ModuleRole role = ModuleRole::kReader);
}  // namespace abcd::source
#endif
