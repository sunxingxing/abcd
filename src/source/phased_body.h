// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASED_BODY_H_
#define ABCD_SOURCE_PHASED_BODY_H_

#include <algorithm>
#include <span>
#include "abcd/analysis/environment_renewal.h"
#include "abcd/analysis/exception_modules.h"
#include "abcd/source/exception_region_failure.h"
#include "array_pattern_replay.h"
#include "class_creator.h"
#include "completion_ports.h"
#include "iterator_continuation.h"
#include "exception_tree.h"
#include "function_context.h"
#include "module_aliases.h"
#include "module_slot_set.h"

namespace abcd::analysis { class ExceptionBindingView; class FramedValueProgram; struct GuardedSendableSlot; }
namespace abcd::source {
struct PhasedModuleBinding;
struct ModuleAliases;
struct PhasedParameterSource;
class PhasedParameterPrelude;
struct PhasedSignatureInput {
  std::optional<abc::CodeOffset> generator_creation;
  bool retained_captures = false;
  std::span<const analysis::PrivateInstallationSite> installations{};
};
enum class PhasedMethodError : std::uint8_t {
  kInput, kSsa, kEnvironment, kValues, kImport, kRegion, kControl, kEvaluation,
  kResourceLimit, kWorkLimit, kContract, kModules, kCells
};
struct CloseCaptureDemand {
  abc::CodeOffset pc;
  analysis::CapturedSlot selection;
};
struct FrameBindingRefusal {
  analysis::EnvironmentFlowFailure cause;
  std::optional<abc::CodeOffset> pc;
};
enum class PhasedCaptureGapKind : std::uint8_t { kSlotRange, kModuleChain, kFrameSelection };
struct PhasedCaptureGap {
  abc::CodeOffset pc, working_pc;
  analysis::LexicalAddress address;
  PhasedCaptureGapKind kind = PhasedCaptureGapKind::kSlotRange;
  std::optional<FrameSlotRangeEvidence> slot_range;
  bool approximate_from_join = false;
};
// Preserve the exact failed input proof. A checked
// frame selection can explain an omission; it does not certify a source body.
struct PhasedFlowFailure {
  PhasedMethodError kind;
  std::variant<analysis::SemanticFailure, analysis::FlowFailure,
               analysis::DispatchFailure, analysis::EnvironmentFlowFailure>
      cause;
  abc::EntityOffset method;
  std::optional<abc::CodeOffset> pc, working_pc;
  std::optional<analysis::EnvironmentRenewalFailure> renewal;
  std::shared_ptr<const analysis::FramedValueProgram> framed_values;
  std::vector<FrameCloseArrival> frame_close_arrivals;
  std::shared_ptr<const analysis::ExceptionBindingView> frame_bindings;
  std::vector<CloseCaptureDemand> close_capture_demands;
  std::optional<FrameSlotRangeEvidence> frame_slot_range;
  std::optional<FrameBindingRefusal> frame_binding_refusal;
  std::optional<PhasedCaptureGap> capture_gap;
  std::optional<ExceptionControlError> later_control_refusal;
  [[nodiscard]] const analysis::SemanticFailure* UnnormalizedGeneratorEntry() const {
    const auto* failure = std::get_if<analysis::SemanticFailure>(&cause);
    return failure && failure->kind == analysis::SemanticError::kUnnormalizedGeneratorEntry ? failure : nullptr;
  }
};
struct PhasedInputFailure {
  analysis::ExceptionInputFailure cause;
  // Working coordinate retained alongside cause.pc (already mapped to original).
  std::optional<abc::CodeOffset> working_site;
};
// Keep binding/guard leaves visible while preserving resource classification.
struct PhasedModuleFailure {
  PhasedMethodError kind;
  std::variant<ModuleGuardError, ModuleAliasFailure> cause;
};
struct PhasedImportFailure {
  PhasedMethodError kind;
  analysis::ValueImportFailure cause;
  abc::EntityOffset method;
  std::optional<abc::CodeOffset> working_pc;
};
struct ConstructorReturnPort {
  analysis::ExceptionNodeId guard, completion;
  analysis::DispatchTarget original;
};
class ConstructorReturnRetry {
 public:
  ConstructorReturnRetry() = default;

