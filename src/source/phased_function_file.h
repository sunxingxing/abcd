// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASED_FUNCTION_FILE_H_
#define ABCD_SOURCE_PHASED_FUNCTION_FILE_H_
#include <algorithm>

#include "phased_body.h"
#include "protocol_rebase.h"
#include "phased_parameter_defaults.h"
#include "../analysis/guarded_reads.h"
#include "function_input.h"
#include "guarded_stores.h"
#include "abcd/analysis/exception_locals.h"
#include "abcd/source/async_completion.h"
#include "abcd/source/generator_failure.h"
#include "module_capture_prefix.h"
#include "sendable_module_binding.h"

namespace abcd::source {
struct DerivedFramePlan;
class ClassSelfOrder;
class ClassPrivateInstallation;
struct ClassPrivateInstallations;
class EnvironmentCleanup;
class ClassCreator;
enum class PhasedFileError : std::uint8_t {
  kIdentity, kMethod, kFrame, kChanged, kResourceLimit, kWorkLimit, kInitializer
};
using PhasedFileFailure = std::variant<PhasedFileError, abc::MetadataError,
    abc::FrameError, abc::BodyFailure, PhasedMethodError, analysis::ExceptionLocalFailure, FunctionEmitError, PhasedInputFailure, PhasedFlowFailure, PhasedModuleFailure, PhasedImportFailure, PhasedControlFailure, analysis::GuardedReadError, GuardedStoreError, AsyncCompletionFailure, ConcurrentFailure, ProtocolRebaseError, PhasedParameterError, GeneratorCompletionFailure>;
// Family-owned premise for one synchronous ESM Sendable environment. Ordinary
// functions and verified Sendable creations share the original head reference
// in both shared and isolated modules. Binding and elision need separate proof.
struct SendableModuleSlots {
  struct Census {
    struct Readers {
      bool observed = false;
      std::optional<abc::EntityOffset> sole_reader;
      void Observe(abc::EntityOffset method) {
        if (!observed) sole_reader = method;
        else if (sole_reader != method) sole_reader.reset();
        observed = true;
      }
    };
    std::vector<Readers> slots;
    std::vector<abc::MethodPosition> methods;
    // Slot initialization dominates every observation of a synchronous
    // ordinary module. The unique writes carry verified Sendable functions.
    std::vector<analysis::LexicalSlot> initialized_functions;
    std::shared_ptr<const SendableFunctionStorage> functions;
  };
  RouteInputIdentity identity;
  abc::EntityOffset record;
  std::uint16_t count;
  bool class_storage;
  std::shared_ptr<const Census> readers;
  bool Reads(abc::MethodPosition method) const {
    return readers && std::binary_search(readers->methods.begin(), readers->methods.end(), method);
  }
  bool operator==(const SendableModuleSlots&) const = default;
};
// File-backed conditional method input, NOT a prepared source family. The
// immutable heap owner keeps working body, phase analyses and capture scopes
// together across moves/vector growth. Views never point into a moved envelope.
// Async completion normalization retains the decoded body for debug names and
// original PCs in the common value/tree origins. Body() is the working view.
// Same unchanged file/header/index/hash/occurrence are caller prerequisites.
// Context and optional binding are borrowed during Read only, never retained.
class FilePhasedFunction {
 public:
  FilePhasedFunction(FilePhasedFunction&&) noexcept;
  FilePhasedFunction& operator=(FilePhasedFunction&&) noexcept;
  ~FilePhasedFunction();
  [[nodiscard]] static std::variant<FilePhasedFunction, PhasedFileFailure> Read(
      const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
      const FunctionContext& context,
      const PhasedModuleBinding* modules = nullptr, InputCaptureMode mode = InputCaptureMode::kClosed, const ParentModuleInput* parent_modules = nullptr,
      const InheritedModuleInput* inherited = nullptr,
      analysis::EnvironmentCarryMode carry = analysis::EnvironmentCarryMode::kReject,
      IteratorSurface iterator_surface = IteratorSurface::kNative,
      LexicalBindingMode lexical_bindings = LexicalBindingMode::kStrict,
      const SendableModuleSlots* sendable_slots = nullptr,
      analysis::EntryFrameCount entry_frames = {}, std::uint32_t instruction_count_hint = 0,
      std::span<const analysis::PrivateFieldSite> private_fields = {},
      const ClassPrivateInstallation* private_class = nullptr, const abc::MethodLookup* lookup = nullptr,
      bool private_creator = false);
  std::variant<std::uint64_t, ForOfPlacementFailure> RetryIteratorContinuation(
      const TreeCensusFailure&);
  std::variant<std::uint64_t, ExceptionControlError> RetryLexicalScope(
      LexicalScopeDemand);
  const abc::MethodBody& Body() const;
  const abc::MethodBody& OriginalBody() const;
  const DerivedFramePlan* DerivedFrame() const;
  const PhasedCaptureGap* CaptureGap() const;
  std::shared_ptr<const PhasedOmissionRefusal> OmissionRefusal() const;
  void RecordCloseSlotRange(FrameSlotRangeEvidence);
  // Canonical output of this file input's concurrent normalizer, before value
  // import. No view is published after a rewrite of that instruction stream.
  std::span<const analysis::SemanticInstruction> ConcurrentProjection() const;
  std::shared_ptr<const ClassPrivateInstallations> private_installations;
  std::shared_ptr<const EnvironmentCleanup> private_proof;
  const PhasedBody& Phases() const;
  ExceptionTreeInput TreeInput() const;
  std::shared_ptr<const PhasedParameterDefaults> ParameterDefaults() const;
  const analysis::ExceptionLocals& Locals() const;
  const SendableModuleInitialization* SendableInitialization() const;
  std::variant<std::uint64_t, ModulePrefixError> QualifyCapturePrefixes(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const abc::MethodLookup&, const abc::MethodInfo&, const RecordModuleContext*);
  void QualifyLocalFrameCaptures(const ClassCreator&, analysis::OpId creation);
  std::span<const CaptureUse> RetainedCaptures() const;
  const analysis::GuardedReads& GuardedReads() const;
  const GuardedStores& GuardedWrites() const;
  std::span<const analysis::InstructionId> Children() const;
  InputCaptureMode Mode() const;
  std::span<const CaptureUse> Captures() const;
  std::span<const InputCaptureAccess> CaptureAccesses() const;
  bool MatchesOwner(const FunctionContext& context) const;
  analysis::ModuleDomain ModuleDomain() const;
  std::optional<SendableDirective> SendableFunction() const;
  // Read for the record's module entry (no creation site); it owns its
  // record's bindings and proves its own local-load premises.
  bool IsModuleEntry() const;
  bool MatchesModuleCreation(const FunctionInput&, analysis::InstructionId) const;
  std::span<const InputModuleRead> InitializedModuleReads() const;
  const ModuleSlotSet& EntryModules() const;
  // Slots initialized before the creation at this flow instruction; the entry
  // set when the instruction is not a recorded creation.
  const ModuleSlotSet& InitializedModulesBefore(analysis::InstructionId creation) const;
  std::optional<InheritedModuleInput> ModuleInputBefore(analysis::InstructionId creation) const;
  const ClassSelfOrder* SelfOrder() const;
  void SetSelfOrder(ClassSelfOrder order);
  std::span<const std::shared_ptr<ClassSelfDeferred>> ClassSelf() const;
  std::vector<std::shared_ptr<ClassSelfDeferred>>& ClassSelf();
  abc::EntityOffset Record() const;
 private:
  struct Storage;
  explicit FilePhasedFunction(std::unique_ptr<Storage> storage);
  std::unique_ptr<Storage> storage_;
};
[[nodiscard]] std::variant<std::uint64_t, FunctionInputError> VerifyInitializedModuleReads(
    const FunctionInput&, analysis::InstructionId, const FilePhasedFunction&);
}  // namespace abcd::source
#endif
