// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PRINTED_SOURCE_H_
#define ABCD_SOURCE_PRINTED_SOURCE_H_
#include "abcd/source/method_limits.h"

#include "abcd/analysis/internal_value_failure.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "abcd/abc/method_body.h"
#include "abcd/abc/metadata_index.h"
#include "abcd/analysis/exception_ssa.h"
#include "abcd/source/cleanup_origin.h"
#include "abcd/source/call_reference.h"
#include "abcd/source/exception_region_failure.h"
#include "abcd/source/parameter_default.h"
#include "abcd/source/tree_failure.h"
#include "abcd/source/source_contract.h"
#include "abcd/source/source_text.h"

// Published artifacts of the value-tree source route: typed failures,
// generated positions and the printed record/function text with its maps.
namespace abcd::analysis {
enum class SemanticProofError : std::uint8_t;
enum class ExceptionInputError : std::uint8_t;
}
namespace abcd::source {
enum class ExceptionControlError : std::uint8_t;
enum class CompletionError : std::uint8_t;
struct FailureCauseChain;
enum class SourceError : std::uint8_t {
  kUnsupportedOperation,
  kMissingTarget,
  kInvalidEffect,
  kResourceLimit,
  kConstant,
  kOutput,
  kCreation,
  kSuperInitialization,
  kClassAssembly,
  kOwnProperty,
  kRealmBinding,
};
struct SourceFailure {
  SourceError kind;
  abc::CodeOffset pc;
};
struct GeneratedPosition {
  std::size_t byte = 0;
  std::uint32_t line = 1;
  // Zero-based UTF-8 byte column, relative to the generated line start.
  std::uint32_t column = 0;
  // Template emission cursor: distinguishes before/after a zero-width
  // capture at this byte. Always zero in fully bound source coordinates.
  std::size_t captures = 0;
};
class FunctionEmission;
class FamilyEmission;
// A separately verified method or function family in a possibly legacy container.
// Only the envelope moves during replay/binding; immutable trees, local byte
// ranges, origin DAGs and receipts remain paired. No template insertion captures
// may occur inside it; native lexical captures stay in the owned family AST.
// Container coverage is independent of these method receipts.
struct FunctionSegment {
  std::variant<std::shared_ptr<const FunctionEmission>, std::shared_ptr<const FamilyEmission>> function;
  GeneratedPosition begin;
  GeneratedPosition end;
};
enum class SpanOrigin : std::uint8_t { kInstruction, kAwaitProtocol, kRecoveryGap };
// Serialization only; engine decisions use SpanOrigin, never these labels.
constexpr std::string_view SpanOriginName(SpanOrigin origin) {
  switch (origin) {
    case SpanOrigin::kInstruction: return "instruction";
    case SpanOrigin::kAwaitProtocol: return "await_protocol";
    case SpanOrigin::kRecoveryGap: return "recovery_gap";
  }
  std::terminate();
}
struct GeneratedSpan {
  abc::CodeOffset pc;
  GeneratedPosition begin;
  GeneratedPosition end;
  SpanOrigin origin = SpanOrigin::kInstruction;
};
struct MethodGeneratedSpan {
  abc::EntityOffset method;
  GeneratedSpan span;
};
struct HostRealmRequirement {
  // ASCII lexical name, owned by the artifact, not a JS expression.
  std::string binding;
};
struct HostOperationRequirements {
  // Owned ASCII binding names. Empty entries were not used by the source.
  std::string acquire_iterator;
  std::string check_object;
  std::string call_receiver;
  std::string construct_apply;
};
enum class VmSlotUse : std::uint8_t { kUnknown, kNone, kRequired };
enum class RegisterUse : std::uint8_t { kUnused, kUsed };
// A diagnostic only: neither the missing member nor its descendant is emitted.
// The cause remains typed; domain strings are produced only at JSON boundaries.
struct OmissionCauseId {
  std::uint32_t value;
  auto operator<=>(const OmissionCauseId&) const = default;
};
struct OmittedClassMember {
  abc::EntityOffset constructor;
  abc::EntityOffset member;
  abc::EntityOffset method;
  std::variant<analysis::SemanticProofError, analysis::ExceptionInputError, MethodLimitError,
      ExceptionControlError, analysis::EnvironmentFlowError, analysis::SemanticError, CallReferenceError, CompletionError> cause;
  std::optional<abc::CodeOffset> pc;
  std::optional<abc::CodeOffset> working_pc;
  std::optional<abc::EntityOffset> creation_method;
  std::optional<abc::CodeOffset> creation_pc;
  std::optional<analysis::ExceptionNodeId> node;
  std::optional<analysis::SsaValueId> value;
  std::optional<analysis::InternalValueEvidence> internal_value;
  std::optional<ExceptionControlError> control;
  std::optional<ExceptionRegionEvidence> exception_region;
  std::optional<OmissionCauseId> additional_causes;
  std::optional<TreeLocation> protocol_location;
  std::optional<OmissionCauseId> later_causes;
  std::optional<TreeLocation> later_location;
  std::optional<CallReferenceEvidence> later_reference;
  std::optional<std::chrono::milliseconds> elapsed;
  std::vector<FrameCloseArrival> frame_close_arrivals;
  std::optional<std::size_t> frame_binding_candidates;
  bool frame_capture_ancestry_required = false;
  std::optional<FrameSlotRangeEvidence> frame_slot_range;
  std::optional<CallReferenceEvidence> call_reference;
};
struct PrintedSource {
  SourceText text;
  std::vector<GeneratedSpan> spans;
  SourceContract contract = kSourceContract;
  std::optional<HostRealmRequirement> host_realm;
  // Partial descendant coverage, never evidence that every method is mapped.
  std::vector<MethodGeneratedSpan> method_spans;
  VmSlotUse vm_slots = VmSlotUse::kUnknown;
  bool accumulator_used = false;
  std::vector<RegisterUse> register_uses;
  std::vector<ParameterDefault> parameter_defaults;
  std::vector<FunctionSegment> function_segments;
  // A retained class/member gap makes the surrounding record incomplete.
  // This is recovery status, never permission to execute a partial artifact.
  bool incomplete = false;
  // The emitted text states perceptible behavior differences at their sites.
  bool approximate = false;
  bool arkts = false;
  std::vector<OmittedClassMember> omitted_members;
  struct ConditionalBinding {
    std::shared_ptr<const ConditionalFrameBinding> join;
    std::optional<abc::CodeOffset> close_frame_entry_access;
  };
  std::vector<ConditionalBinding> conditional_bindings;
  std::vector<FrameSlotRangeEvidence> capture_slot_gaps;
  std::vector<std::shared_ptr<const FailureCauseChain>> omission_causes;
  std::vector<EnvironmentCleanupSite> environment_cleanup;
  std::optional<HostOperationRequirements> host_operations;
  // Unresolved lexical input, requiring the original VM loader callable.
  // An artifact that requires this binding is always incomplete.
  std::optional<std::string> module_entry_binding;
};
enum class SourceForm : std::uint8_t { kFunction, kRecord };
}  // namespace abcd::source
#endif  // ABCD_SOURCE_PRINTED_SOURCE_H_
