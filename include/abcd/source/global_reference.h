// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_GLOBAL_REFERENCE_H_
#define ABCD_SOURCE_GLOBAL_REFERENCE_H_

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include "abcd/source/iterator_host.h"
#include "abcd/source/source_contract.h"

namespace abcd::analysis {
enum class GlobalOp;
}
namespace abcd::source {
class ModuleEnclosure;
class RecordCloseFrames;
class RecordModuleContext;
class ScriptScopeProof;
struct SendableModuleBinding;
enum class NameEvidence : std::uint8_t;
// Embedding-host trust boundary, not evidence inferred from a name or ABC.
// Host supplies an initialized immutable lexical binding to this ABC realm's
// original global object, visible for the generated code's entire lifetime.
// The borrowed name must remain stable during synchronous source emission.
struct HostRealmBinding {
  std::u16string_view name;
};
// Host-proven immutable lexical binding to this ABC realm's original Symbol
// constructor. The public Symbol property is not this capability, even under V2.
struct HostSymbolBinding {
  std::u16string_view name;
};
enum class ArgumentSnapshotAbi : std::uint8_t { kV7CurrentSlots };
// Immutable lexical factory binding. Called with (unexposed native arguments,
// dense declared-slot array). For each actual argument it copies the current
// slot if declared, otherwise the original tail. It returns a fresh v7
// JSArguments object with exact realm prototype/iterator/thrower descriptors.
// It must not mutate, retain or expose either input, invoke user code, or throw
// except resource exhaustion excluded by the source contract. No ABC inference
// or arbitrary CLI name can certify this embedding-host capability.
struct HostArgumentSnapshotBinding {
  std::u16string_view name;
  ArgumentSnapshotAbi abi;
};
struct GlobalScope {
  // Caller-proven complete ASCII outer source bindings, sorted by byte name;
  // non-ASCII names cannot collide with admitted ASCII global references.
  // Excludes imports owned by import_names/module_enclosure, which are indexed
  // separately; includes intervening wrappers that could shadow those imports.
  // Build once per record, never rescan per method.
  std::span<const std::string_view> enclosing_bindings;
  // Filled by the class emitter for its generated inner class expression.
  std::string_view class_binding;
  // Named function expressions bind their own name inside the body.
  std::string_view self_binding{};
  // Source formal names, sorted by byte name for O(log P) collision checks.
  std::span<const std::string_view> parameter_bindings{};
  const HostRealmBinding* realm_binding = nullptr;
  // Record-owned plan, borrowed through synchronous descendant emission.
  // Empty slot names retain the generated importedN spelling.
  std::span<const std::string> import_bindings{};
  std::span<const std::string_view> import_names{};
  const HostSymbolBinding* symbol_binding = nullptr;
  const HostArgumentSnapshotBinding* argument_snapshot_binding = nullptr;
  // Exact native ESM prelude for this destination. Borrowed names alone cannot
  // certify module owner/slot correspondence. Rechecked at tree publication.
  const ModuleEnclosure* module_enclosure = nullptr;
  // Record adapter proves these native let declarations from actual first
  // module stores. Indexed after the enclosure imports; reads remain live/TDZ.
  // No declaration premise is supplied for detached class/function output.
  std::span<const std::u16string> module_local_names{};
  // Empty retains the historical metadata premise; otherwise exactly one
  // evidence entry per declaration, including checked anonymous wire bindings.
  std::span<const NameEvidence> module_local_evidence{};
  // Native record lexical layer, separate from intervening wrappers. Local
  // module aliases refer into this layer; free globals must still avoid it.
  std::span<const std::string_view> record_bindings{};
  // Actual non-module entry/namespace certificate, borrowed by descendants.
  // A script marker or a language flag alone cannot authorize global stores.
  const ScriptScopeProof* script_scope = nullptr;
  FamilySourceDestination family_destination = FamilySourceDestination::kUnspecified;
  const HostIteratorBindings* iterator_bindings = nullptr;
  const HostReceiverCallBinding* receiver_call_binding = nullptr;
  const HostConstructApplyBinding* construct_apply_binding = nullptr;
  // Borrowed exclusively by this record's synchronous source passes.
  const RecordCloseFrames* close_frames = nullptr;
  // Physical Sendable module slots, indexed separately from ESM slots. A
  // populated slot names a candidate in the record's native lexical layer.
  std::span<const SendableModuleBinding> sendable_module_bindings{};
  // Borrow the non-ESM record's physical owner while preparing descendant
  // bodies. `script_scope` independently seals script declarations and uses.
  const RecordModuleContext* record_context = nullptr;
  // Sorted method offsets in this record only. Borrowed during family import.
  std::span<const std::uint32_t> replay_iterator_methods{};
  std::span<const std::uint32_t> saved_receiver_methods{};
  std::span<const std::pair<std::uint32_t, std::uint32_t>> guarded_stores{};
};

struct RealmBindingView {
  RealmBindingOrigin origin;
  std::u16string_view name;
};
// Syntax/contract selection only. Callers must separately check actual lexical
// ancestry and the complete destination; this does not prove non-shadowing.
[[nodiscard]] std::optional<RealmBindingView> ResolveRealmBinding(
    const GlobalScope* scope);
[[nodiscard]] std::optional<std::u16string_view> ResolveSymbolBinding(const GlobalScope* scope);
[[nodiscard]] std::optional<std::u16string_view> ResolveArgumentSnapshotBinding(const GlobalScope* scope);
[[nodiscard]] std::optional<std::u16string_view> ResolveIteratorBinding(
    const GlobalScope* scope, IteratorHostOperation operation);
[[nodiscard]] bool IsIteratorBindingName(const GlobalScope* scope, std::u16string_view name);
[[nodiscard]] std::optional<std::u16string_view> ResolveHostOperation(
    const GlobalScope* scope, HostOperation operation);
[[nodiscard]] bool IsHostOperationName(const GlobalScope* scope, std::u16string_view name);
[[nodiscard]] HostOperationSet AvailableHostOperations(const GlobalScope* scope);

[[nodiscard]] std::string_view ImportBinding(const GlobalScope* scope,
                                             std::size_t slot);
[[nodiscard]] bool ShadowsImport(std::string_view name, const GlobalScope& scope);

// Source spelling for the decoded access. The tree validators separately
// check active and enclosing bindings.
[[nodiscard]] bool IsGlobalNameIdentifier(std::u16string_view name, analysis::GlobalOp operation);

// A free identifier reaches the v7 global record/object only if the generated
// module/class wrapper cannot shadow it. Non-ASCII and strict-reserved names
// stay unsupported until source identifier handling proves their equivalence.
[[nodiscard]] bool AllowsGlobalReference(std::u16string_view name,
                                         GlobalScope scope);
}  // namespace abcd::source
#endif  // ABCD_SOURCE_GLOBAL_REFERENCE_H_
