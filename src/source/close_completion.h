// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLOSE_COMPLETION_H_
#define ABCD_SOURCE_CLOSE_COMPLETION_H_
#include "abcd/source/source_contract.h"
#include "abcd/source/exception_region_failure.h"

#include "close_entries.h"
#include "abcd/analysis/close_outcome_relation.h"

namespace abcd::source {
struct CompletionPorts;
class VerifiedCompletionPorts;
// These are separate obligations: a priority fact never grants region ownership.
enum class CloseObligation : std::uint8_t {
  kGuard, kReference, kPriority, kOwnership, kNested, kCount
};
enum class CloseCompletionError : std::uint8_t {
  kInput, kCloseGuard, kReference, kClosePriority, kCompletion,
  kExceptionCorrespondence, kOwnership, kExternalEntry, kNested,
  kCorrespondence, kResourceLimit, kWorkLimit
};
enum class ClosePriorityReason : std::uint8_t {
  kOutcomeUnproved, kSentinelPath, kExpectedOriginal, kExpectedCloseError,
  kExpectedTypeError, kMissingExit, kGuardBypass
};
// Priority-table transfer only. The outcome derivation must be verified before
// this function can contribute to a certificate; it grants no provenance.
enum class CloseActivationProof : std::uint8_t { kStandalone, kCompletionPorts, kArkInline };
[[nodiscard]] std::optional<ClosePriorityReason> ClosePriorityMismatch(
    const analysis::PendingCompletion&, const analysis::CloseOutcomeLeaving&,
    CloseActivationProof = CloseActivationProof::kStandalone);
// Dispatch of a close failure that replaced a non-throw completion. It
// identifies the original handler without certifying its source enclosure.
[[nodiscard]] std::optional<analysis::TryId> CloseFailureHandler(const analysis::ExceptionFlow&,
    analysis::PendingCompletionKind incoming, const analysis::CloseOutcomeLeaving&);
enum class CloseOwnershipGap : std::uint8_t { kEventCoverage, kPrivateState, kRegionCoverage, kLiveOut, kUserTry, kPort, kRawFlow, kBodyIdentity, kBodyRange, kBodyDispatch, kBodyExit };
struct CloseCompletionFailure {
  CloseCompletionError kind;
  std::optional<IteratorProtocolId> protocol;
  std::optional<analysis::OpId> read;
  std::optional<std::uint32_t> entry;
  std::optional<analysis::ExceptionNodeId> node;
  std::optional<analysis::CompletionEdge> edge;
  std::optional<CloseEntryFailure> derivation;
  std::optional<ClosePriorityReason> priority;
  std::optional<analysis::CloseOutcomeGap> outcome_gap;
  std::optional<CloseOwnershipGap> ownership_gap;
  std::optional<analysis::TryId> region;
  bool operator==(const CloseCompletionFailure& b) const {
    // Derivation failures are returned as whole-query failures, never embedded
    // in a successful summary. Do not invent equality for opaque subproofs.
    return kind==b.kind && protocol==b.protocol && read==b.read && entry==b.entry &&
        node==b.node && edge==b.edge && priority==b.priority && outcome_gap==b.outcome_gap && ownership_gap==b.ownership_gap && region==b.region && !derivation && !b.derivation;
  }
};
enum class CloseProofState : std::uint8_t { kMissing, kVerified };
struct CloseObligationResult {
  CloseProofState state = CloseProofState::kMissing;
  std::optional<CloseCompletionFailure> missing;
  bool operator==(const CloseObligationResult&) const = default;
};
// Raw member roles account for state and control even when an obligation is
// missing. No mask from this diagnostic result authorizes elimination.
enum class CloseMemberRole : std::uint8_t {
  kScalar, kCatch, kReturnRead, kReturnCall, kResultCheck, kCompletion, kUnproved,
  kComparison, kInfeasible, kReturnAwait, kLexicalScopeExit
};
struct CloseMember {
  analysis::ExceptionNodeId node;
  CloseMemberRole role;
  // The original Before event has no state in the relational replay. Keep
  // its structural role for the consumers that validate the close layout.
  bool infeasible = false;
  bool operator==(const CloseMember&) const = default;
};
struct CloseCompletionEntry {
  IteratorProtocolId protocol;
  analysis::OpId read;
  analysis::CompletionEdge source;
  analysis::PendingCompletion pending;
  std::array<CloseObligationResult, static_cast<std::size_t>(CloseObligation::kCount)> obligations;
  bool retained_continuation = false;
  bool operator==(const CloseCompletionEntry&) const = default;
};
// A port is an original relation exit with its entry-qualified completion and
// outcome. No join PC or source ExprId substitutes for the physical edge.
struct ClosePrivateSlot {
  std::optional<abc::RegisterId> reg; // absent = acc, not an absent slot
  auto operator<=>(const ClosePrivateSlot&) const = default;
};
enum class ProtectedRangeRole : std::uint8_t { kCloseCode, kLoopBody };
struct CloseProtectedRange {
  analysis::TryId region;
  ProtectedRangeRole role;
  // Loop-body nodes and links are ORDINARY original control, never close members.
  std::vector<analysis::ExceptionNodeId> ordinary;
  std::vector<analysis::ExceptionNodeId> transport;
  // Protected inline close copies belong to their own certificates, not the
  // user body. The final ownership seal must verify every such certificate.
  std::vector<analysis::ExceptionNodeId> protocol;
  std::vector<analysis::CompletionEdge> dispatch;
  // The compiler wrapper still protects these retained statements even
  // though every entry to the statement has already completed the close.
  std::vector<analysis::CompletionEdge> closed_dispatch;
  std::vector<analysis::CompletionEdge> exits;
  std::optional<CloseCompletionFailure> missing;
  std::size_t peak_bytes = 0;
  std::uint64_t work = 0;
};
struct CloseBoundaryProof {
  CloseProofState entry_coverage = CloseProofState::kMissing;
  CloseProofState port_coverage = CloseProofState::kMissing;
  CloseProofState private_state = CloseProofState::kMissing;
  CloseProofState region_coverage = CloseProofState::kMissing;
  std::vector<analysis::CloseOutcomeLeaving> ports;
  std::vector<analysis::CompletionEdge> unreachable_entries;
  std::vector<ClosePrivateSlot> private_slots;
  // Compiler protocol state can leave this close only as the verified
  // iterator advance's callee. Native publication still needs re-lowering.
  std::optional<analysis::ExceptionNodeId> advance_callee;
  // Verified wrappers/handlers. Never use this as a full-op ownership mask:
  // the matching protected_ranges role determines close code vs ordinary body.
  std::vector<analysis::TryId> regions;
  // Ordinary user enclosures retain their wrapper and handler. This is
  // containment evidence, never permission to absorb their protected code.
  std::vector<analysis::TryId> enclosures;
  // Handler-only forwarding overlap. Original exceptional ports remain
  // physical until their routes are verified by the protocol owner.
  std::vector<analysis::TryId> forwarding_enclosures;
  std::vector<CloseProtectedRange> protected_ranges;
  std::optional<CloseCompletionFailure> missing;
  std::size_t peak_bytes = 0;
  std::uint64_t work = 0;
};
struct CloseCompletionRegion {
  IteratorProtocolId protocol;
  analysis::OpId read;
  std::optional<analysis::OpId> call;
  std::vector<CloseMember> members; // Original node order.
  std::vector<analysis::CompletionEdge> edges; // Every original member edge, cuts included.
  std::optional<analysis::CloseOutcomeRelation> outcomes;
  std::optional<CloseBoundaryProof> boundary;
  // Original exhaustion edge and its canonical completion boundary. The
  // register/effect-free corridor between them remains ordinary control.
  CloseIterationBoundary iteration;
};
struct CloseCompletionSummary {
  abc::EntityOffset method;
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::vector<CloseCompletionEntry> entries;
  std::vector<CloseCompletionRegion> regions;
  std::size_t peak_bytes = 0;
  std::uint64_t work = 0;
  std::shared_ptr<const CompletionPorts> completion_ports;
  analysis::CompletionReplay replay=analysis::CompletionReplay::kAwaits;
  std::vector<CloseIterationBoundary> iterations; // Indexed by IteratorProtocolId.
  std::vector<MixedIteratorAdvance> mixed_advances;
  // A different protocol's acquisition is ordinary code in a verified loop
  // body. This requests port analysis and grants no close ownership.
  bool has_nested_acquisition = false;
};
struct CloseFrameArrivals {
  const analysis::EnvironmentFrames& frames;
  analysis::ExceptionNodeId join;
  std::vector<FrameCloseArrival> arrivals;
  // Qualified by the original close-failure edges and their frame at entry.
  // The caller must still prove the ordinary invocation chain rooted at GlobalEnv.
  bool terminal_scope_exit = false;
  // Other conflicting handlers can consume the same checked close outcomes.
  // These arrivals alone do not certify terminal scope exit.
  std::vector<FrameCloseArrival> other_arrivals;
};
// Built and independently checked against the same frozen original inputs.
// Port projection borrows the summary; the matched port certificate keeps
// only the entry facts needed for the later, port-aware ownership proof.
struct OriginalCloseCompletion {
  CloseCompletionSummary summary;
  CloseEntries entries;
  std::uint64_t work;
};
[[nodiscard]] std::variant<OriginalCloseCompletion, CloseCompletionFailure> BuildOriginalCloseCompletion(
    const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
    const analysis::PhasedControlInput&, const ExceptionPlan&, const IteratorKeys&,
    const IteratorProtocolScan&, SourceContract);
[[nodiscard]] CloseCompletionFailure NativeCloseAdvanceFailure(const MixedIteratorAdvance&);
[[nodiscard]] inline bool SupportsArkAdvance(const MixedIteratorAdvance& advance, SourceContract contract) {
  return contract == SourceContract::kLanguageSourceV10 &&
      advance.sources == AdvanceCalleeSources::kProtocolReads;
}
// Standalone synchronous diagnostic analysis. Derives/validates its own entries;
// not caller-supplied assumptions. A result can contain missing obligations.
// Retain the native forward derivation until ownership verifies it against
// a fresh backward derivation on the same method. No completion ports.
[[nodiscard]] std::variant<CloseCompletionSummary, CloseCompletionFailure> AnalyzeNativeCloseCompletion(
    const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
    const analysis::PhasedControlInput&, const ExceptionPlan&, const IteratorKeys&,
    const IteratorProtocolScan&, SourceContract, CloseEntries&);
// Raw facts for a mixed advance do not authorize native ownership.
// Conservative sentinel paths are never erased.
[[nodiscard]] std::variant<CloseCompletionSummary, CloseCompletionFailure> AnalyzeCloseCompletion(
    const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
    const analysis::PhasedControlInput&, const ExceptionPlan&, const IteratorKeys&,
    const IteratorProtocolScan&, SourceContract = kSourceContract,
    std::shared_ptr<const CompletionPorts> = {}, analysis::CompletionReplay = analysis::CompletionReplay::kAwaits,
    const VerifiedCompletionPorts* = nullptr, CloseFrameArrivals* = nullptr);
// Revalidates entries using A3a's backwards proof, recomputes raw membership,
// references and the exit relation from immutable inputs. Supplied flags,
// members, omissions and telemetry are never inputs to discovery.
[[nodiscard]] std::variant<std::uint64_t, CloseCompletionFailure> VerifyCloseCompletion(
    const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
    const analysis::PhasedControlInput&, const ExceptionPlan&, const IteratorKeys&,
    const IteratorProtocolScan&, const CloseCompletionSummary&, SourceContract = kSourceContract,
    const VerifiedCompletionPorts* = nullptr, const CloseEntries* native_entries = nullptr);
}  // namespace abcd::source
#endif
