// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_MODULE_READS_H_
#define ABCD_SOURCE_MODULE_READS_H_

#include "abcd/analysis/value_ir.h"
#include "abcd/abc/module_info.h"
#include "abcd/abc/profile_capabilities.h"
#include "abcd/source/source_contract.h"
#include "abcd/source/record_module_context.h"

namespace abcd::source {
// Keep the encoded load domain. For a shared ESM, GenerateSendableFuncModule
// retains the real SourceTextModule. Both local opcodes read its same slot
// without evaluating a wrapper. Historical isolate-heap files separately
// retain the frontend's original ordinary opcode at their target API.
constexpr bool MatchesModuleReadOwner(abc::ProfileId profile, analysis::ModuleDomain owner,
    analysis::ModuleSpace space, analysis::ModuleDomain read,
    ModuleStorage storage = ModuleStorage::kUnproved) {
  return owner == read || (owner == analysis::ModuleDomain::kSendable &&
      read == analysis::ModuleDomain::kOrdinary && space == analysis::ModuleSpace::kLocal &&
      (storage == ModuleStorage::kShared || abc::CapabilitiesOf(profile).legacy_sendable_local_reads));
}
// GetCurrentModule resolves an existing module. A recompiled Sendable
// local load may additionally instantiate it. Keep this assumption distinct
// from exact domain compatibility, even for the same exported slot.
constexpr bool AssumesInitializedModule(abc::ProfileId profile, analysis::ModuleDomain owner,
    analysis::ModuleSpace space, analysis::ModuleDomain read, ModuleStorage storage) {
  return storage == ModuleStorage::kIsolated &&
      (profile == abc::ProfileId::kDynamic1301 || profile == abc::ProfileId::kDynamic2400) &&
      owner == analysis::ModuleDomain::kSendable && read == analysis::ModuleDomain::kOrdinary &&
      space == analysis::ModuleSpace::kLocal;
}
constexpr bool CanProjectModuleRead(abc::ProfileId profile, analysis::ModuleDomain owner,
    analysis::ModuleSpace space, analysis::ModuleDomain read, ModuleStorage storage) {
  return MatchesModuleReadOwner(profile, owner, space, read, storage) ||
      AssumesInitializedModule(profile, owner, space, read, storage);
}
// A legacy ordinary function can encode an eager Sendable import. Both
// runtime accessors consult the function's module environment. For an
// indexed binding, only the ordinary accessor checks for hot replacement.
// This is never an exact owner match. Publication must recheck a regular
// import, its guard and the record's isolated storage and report the premise.
constexpr bool StableImportCandidate(abc::ProfileId profile, SourceContract contract,
    analysis::ModuleDomain owner, analysis::ModuleDomain read, analysis::ModuleLoading loading) {
  return contract == SourceContract::kLanguageSourceV10 && profile == abc::ProfileId::kDynamic1206 &&
      owner == analysis::ModuleDomain::kOrdinary && read == analysis::ModuleDomain::kSendable &&
      loading == analysis::ModuleLoading::kOrdinary;
}
constexpr bool AssumesStableImport(abc::ProfileId profile, SourceContract contract,
    analysis::ModuleDomain owner, analysis::ModuleSpace space, analysis::ModuleDomain read,
    analysis::ModuleLoading loading, ModuleStorage storage) {
  return space == analysis::ModuleSpace::kExternal && storage == ModuleStorage::kIsolated &&
      StableImportCandidate(profile, contract, owner, read, loading);
}
struct ImportedModuleBinding {
  abc::ModuleRequestId request;
  abc::EntityOffset specifier;
  abc::EntityOffset local;
  abc::EntityOffset imported;
};
struct NamespaceModuleBinding {
  abc::ModuleRequestId request;
  abc::EntityOffset specifier;
  abc::EntityOffset local;
};
struct LocalModuleBinding { abc::EntityOffset local; };
using ModuleReadTarget = std::variant<ImportedModuleBinding,
    NamespaceModuleBinding, LocalModuleBinding>;
struct ModuleReadBinding {
  analysis::OpId operation;
  // Space+slot is the runtime identity. Equal local-name entities in different
  // nonadjacent groups must never coalesce these bindings.
  analysis::ValueModuleRead read;
  ModuleReadTarget target;
  // Binding slot within read.space. Equal to read.slot except for a
  // request_namespace read, whose slot is a request index; then this is the
  // appended external slot of its first namespace import entry.
  analysis::ModuleSlot binding_slot;
};
struct ModuleReads {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::vector<ModuleReadBinding> bindings; // Sorted by operation, not by name.
};
enum class ModuleReadError : std::uint8_t {
  kMissingModule, kSlot, kRequest, kResourceLimit, kWorkLimit, kContract, kRequestPhases, kBinding, kModuleKind
};
struct ModuleReadFailure {
  std::variant<ModuleReadError, abc::MetadataError> reason;
  std::optional<abc::CodeOffset> pc;
};
// Same-file decoded module and verified unchanged working IR are prerequisites.
// Resolves metadata identity only: no JS identifier, initialization, TDZ or
// dependency-evaluation proof. In particular, never remove a Hole guard here.
// Names remain file references. Adjacent equal local names share one VM slot;
// equal nonadjacent names do not. Supplied module/graph storage is caller-owned.
[[nodiscard]] std::variant<ModuleReads, ModuleReadFailure> ResolveModuleReads(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::ModuleInfo* module, const analysis::ValueProgram& graph, SourceContract contract = kSourceContract);
}  // namespace abcd::source
#endif
