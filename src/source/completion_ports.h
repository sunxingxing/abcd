// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_COMPLETION_PORTS_H_
#define ABCD_SOURCE_COMPLETION_PORTS_H_

#include "exception_control.h"
#include "for_of_scope.h"
#include "abcd/source/for_of_failure.h"
#include "abcd/source/tree_failure.h"

namespace abcd::source {
enum class CompletionPortError : std::uint8_t {
  kInput, kEntry, kCoverage, kPayload, kActivation, kProtection, kOrder,
  kPriority, kInterference, kTarget, kCorrespondence, kResourceLimit, kWorkLimit
};
struct CompletionPortFailure {
  CompletionPortError kind;
  std::optional<analysis::CompletionEdge> edge;
  std::optional<analysis::TryId> region;
  std::variant<std::monostate, CloseCompletionFailure, ExceptionControlError,
      ExceptionControlFailure, ExceptionControlRegionFailure, ForOfIterationError> cause;
  std::optional<TreeLocation> location;
  std::optional<ForOfScopeWitness> placement;
  std::optional<SinglePassFailure> single_pass;
};
struct ProtectionContextId {
  std::uint32_t value;
  auto operator<=>(const ProtectionContextId&) const = default;
};
struct CompletionProtection {
  std::optional<ProtectionContextId> parent;
  std::optional<analysis::CatchScope> scope;
  bool operator==(const CompletionProtection& b) const {
    return parent == b.parent && scope.has_value() == b.scope.has_value() &&
        (!scope || (scope->region == b.scope->region && scope->part == b.scope->part));
  }
};
enum class CompletionPortDisposition : std::uint8_t {
  kAction, kContinuation, kExcludedComparison, kInfeasible, kClosedThrow, kClosedReturn
};
struct CompletionPortEntry {
  IteratorProtocolId protocol;
  analysis::OpId read;
  std::uint32_t entry;
  analysis::CompletionEntry original;
  analysis::ExceptionNodeId origin;
  std::optional<analysis::ExceptionNodeId> catcher;
  CompletionPortDisposition disposition=CompletionPortDisposition::kAction;
  // The selected entry operand has already closed this activation, even if
  // the initiating completion route began after that earlier close.
  bool closed_guard = false;
  bool operator==(const CompletionPortEntry& b) const {
    return protocol == b.protocol && read == b.read && entry == b.entry &&
        original.edge == b.original.edge && original.pending == b.original.pending &&
        original.binding == b.original.binding && origin == b.origin && catcher == b.catcher &&
        disposition == b.disposition && closed_guard == b.closed_guard;
  }
};
struct CompletionPortExit {
  IteratorProtocolId protocol;
  analysis::OpId read;
  analysis::CloseOutcomeLeaving original;
  ProtectionContextId source, target;
  // Same original edge, not a guessed lexical parent or a terminal Return.
  std::optional<std::uint32_t> next_entry;
  // The current throw operand (if explicit) remains distinct from an
  // internally caught close error and from the pending return payload.
  std::optional<analysis::SsaValueId> binding;
  std::uint32_t entry=0;
  bool operator==(const CompletionPortExit&) const = default;
};
struct CompletionResumePort {
  analysis::TryId region;
  analysis::CompletionEdge original;
  analysis::ExceptionNodeId target;
  ProtectionContextId source_context, target_context;
  bool operator==(const CompletionResumePort&) const = default;
};
struct CompletionPortMember {
  analysis::ExceptionNodeId node;
  IteratorProtocolId protocol;
  analysis::OpId read;
  CloseMemberRole role;
  auto operator<=>(const CompletionPortMember&) const = default;
};
struct CompletionRangeMember {
  analysis::InstructionId instruction;
  analysis::ExceptionNodeId node;
  auto operator<=>(const CompletionRangeMember&) const = default;
};
enum class CompletionDefinitionKind : std::uint8_t { kEntry, kPhi, kCommit, kCatch };
struct CompletionPayloadDefinition {
  analysis::SsaValueId value;
  CompletionDefinitionKind kind;
  std::optional<analysis::ExceptionNodeId> point;
  bool operator==(const CompletionPayloadDefinition&) const = default;
};
struct CompletionPayloadCopy {
  analysis::SsaValueId value, source;
  analysis::ExceptionNodeId commit;
  bool operator==(const CompletionPayloadCopy&) const = default;
};
struct CompletionPayloadPhi {
  analysis::SsaValueId value, source;
  analysis::CompletionEdge edge;
  bool operator==(const CompletionPayloadPhi&) const = default;
};
using CompletionPayloadTransfer=std::variant<CompletionPayloadCopy,CompletionPayloadPhi>;
struct CompletionGate {
  IteratorProtocolId protocol;
  analysis::OpId read;
  analysis::ExceptionNodeId predicate;
  std::optional<analysis::ExceptionNodeId> write;
  std::optional<analysis::SsaValueId> definition;
  std::optional<abc::RegisterId> slot;
  bool operator==(const CompletionGate&) const = default;
};
struct CompletionClosedNode {
  std::uint32_t left=0,right=0;
  bool operator==(const CompletionClosedNode&) const = default;
};
struct CompletionEntryIndex {
  std::uint32_t value;
  auto operator<=>(const CompletionEntryIndex&) const = default;
};
struct CompletionExitIndex {
  std::uint32_t value;
  auto operator<=>(const CompletionExitIndex&) const = default;
};
using CompletionPosition = std::variant<CompletionEntryIndex, analysis::WorkBlockId>;
struct CompletionQualifiedPort {
  CompletionPosition position;
  std::uint32_t closed;
  bool executes;
  std::uint32_t first, count;
  bool operator==(const CompletionQualifiedPort&) const = default;
};
struct CompletionQualifiedTransition {
  std::variant<CompletionExitIndex, analysis::CompletionEdge, analysis::CompletionCallerExit> origin;
  std::optional<std::uint32_t> next;
  std::optional<std::uint32_t> CloseExit() const {
    const auto* index = std::get_if<CompletionExitIndex>(&origin);
    return index ? std::optional{index->value} : std::nullopt;
  }
  bool operator==(const CompletionQualifiedTransition&) const = default;
};
struct OriginalCloseOutcome {
  IteratorProtocolId protocol;
  analysis::OpId read, call;
  analysis::CloseOutcomeRelation relation;
};
struct CompletionRelayGate {
  ClosedGateSelection guard;
  std::uint32_t root;
  bool operator==(const CompletionRelayGate&) const = default;
};
struct CompletionForwardEntry {
  analysis::CompletionEdge original;
  std::uint32_t root;
  bool operator==(const CompletionForwardEntry&) const = default;
};
// Local outcome proofs and original edge identity establish transitions.
// This certificate grants no source placement. Control planning owns the
// single initiating native action and its enclosing iterator route.
struct CompletionPorts {
  abc::EntityOffset method;
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  analysis::TryId refused_region;
  std::array<ExceptionExitEvidence, 2> refused_exits;
  std::optional<ExceptionRegionEvidence> activation;
  std::vector<CompletionProtection> protection;
  std::vector<ProtectionContextId> contexts;
  std::vector<CompletionPortEntry> entries;  // original edge order
  std::vector<CompletionPortExit> exits;
  std::vector<CompletionResumePort> resumes;
  std::vector<CompletionPortMember> members;
  std::vector<CompletionRangeMember> range_members;
  std::vector<CompletionPayloadDefinition> definitions;
  std::vector<CompletionPayloadTransfer> payloads;
  std::vector<std::uint32_t> first_exit, order;  // order indexes qualified states
  // Persistent closed-iterator membership retains the activation across raw
  // handler re-entry. Physical environments/SSA values are never equated.
  std::vector<CompletionGate> gates;
  std::vector<CompletionClosedNode> closed;
  std::vector<CompletionQualifiedPort> qualified;
  // Original exceptions entering an inert Catch from outside the close
  // forest have their own state and do not inherit an earlier close.
  std::vector<CompletionForwardEntry> forward_entries;
  // Relay premises qualify destinations only. States reached from ordinary
  // completion roots still own the close-copy coverage claims.
  std::size_t ordinary_qualified_count = 0;
  std::vector<CompletionQualifiedTransition> transitions;
  std::vector<std::optional<std::uint32_t>> roots;
  // Alternative roots for a closed state selected by an earlier Catch.
  // Source recovery must independently match the original forwarding route
  // and select an incoming arm covered by this guard.
  std::vector<CompletionRelayGate> relay_gates;
  std::vector<ClosedGateArrival> closed_gate_arrivals;
  // Presence by TryId. An enclosing handler can serve several protocols;
  // each close retains its protocol and original entry independently.
  std::vector<std::uint8_t> enclosing_handlers;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
// The phased method publishes these original ports after one independent
// projection check using independently verified close facts. The raw
// Derive/Verify APIs below still rebuild arbitrary supplied evidence.
class VerifiedCompletionPorts {
 public:
  const std::shared_ptr<const CompletionPorts>& Ports() const { return ports_; }
  const CloseEntries& OriginalEntries() const { return entries_; }
  std::span<const OriginalCloseOutcome> OriginalOutcomes() const { return outcomes_; }
  std::size_t AllocatedBytes() const { return bytes_; }
  bool Matches(const CompletionPorts&, const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
      const analysis::PhasedValueInput&, const ExceptionPlan&, const IteratorKeys&, const IteratorProtocolScan&,
      SourceContract) const;
 private:
  // This temporary certificate exists only while the method's borrowed raw
  // inputs are frozen during preparation. The published owner keeps the ports.
  friend class PhasedBody;
  static std::variant<VerifiedCompletionPorts, CompletionPortFailure> Build(
      const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
      const analysis::PhasedValueInput&, const ExceptionPlan&, const IteratorKeys&,
      const IteratorProtocolScan&, const ExceptionControlRegionFailure&, SourceContract);
  VerifiedCompletionPorts(std::shared_ptr<const CompletionPorts>, CloseEntries, std::vector<OriginalCloseOutcome>,
      const abc::MethodBody&, abc::ProfileId,
      const analysis::ValueProgram&, const analysis::PhasedValueInput&, const ExceptionPlan&, const IteratorKeys&,
      const IteratorProtocolScan&, SourceContract, std::size_t, std::uint64_t);
  std::shared_ptr<const CompletionPorts> ports_;
  CloseEntries entries_;
  std::vector<OriginalCloseOutcome> outcomes_;
  VerifiedProtocolRegionOwnership::BodyIdentity body_;
  VerifiedProtocolRegionOwnership::InputIdentity input_;
  abc::ProfileId profile_;
  SourceContract contract_;
  const IteratorKeyUse* key_uses_;
  const IteratorProtocolCandidate* candidates_;
  const IteratorRegionCandidate* regions_;
  std::size_t bytes_;
};
// Legacy-first caller supplies the actual typed refusal. Rebuilds all local
// close facts; a diagnostic ownership flag is never used as admission.
std::optional<CompletionPortError> CompletionPortLimit(const CompletionPortFailure&);
std::variant<CompletionPorts, CompletionPortFailure> DeriveCompletionPorts(
    const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
    const analysis::PhasedValueInput&, const ExceptionPlan&, const IteratorKeys&,
    const IteratorProtocolScan&, const ExceptionControlRegionFailure&, SourceContract = kSourceContract);
std::variant<std::uint64_t, CompletionPortFailure> VerifyCompletionPorts(
    const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
    const analysis::PhasedValueInput&, const ExceptionPlan&, const IteratorKeys&,
    const IteratorProtocolScan&, const CompletionPorts&, SourceContract = kSourceContract);
bool CompletionPortOwns(const CompletionPorts&,analysis::ExceptionNodeId,IteratorProtocolId);
}  // namespace abcd::source
#endif
