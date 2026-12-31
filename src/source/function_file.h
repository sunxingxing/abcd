// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FUNCTION_FILE_H_
#define ABCD_SOURCE_FUNCTION_FILE_H_

#include "instance_initialization.h"
#include "abcd/abc/method_attributes.h"
#include "abcd/abc/class_buffer.h"
#include <memory>

#include "abcd/source/record_module_context.h"
#include "class_self_order.h"
#include "cleanup_body.h"
#include "function_values.h"
#include "module_capture_prefix.h"
#include "module_reads.h"

namespace abcd::source {
struct ClassSelfDeferred;
struct BoundPrivateFieldUse {
  abc::CodeOffset creation;
  abc::EntityOffset method;
  abc::CodeOffset pc;
  std::uint16_t field;
  PrivateReceiver receiver;
  analysis::LexicalAddress address;
  std::optional<analysis::PrivateFieldAction> action;
  std::optional<analysis::PrivateMethodLoad> method_load = {};
};
// Keep the original constructor and initializer binding across entry recovery
// without retaining a second method body. Only the base route carries a call
// proof into the partial prefix.
class PrivateClassSignature {
 public:
  abc::CodeOffset ClassSite() const { return class_site_; }
  abc::MethodPosition Constructor() const { return constructor_; }
  const abc::FrameLayout& Frame() const { return frame_; }
  const analysis::ClassCreation& Creation() const { return creation_; }
  abc::EntityOffset ConstructorMethod() const { return target_; }
  const PrivateConstructorInitialization& Initializer() const { return initializer_; }
  bool Matches(RouteInputIdentity identity, abc::EntityOffset creator, abc::EntityOffset constructor) const {
    return identity_ == identity && creator_ == creator && target_ == constructor;
  }
 private:
  friend struct PrivateClassSignatureAccess;
  PrivateClassSignature() = default;
  RouteInputIdentity identity_;
  abc::EntityOffset creator_, target_;
  abc::CodeOffset class_site_;
  abc::MethodPosition constructor_;
  analysis::ClassCreation creation_;
  abc::FrameLayout frame_;
  PrivateConstructorInitialization initializer_;
};
enum class PrefixGapKind : std::uint8_t { kPrivateName, kCaptureSlot };
struct PrivateMethodSignature {
  abc::MethodPosition target;
  std::uint16_t ordinal;
  analysis::LexicalSlot slot;
  abc::ClassPlacement placement;
  abc::ClassMethodKind kind;
  abc::FunctionKind function;
  std::uint16_t length;
  abc::FrameLayout frame;
};
// One immutable table per installed class, shared by all its members.
struct PrivateTemplateTable {
  abc::MethodPosition initializer;
  analysis::CapturedDepth depth;
  std::vector<PrivateMethodSignature> methods;
};
[[nodiscard]] std::optional<PrivateFieldInitializationError> ProjectInstanceBrand(
    abc::MethodBody&, abc::ProfileId, const abc::FrameLayout&, const FunctionContext&,
    const ClassPrivateInstallation&);
struct RecordPrefixGap {
  abc::CodeOffset begin;
  abc::CodeOffset end;
  abc::CodeOffset failed_pc;
  std::optional<analysis::PrivateNameWindow> template_window;
  std::optional<std::size_t> verified_private_fields;
  std::optional<abc::CodeOffset> verified_private_initializer_call;
  std::vector<PrivateFieldDeclaration> private_field_declarations;
  bool private_slots_preserved_by_captures = false;
  bool private_slots_preserved_by_entry = false;
  // Checked original installation, with its slot window hidden from ordinary
  // entry and capture accesses. The truncated prefix has no such operation.
  std::optional<analysis::PrivateInstallationSite> private_installation;
  std::vector<BoundPrivateFieldUse> private_field_uses;
  std::optional<PrivateClassSignature> class_signature;
  std::vector<PrivateMethodSignature> private_methods;
  // The member itself ends at an original access outside its captured frame.
  // The working exit checks a prefix only and must never become source code.
  PrefixGapKind kind = PrefixGapKind::kPrivateName;
};
struct FileFunction {
  abc::MethodBody body;
  abc::FrameLayout frame;
  FunctionInput input;
  FunctionValues values;
  std::optional<ModuleReads> module_reads;
  std::optional<ModuleCapturePrefix> module_capture_prefix;
  // Record-entry evidence must not enlarge every method in a family.
  std::unique_ptr<CleanupBody> cleanup;
  std::optional<ClassSelfOrder> self_order;
  // Owned occurrence preparation, consumed only with the real creator tree.
  // It grants no source publication or initialized outer capture.
  std::vector<std::shared_ptr<ClassSelfDeferred>> class_self;
  std::unique_ptr<RecordPrefixGap> record_prefix_gap;
  // Bound to this function occurrence's graph, including for nested creators.
  std::shared_ptr<const ClassPrivateInstallations> private_installations;
  // Original CALLINIT after an observable but receiver-independent prefix.
  std::optional<abc::CodeOffset> delayed_instance_call;
};
enum class FunctionFileError : std::uint8_t {
  kIdentity, kMethod, kChanged, kResourceLimit, kPhasedReceiver
};
using FunctionFileFailure = std::variant<FunctionFileError, abc::BodyFailure,
    abc::MetadataError, abc::FrameError, FunctionInputFailure, FunctionValueFailure,
    ModuleReadFailure, CleanupFailure, InstanceInitializationError>;
// Discovery for one creator. The record loader can observe selection to
// retry its prefix route, while child functions require a complete proof.
struct PrivateEntryInput {
  abc::CodeOffset installation;
  PrivateClassSignature signature;
  analysis::PrivateNameWindow window;
};
// Owned by one verified record emission attempt. Only the root reader may
// publish the original allocation PC, and only alongside a successful draft.
struct EntryFrameAttempt {
  std::optional<abc::CodeOffset> allocation;
};
struct PrivateEntryAttempt {
  bool selected = false;
  std::vector<PrivateEntryInput> input;
};
enum class FunctionBodyMode : std::uint8_t {
  kOriginal, kCleanupEntry, kSelectReceiverPhase,
  kCleanupPrivateCreator,
  // Preserve all entry instructions with proved private installation premises.
  // The resulting values are a draft for class projection, never a receipt.
  kPrivateClassEntry
};
// Same unchanged file/header/index/identity, with a validated method position.
// Reads the ABI and body itself and retains original input alongside working
// values for creation/capture binding. No sidecars, receipts or source claims.
// An optional caller-owned record context resolves module accesses without
// repeating file packaging/record discovery for each family member. Its storage
// is caller-admitted. Absent context leaves module binding obligations open.
[[nodiscard]] std::variant<FileFunction, FunctionFileFailure> ReadFunctionValues(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    abc::MethodPosition method, RouteInputIdentity identity, InputCaptureMode mode, const RecordModuleContext* modules = nullptr,
    const FunctionContext* owner = nullptr, const ParentModuleInput* modules_input = nullptr,
    FunctionBodyMode body_mode = FunctionBodyMode::kOriginal,
    const InheritedModuleInput* inherited = nullptr, const abc::MethodLookup* lookup = nullptr,
    std::uint32_t instruction_count_hint = 0,
    std::span<const analysis::PrivateFieldSite> private_fields = {},
    PrivateEntryAttempt* private_entry = nullptr,
    const ClassPrivateInstallation* private_class = nullptr, EntryFrameAttempt* entry_frame = nullptr);
[[nodiscard]] std::variant<FileFunction, FunctionFileFailure> ReadFunctionCapturePrefix(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&, abc::MethodPosition,
    RouteInputIdentity, const RecordModuleContext*, const FunctionContext&,
    const ParentModuleInput*, const InheritedModuleInput*, const abc::MethodLookup&,
    std::uint32_t instruction_count_hint, const CaptureOccurrence&);
// A complete cleanup entry may pass these original class installation
// identities to evaluation. Ownership and effect placement are checked by the
// common class projection. No proof is minted for a truncated entry.
[[nodiscard]] std::variant<std::shared_ptr<const ClassPrivateInstallations>, ClassInitializerError>
ReadClassPrivateInstallations(const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const FileFunction&,
    std::span<const PrivateEntryInput> = {});
struct RetainedPrivateNames {
  CleanupBody original;
  std::vector<analysis::PrivateInstallationSite> sites;
};
std::optional<RetainedPrivateNames> PrepareRetainedPrivateNames(const corpus::AbcFile&, const abc::Header&,
    const abc::MetadataIndex&, const abc::MethodLookup&, const abc::MethodInfo&,
    const abc::MethodBody&, const abc::FrameLayout&);
class ClassCreator;
std::variant<std::shared_ptr<const ClassPrivateInstallations>, ClassInitializerError>
BindPrivateNames(const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const ClassCreator&, const abc::FrameLayout&, const CleanupBody&,
    std::span<const PrivateEntryInput>);
}  // namespace abcd::source
#endif