 private:
  friend class PhasedBody;
  friend class FilePhasedFunction;
  std::vector<ConstructorReturnPort> ports;
  std::shared_ptr<analysis::ExceptionFlow> unpublished_flow;
};
struct PhasedControlFailure {
  PhasedMethodError kind;
  std::variant<ExceptionControlError, ExceptionControlFailure, ExceptionPlanFailure, ExceptionControlRegionFailure, EvaluationFailure> cause;
  abc::EntityOffset method;
  std::optional<abc::CodeOffset> pc, working_pc;
  // Progress past a pre-existing omitted-member input gap does not discard
  // the surrounding partial class. Never grants a body or new omission kind.
  std::optional<PhasedInputFailure> input_gap;
  std::optional<CompletionPortFailure> completion_ports_failure;
  // Present only for the file owner that can replay the same instructions
  // with the proved caller-only dispatch projected out of the working body.
  bool retry_caller_cleanup = false;
  // A selective replay keeps the original TryIds. An empty selection keeps
  // the existing all-local-handlers caller replay.
  std::vector<analysis::TryId> caller_cleanup_regions;
  std::shared_ptr<ConstructorReturnRetry> constructor_returns;
  std::optional<ArrayRestStoreGap> rest_store_gap;
};
// A genuine earlier refusal, retained only as an omission alternative. It
// never supplies a graph, grants a body, or weakens a later proof.
using PhasedOmissionRefusal = std::variant<PhasedInputFailure, PhasedControlFailure, PhasedFlowFailure>;
bool IsOmittablePhasedControl(const PhasedControlFailure&);
bool IsOmittablePhasedFrame(const PhasedFlowFailure&);
bool IsOmittablePhasedRefusal(const PhasedOmissionRefusal&);
[[nodiscard]] std::optional<PhasedFlowFailure> RetainFrameOmission(PhasedOmissionRefusal&,
    const ConditionalFrameBinding&, ExceptionControlError);
struct IteratorSurface {
  enum Mode : std::uint8_t { kNative, kAllowHost, kReplay };
  constexpr IteratorSurface(Mode mode = kNative, std::span<const std::uint32_t> methods = {})
      : mode(mode), methods(methods) {}
  Mode mode;
  std::span<const std::uint32_t> methods;
  std::span<const std::pair<std::uint32_t, std::uint32_t>> guarded_stores{};
  [[nodiscard]] Mode ForMethod(abc::EntityOffset method) const {
    if (methods.empty()) return mode;
    return std::binary_search(methods.begin(), methods.end(), method.value) ? kReplay : kNative;
  }
};
enum class LexicalBindingMode : std::uint8_t { kStrict, kPartialMember, kDraft, kPartialClosure };
// Owns original exception analyses and the checked working body before child
// evaluation. Family discovery must inspect actual creation operations here,
// then discharge child/capture obligations before constructing source trees.
// This is NOT a source receipt or permission to invent FunctionBindings.
// The same-file occurrence/body contract matches PhasedMethod; views borrow
// this owner and the original body. Moving the owner preserves their storage.
// For normalized suspension input, the caller normalizes the decoded owner's
// async/generator protocol and supplies its exact await/yield/PC mapping.
// These spans are consumed during Build; provenance never grants semantics.
class PhasedBody {
 public:
  PhasedBody(PhasedBody&&) noexcept;
  PhasedBody& operator=(PhasedBody&&) noexcept;
  ~PhasedBody();
  [[nodiscard]] static std::variant<PhasedBody, PhasedMethodError, PhasedInputFailure, PhasedFlowFailure,
      PhasedModuleFailure, PhasedImportFailure, PhasedControlFailure, std::shared_ptr<PhasedParameterPrelude>> Build(
      const FunctionContext& context, const abc::MethodBody& body, const PhasedModuleBinding* modules = nullptr,
      analysis::CapturedValues captures = analysis::CapturedValues::kReject,
      analysis::ClosureWrites writes = analysis::ClosureWrites::kUnknown,
      std::span<const analysis::AwaitSite> awaits = {},
      std::span<const abc::CodeOffset> source_pcs = {},
      std::span<const analysis::YieldSite> yields = {},
      std::span<const analysis::LanguageLoadFact> initialized_modules = {},
      const ModuleSlotSet* entry_modules = nullptr,
      std::span<const analysis::PatternSite> patterns = {},
      analysis::EnvironmentCarryMode carry = analysis::EnvironmentCarryMode::kReject,
      IteratorSurface iterator_surface = IteratorSurface::kNative,
      LexicalBindingMode lexical_bindings = LexicalBindingMode::kStrict,
      analysis::SendableSlotInputs sendable_slots = {},
      analysis::EntryFrameCount entry_frames = {},
      std::optional<abc::CodeOffset> generator_invocation_end = {},
      std::span<const analysis::PrivateFieldSite> private_fields = {},
      bool allow_caller_cleanup = false, bool prepare_parameter_prelude = false,
      ConstructorReturnRetry* constructor_returns = nullptr,
      const ArrayRestStoreGap* raw_rest = nullptr,
      analysis::LexicalAllocationFailures lexical_allocations = analysis::LexicalAllocationFailures::kObservable,
      PhasedSignatureInput signature = {});
  // One certified placement transition before family publication. Raw owned
  // analyses stay immutable; every subsequent view selects the same retry.
  std::variant<std::uint64_t, ForOfPlacementFailure> RetryIteratorContinuation(
      const abc::MethodBody&, const TreeCensusFailure&);
  std::variant<std::uint64_t, ExceptionControlError> RetryLexicalScope(
      const abc::MethodBody&, LexicalScopeDemand);
  const analysis::ValueProgram& Graph() const;
  std::span<const ConstructorReturnPort> ConstructorReturns() const;
  std::shared_ptr<const ConditionalFrameBinding> ConditionalBindingJoin() const;
  std::shared_ptr<const PhasedOmissionRefusal> OmissionRefusal() const;
  const PhasedClassSites& Classes() const;
  const RouteInputIdentity& Identity() const;
  abc::EntityOffset Target() const;
  const ControlPlan& Control() const;
  const ExceptionControl& ExceptionControlPlan() const;
  std::optional<abc::CodeOffset> GeneratorInvocationEnd() const;
  const analysis::ExceptionRegions& ExceptionLayout() const;
  ReceiverUses InvocationReceiverUses() const;
  const ModuleAliases* Modules() const;
  // Working topology/storage only, not initialization/lifetime permission.
  // Both are absent when no environment or creation operations need them.
  const analysis::ValueEnvironments* CellEnvironments() const;
  const std::shared_ptr<const analysis::ValueEnvironments>& SendableEnvironments() const;
  std::span<const analysis::GuardedSendableSlot> GuardedSendableSlots() const;
  std::span<const analysis::InstructionId> InitializedSendableLoads() const;
  // Present when all original class reads agree on an invocation ancestor
  // despite a projected lexical binding view. Class ownership is checked later.
  std::optional<analysis::CapturedDepth> PhysicalSendableClassAncestor() const;
  const CellPlan* Cells() const;
  std::optional<ForOfEvaluationInput> ForOfInput() const;
  ExceptionTreeInput TreeInput(const abc::MethodBody& body) const;
  PhasedParameterSource ParameterSource() const;
 private:
  friend class PhasedParameterPrelude;
  friend class FilePhasedFunction;
  void RecordCloseSlotRange(FrameSlotRangeEvidence);
  struct Storage;
  explicit PhasedBody(std::unique_ptr<const Storage> storage);
  std::unique_ptr<const Storage> storage_;
  struct ContinuationRetry;
  std::unique_ptr<const ContinuationRetry> continuation_;
};
}  // namespace abcd::source
#endif
