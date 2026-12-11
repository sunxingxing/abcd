// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLOSE_ENTRIES_H_
#define ABCD_SOURCE_CLOSE_ENTRIES_H_

#include "iterator_protocol_scan.h"
#include "abcd/analysis/completion_relation.h"

namespace abcd::source {
enum class CloseEntryError : std::uint8_t {
  kInput, kAcquisition, kLoop, kGuard, kContinuation, kPayload, kCatch,
  kExternalEntry, kCorrespondence, kResourceLimit, kWorkLimit, kAdvanceIdentity
};
enum class AdvanceCalleeSources : std::uint8_t { kUnproved, kProtocolReads };
struct CloseEntryFailure {
  CloseEntryError kind;
  std::optional<IteratorProtocolId> protocol;
  std::optional<analysis::OpId> read;
  std::optional<analysis::ExceptionNodeId> node;
  std::optional<analysis::CompletionRelationFailure> relation;
  // The actual call joins cached next and a close's return value. This
  // occurrence is evidence for a source representation gap, not a step proof.
  std::optional<IteratorOccurrence> advance;
  AdvanceCalleeSources advance_sources = AdvanceCalleeSources::kUnproved;
};
// Original invocation operands for a step whose cached callee can be
// replaced by a close read. The origin facts do not rewrite either operand.
struct MixedIteratorAdvance {
  IteratorProtocolId protocol;
  analysis::OpId cached_next;
  IteratorOccurrence call;
  analysis::ValueId callee, receiver;
  // Protocol reads can close the value inputs of this invocation. This alone
  // grants neither ownership of the close nor source re-lowering equivalence.
  AdvanceCalleeSources sources = AdvanceCalleeSources::kUnproved;
  bool operator==(const MixedIteratorAdvance&) const = default;
};
[[nodiscard]] CloseEntryFailure NativeAdvanceFailure(const MixedIteratorAdvance&);
struct DerivedCloseEntry {
  analysis::CompletionEntry entry;
  // The original return/jump, or the actual throwing operation. A pending
  // Throw retains both the selected Catch and its real exception source.
  analysis::ExceptionNodeId origin;
  std::optional<analysis::ExceptionNodeId> catcher;
  std::optional<analysis::CompletionEdge> transfer;
  // This original entry's guard operand takes the already-closed arm.
  bool closed_guard = false;
  // Successful close reaches an ordinary continuation rather than consuming
  // its first original action as part of the close protocol.
  bool retained_continuation = false;
};
enum class CloseEntryPrecision : std::uint8_t { kConservativeSentinelValues };
struct CloseIterationBoundary {
  analysis::ExceptionNodeId advance;
  analysis::CompletionEdge exhausted;
  analysis::ExceptionNodeId exit;
  analysis::ExceptionNodeId success;
  // An always-abrupt first iteration has no executable backedge. Keep that
  // absence typed; an advance site must never be labelled a loop header.
  std::optional<analysis::ExceptionNodeId> loop_header;
  // Resolved Value key on THIS advance result, discovered by SSA identity.
  // Absence is a body-boundary proof gap, not acquisition admission.
  std::optional<analysis::ExceptionNodeId> value;
  // The normalized await's Before node. Its Commit, rather than the call
  // result, supplies the object tested and read by an asynchronous step.
  std::optional<analysis::ExceptionNodeId> await;
  bool operator==(const CloseIterationBoundary&) const = default;
};
struct DerivedClose {
  IteratorProtocolId protocol;
  analysis::OpId read;
  CloseIterationBoundary iteration;
  analysis::ExceptionNodeId predicate;
  // Absent when the optimizer deleted the dead `closed = true` store.
  std::optional<analysis::ExceptionNodeId> state_write;
  // A constant gate has no tested register, even when it updates live state.
  std::optional<abc::RegisterId> state_slot;
  // A normal outcome resumes another certified close before its terminal.
  // This is an original Before boundary, never a replacement completion.
  std::optional<analysis::ExceptionNodeId> continuation;
  std::vector<DerivedCloseEntry> entries;
  std::vector<analysis::CompletionExit> exits;
  analysis::CompletionRelation relation;
  CloseEntryPrecision precision = CloseEntryPrecision::kConservativeSentinelValues;
  analysis::CompletionEdge guard_bypass{};
  std::optional<analysis::ExceptionNodeId> await;
  // A return value selected at the close's entry. Each entry keeps the
  // selected operand; a later close may observe the merged SSA value.
  std::optional<analysis::SsaValueId> return_merge;
};
struct ClosedGateSelection {
  analysis::CompletionEdge dispatch;
  analysis::SsaValueId selector;
  analysis::ExceptionNodeId catcher;
  auto operator<=>(const ClosedGateSelection&) const = default;
};
struct ClosedGateArrival {
  analysis::SsaValueId selector;
  analysis::CompletionEdge edge;
  // This arm selects another Catch's value. Its premise may only be used
  // through a verified forwarding route from that Catch to this exact edge.
  struct Premise {
    analysis::SsaValueId selector;
    analysis::ExceptionNodeId catcher;
    auto operator<=>(const Premise&) const = default;
  };
  std::optional<Premise> premise;
  auto operator<=>(const ClosedGateArrival&) const = default;
};
struct CloseEntries {
  std::vector<DerivedClose> closes;
  // Indexed by IteratorProtocolId. Iteration events exist independently of
  // whether any close is reachable in that activation.
  std::vector<CloseIterationBoundary> iterations;
  // Conservative simultaneous scratch bound, not RSS or allocator usage.
  // Candidate verification currently exposes work but not its scratch peak;
  // its exclusive grant is observed in full, never silently undercounted.
  std::size_t peak_bytes = 0;
  std::uint64_t work = 0;
  std::vector<MixedIteratorAdvance> mixed_advances;
  // A rethrow may carry a guard operand merged by an earlier Catch. Record
  // the dispatch's selector and its true incoming arms separately. Only a
  // verified transparent forwarding route can compose them.
  std::vector<ClosedGateSelection> closed_gate_selections;
  std::vector<ClosedGateArrival> closed_gate_arrivals;
};
// Standalone original-input analysis. There are NO caller-supplied
// arrivals or completions. Revalidates the candidate scan and immutable import,
// derives original entry edges from a state-guarded return-read occurrence and
// its bypass continuation, then runs the raw may relation. This is entry
// evidence, NOT IteratorClose priority, ownership, or source admission.
// Unknown guard/sentinel facts remain conservative; no exception is removed.
// Shared method indexes and sparse query states, with N log N work admission;
// every buffer/delegated grant is prepaid. Exhaustion refuses the whole query.
[[nodiscard]] std::variant<CloseEntries, CloseEntryFailure> DeriveCloseEntries(
    const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
    const analysis::PhasedControlInput&, const ExceptionPlan&, const IteratorKeys&,
    const IteratorProtocolScan&, analysis::SemanticBudget = {}, analysis::CompletionReplay = analysis::CompletionReplay::kAwaits);
[[nodiscard]] std::size_t CloseEntryBytes(const CloseEntries&);
// Run independent guard/entry discovery in both directions. The two
// derivations share a raw relation only for the same ordered entry/exit query
// on the immutable method inputs. No externally supplied relation is used.
[[nodiscard]] std::variant<CloseEntries, CloseEntryFailure> DeriveCheckedCloseEntries(
    const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
    const analysis::PhasedControlInput&, const ExceptionPlan&, const IteratorKeys&,
    const IteratorProtocolScan&, analysis::SemanticBudget, analysis::CompletionReplay);
// Rebuilds indexes and derivations from immutable inputs. Producer discovery
// uses forward dominator stacks; verification discovers guards backwards on
// dominance ancestors. Neither producer entries nor its relation are used to
// discover the expected boundary. Typed scalar/continuation semantics are
// shared; this is not a second implementation of the pinned interpreter.
[[nodiscard]] std::variant<std::uint64_t, CloseEntryFailure> VerifyCloseEntries(
    const abc::MethodBody&, abc::ProfileId, const analysis::ValueProgram&,
    const analysis::PhasedControlInput&, const ExceptionPlan&, const IteratorKeys&,
    const IteratorProtocolScan&, const CloseEntries&, analysis::SemanticBudget = {}, analysis::CompletionReplay = analysis::CompletionReplay::kAwaits);
}  // namespace abcd::source
#endif
