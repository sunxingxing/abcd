// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FUNCTION_INPUT_H_
#define ABCD_SOURCE_FUNCTION_INPUT_H_

#include <bit>

#include "abcd/source/source_route.h"
#include "abcd/source/record_module_context.h"
#include "capture_plan.h"
#include "function_context.h"
#include "module_slot_set.h"
#include "abcd/analysis/module_initialization.h"

namespace abcd::source {
struct ParentModuleInput;
struct InheritedModuleInput;
enum class InputCaptureMode : std::uint8_t { kClosed, kConditional };
enum class FunctionInputError : std::uint8_t {
  kMode, kCapture, kResourceLimit, kWorkLimit, kOwner, kModuleOwner
};
struct FunctionInputFailure {
  std::variant<analysis::SemanticFailure, analysis::SemanticProofFailure, FunctionInputError> cause;
  std::optional<abc::EntityOffset> method;
  std::optional<abc::CodeOffset> working_pc;
};
struct InputCaptureAccess {
  analysis::InstructionId instruction;
  analysis::LocalAccessKind kind;
};
struct EntryModuleStore {
  analysis::ModuleSlot slot;
  analysis::InstructionId instruction;
};
struct InputModuleRead {
  analysis::InstructionId instruction;
  analysis::ModuleSlot slot;
  abc::EntityOffset creator;
  abc::CodeOffset creation_pc;
  // A direct parent entry store, or an inherited entry-set premise. Absence
  // never denotes a fake InstructionId in the immediate parent.
  std::optional<analysis::InstructionId> store;
};
// Same-body input IR and proof cannot be mixed or mutated after construction.
// Conditional mode records premises, NOT an unconditional input/source receipt.
// Captures includes reads AND writes, in instruction order, without deduping
// occurrences. A write-only capture also requires a valid initialized source
// binding at its parent creation; it is not an invented declaration in child.
// Optional owner must already be resolved from the exact creation occurrence.
// It is checked before analysis and retained as an immutable stamp. Supported
// initialized callable owners grant an explicit frame-receiver premise, never
// an ABI-slot inference. Source publication rechecks the original owner.
class FunctionInput {
 public:
  FunctionInput(FunctionInput&&) noexcept = default;
  FunctionInput& operator=(FunctionInput&&) noexcept = default;
  [[nodiscard]] static std::variant<FunctionInput, FunctionInputFailure> Build(
      RouteInputIdentity identity, abc::EntityOffset method, abc::EntityOffset record,
      const abc::MethodBody& body, const abc::FrameLayout& frame,
      InputCaptureMode mode, analysis::SemanticBudget budget = {},
      const FunctionContext* owner = nullptr, const ParentModuleInput* modules = nullptr,
      analysis::GlobalReadValues globals = analysis::GlobalReadValues::kUnknown,
      const InheritedModuleInput* inherited = nullptr,
      std::span<const analysis::PrivateFieldSite> private_fields = {},
      analysis::ModuleReadPolicy module_reads = analysis::ModuleReadPolicy::kExact,
      ModuleStorage module_storage = ModuleStorage::kUnproved);
  bool HasOwner() const { return owner_.has_value(); }
  analysis::ModuleDomain ModuleDomain() const {
    return owner_ ? owner_->module_domain : analysis::ModuleDomain::kOrdinary;
  }
  bool MatchesOwner(const FunctionContext& owner) const;
  std::optional<SendableDirective> SendableFunction() const {
    return owner_ ? owner_->SendableFunction(method_) : std::nullopt;
  }
  const RouteInputIdentity& Identity() const { return identity_; }
  abc::EntityOffset Method() const { return method_; }
  abc::EntityOffset Record() const { return record_; }
  InputCaptureMode Mode() const { return mode_; }
  const analysis::SemanticMethod& Input() const { return input_; }
  const analysis::SemanticProof& Proof() const { return proof_; }
  std::span<const CaptureUse> Captures() const { return captures_; }
  std::span<const InputCaptureAccess> CaptureAccesses() const { return accesses_; }
  std::span<const InputModuleRead> InitializedModuleReads() const { return modules_; }
  // Legacy direct-entry store backlinks are optional evidence only. The
  // initialized state at each actual creation instead uses whole normal CFG
  // sparse SSA, Boolean meet and persistent dominator snapshots. Branches and
  // loops preserve definite initialization without copying all slots per child.
  std::optional<analysis::InstructionId> ModuleStoreBefore(
      analysis::ModuleSlot slot, analysis::InstructionId creation) const;
  ModuleSlotSet InitializedModulesBefore(analysis::InstructionId creation) const;
  bool HasInheritedModules() const { return !entry_modules_.Empty(); }
  const ModuleSlotSet& EntryModules() const { return entry_modules_; }
  bool MatchesModuleCreation(const FunctionInput& parent, analysis::InstructionId creation) const;
  // Same typed creation check for normal/phased children, before input build.
  bool IsCreatorOf(const FunctionContext&, abc::EntityOffset child_record, analysis::InstructionId) const;
  std::uint64_t ModuleInitializationWork() const {
    return std::bit_width(module_creations_.size()) + 1;
  }
  // All unpreserved callable/class/buffer sites, not just DEFINEFUNC.
  // Complete transitive child validation must discharge these separately.
  std::span<const analysis::InstructionId> Children() const { return proof_.locals.capture_barriers; }
  std::size_t AllocatedBytes() const { return allocated_bytes_; }
 private:
  // The file reader can admit private installations only while it still owns
  // the unchanged instructions and their original cleanup proof.
  friend struct FunctionInputAccess;
  static std::variant<FunctionInput, FunctionInputFailure> BuildInput(
      RouteInputIdentity, abc::EntityOffset method, abc::EntityOffset record,
      const abc::MethodBody&, const abc::FrameLayout&, InputCaptureMode,
      analysis::SemanticBudget, const FunctionContext*, const ParentModuleInput*,
      analysis::GlobalReadValues, const InheritedModuleInput*,
      std::span<const analysis::PrivateFieldSite>, std::span<const analysis::PrivateInstallationSite>,
      analysis::ModuleReadPolicy, ModuleStorage);
  // Snapshot only validated occurrence context. No public setter may attach an
  // owner after domain verification. Class properties distinguish same-PC uses.
  friend struct InheritedModuleInput;
  FunctionInput(RouteInputIdentity identity, abc::EntityOffset method,
      abc::EntityOffset record, InputCaptureMode mode,
      analysis::SemanticMethod&& input, analysis::SemanticProof&& proof,
      std::vector<CaptureUse>&& captures, std::vector<InputCaptureAccess>&& accesses,
      std::size_t allocated_bytes, std::optional<FunctionOccurrence> owner,
      std::vector<EntryModuleStore>&& stores, std::vector<InputModuleRead>&& modules,
      ModuleSlotSet entry_modules, std::vector<analysis::ModuleStateSnapshot>&& creations);
  RouteInputIdentity identity_;
  abc::EntityOffset method_;
  abc::EntityOffset record_;
  InputCaptureMode mode_ = InputCaptureMode::kClosed;
  analysis::SemanticMethod input_;
  analysis::SemanticProof proof_;
  std::vector<CaptureUse> captures_;
  std::vector<InputCaptureAccess> accesses_;
  std::size_t allocated_bytes_ = 0;
  std::optional<FunctionOccurrence> owner_;
  std::vector<EntryModuleStore> module_stores_;
  // Conditional owner premises. Original store/read/creation identities are
  // retained for independent family publication; input admission is no receipt.
  std::vector<InputModuleRead> modules_;
  ModuleSlotSet entry_modules_;
  std::vector<analysis::ModuleStateSnapshot> module_creations_;
  friend std::variant<std::uint64_t, FunctionInputError> VerifyInitializedModuleReads(
      const FunctionInput&, analysis::InstructionId, const FunctionInput&, analysis::SemanticBudget);
};
// Borrowed only while reading the immediate child. Never retain a pointer to a
// family member across vector growth. FunctionInput validates the genuine
// occurrence context, same record/file identity and original creation opcode.
struct ParentModuleInput {
  const FunctionInput& parent;
  analysis::InstructionId creation;
};
// A phased creator passes its verified slot set before this creation, including
// inherited slots. Premises carry no store backlink. Lexical capture mode is
// independent of either kind of module premise.
struct InheritedModuleInput {
  const ModuleSlotSet& slots;
  RouteInputIdentity identity;
  abc::EntityOffset record, creator;
  abc::CodeOffset pc;
  bool Matches(const FunctionContext& owner, abc::EntityOffset record) const;
  // The original creator method and creation PC of an owner context.
  static std::pair<abc::EntityOffset, abc::CodeOffset> Origin(const FunctionContext& owner);
};
// Independent family edge check before publication. A root needs its actual
// external creation edge supplied by the class adapter. Rechecks the persistent
// prefix identity and original local reads/stores; never grants value snapshots.
std::variant<std::uint64_t, FunctionInputError> VerifyInitializedModuleReads(
    const FunctionInput& parent, analysis::InstructionId creation,
    const FunctionInput& child, analysis::SemanticBudget budget = {});
// Phased-parent edge: the child's entry set equals the verified slot set at
// the parent creation and every premise names that occurrence.
std::variant<std::uint64_t, FunctionInputError> VerifyInheritedModuleReads(
    const ModuleSlotSet& parent_entry, abc::EntityOffset creator, abc::CodeOffset pc,
    const ModuleSlotSet& child_entry, std::span<const InputModuleRead> premises,
    analysis::SemanticBudget budget = {});
enum class InputBindingError : std::uint8_t { kIdentity, kTarget, kMode };
using InputBindingResult = std::variant<CapturePlan, CaptureFailure, InputBindingError>;
// The unchanged index and genuine BindCreation result belong to these inputs'
// file identity. Resolves every DIRECT child capture; descendants remain the
// child's Children obligations. Success does not authorize scalarization,
// erase closure-write premises, close an SCC, or certify executable child AST.
[[nodiscard]] InputBindingResult BindFunctionInputs(
    const abc::MetadataIndex& index, const FunctionInput& parent,
    analysis::InstructionId site, const analysis::CreationBinding& creation,
    const FunctionInput& child, analysis::SemanticBudget budget = {});
}  // namespace abcd::source
#endif
