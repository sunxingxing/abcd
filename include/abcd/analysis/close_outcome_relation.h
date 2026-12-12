// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_CLOSE_OUTCOME_RELATION_H_
#define ABCD_ANALYSIS_CLOSE_OUTCOME_RELATION_H_

#include "abcd/analysis/completion_relation.h"
#include "abcd/analysis/catch_payload_domain.h"

namespace abcd::analysis {
class CompletionRelationInputs;
enum class CloseOutcomeKind : std::uint8_t {
  kUnproved, kSuccessObject, kMissingOrNullish, kGetterThrow, kCallThrow, kPrimitiveResult,
  kGuardBypass, kUncheckedReturn, kAwaitReject
};
enum class CloseOutcomeGap : std::uint8_t {
  kNone, kNotObserved, kOtherException, kRepeatedEvent, kUnprovedResult, kSentinelPath, kMissingAwait
};
struct CloseOutcome {
  CloseOutcomeKind kind = CloseOutcomeKind::kUnproved;
  std::optional<ExceptionNodeId> event;
  std::optional<CompletionPayload> exception;
  CloseOutcomeGap gap = CloseOutcomeGap::kNone;
  std::optional<ExceptionNodeId> uncertain_at;
  [[nodiscard]] bool BypassesGuard() const {
    return kind == CloseOutcomeKind::kGuardBypass && gap == CloseOutcomeGap::kNone &&
        event.has_value() && !exception;
  }
  auto operator<=>(const CloseOutcome&) const = default;
};
// A separately verified coroutine tail on this original body. Keep its close
// entry environment live until a tail rejection reaches the enclosing
// async completion handler. This supplies no source-region ownership.
struct CapturedReturnTail {
  // Each span is sorted in its original coordinates.
  std::span<const CompletionEdge> preserving_exits;
  std::span<const abc::CodeOffset> members;
  std::span<const CompletionExit> rejections;
  const AwaitRegion* awaited_value = nullptr;
  abc::CodeOffset completion, rejection_handler;
  // The close operation can itself fail before the return tail. Replay
  // classifies these original cuts and follows the same forwarding corridor.
  std::span<const CompletionEdge> close_failures;
};
struct CloseOutcomeQuery {
  ExceptionNodeId read, call; // Original Before identities, not source expressions.
  ExternalExceptionPolicy exceptions = ExternalExceptionPolicy::kPinnedRuntime;
  // The caller proves the guard's state. Replay proves which entry-qualified
  // paths actually traverse this original arm before any read or call.
  std::optional<CompletionEdge> guard_bypass;
  // An async return result is observed only after this suspension.
  std::optional<ExceptionNodeId> await;
  // Capture replay borrows the verified original region from FindAwaitRegions
  // on this body. The enclosing owner must still prove state identity and
  // the frame observations required to project the region as source.
  const AwaitRegion* captured_await = nullptr;
  const CapturedReturnTail* captured_return = nullptr;
  bool operator==(const CloseOutcomeQuery&) const = default;
};
struct CloseOutcomeLeaving {
  std::uint32_t entry;
  CompletionExit exit;
  PendingCompletion pending;
  CloseOutcome outcome;
  auto operator<=>(const CloseOutcomeLeaving&) const = default;
};
enum class ComparisonDomain : std::uint8_t { kUnknown, kUndefined, kNull, kHole, kFalse, kTrue, kInteger, kNonHole };
enum class ComparisonProofKind : std::uint8_t { kNullishOperand, kKnownOperands, kCatchNonHole };
struct NonThrowingComparison {
  std::uint32_t entry;
  ExceptionNodeId node; // Original Before identity; facts are path-qualified.
  BinaryOperator operation;
  ComparisonDomain left, right;
  CompletionPayload left_value, right_value;
  ComparisonProofKind kind;
  std::optional<bool> equal; // Underlying equality, before the NotEqual inversion.
  auto operator<=>(const NonThrowingComparison&) const = default;
};
// Conjunction over every visited relational state at an original Before node.
// Absence is infeasibility only relative to the complete, verified entry set.
enum class CloseEventKind : std::uint8_t { kScalar, kComparison, kResultCheck, kOther, kReturnAwait, kLexicalScopeExit };
struct CloseEventFact {
  ExceptionNodeId node;
  CloseEventKind kind;
  bool proved;
  auto operator<=>(const CloseEventFact&) const = default;
};
struct CloseForwardedRejection {
  std::uint32_t entry;
  CompletionEdge close_exit;
  CompletionExit raised, forwarded;
  CompletionPayload exception;
  auto operator<=>(const CloseForwardedRejection&) const = default;
};
struct CloseOutcomeRelation {
  std::vector<CompletionArrival> arrivals;
  std::vector<CloseOutcomeLeaving> leaving;
  std::vector<NonThrowingComparison> comparisons;
  std::vector<CatchPayloadFact> catch_payloads;
  std::vector<CloseEventFact> events;
  std::vector<CloseForwardedRejection> forwarded;
  // Original phases reached through the certified tail or a rejection
  // forwarding corridor. Unrelated entries must still be excluded.
  std::vector<ExceptionNodeId> return_members;
  std::size_t peak_bytes = 0, states = 0;
  std::uint64_t work = 0;
};
// Original inputs and an observed read/call pair, optionally with await. This query
// observes outcomes; it grants no iterator identity, entries or region ownership.
// Nullish evidence follows the read's SSA value through copies and edge phis,
// loose equality with null/undefined and typed Boolean predicates. A check is
// a result check only on this call's successful result, on that same path.
// Outcome, entry, payload, target and SSA environment are ONE correlated state.
// A3d: per-path operand-domain comparison witnesses can discharge an exception
// edge and resolve concrete Hole equality. Catch-wide facts still account for
// every original dispatch source. Captured await replay can also retain a
// policy-qualified fact for the actual incoming exception along a single path.
// Unknown exceptions/sentinel paths stay unproved; exhaustion refuses the query.
[[nodiscard]] std::variant<CloseOutcomeRelation, CompletionRelationFailure> AnalyzeCloseOutcomeRelation(
    const abc::MethodBody&, abc::ProfileId, std::uint64_t frame_size,
    const ExceptionFlow&, const ExceptionSsa&, CloseOutcomeQuery,
    std::span<const CompletionEntry>, std::span<const CompletionExit>,
    CompletionReplay = CompletionReplay::kAwaits, const CompletionRelationInputs* = nullptr);
// Observed roles are re-derived and the relation is recomputed with the
// opposite worklist order. Optional shared facts come from immutable raw
// inputs. Producer outcomes and predicate evidence are never trusted.
[[nodiscard]] std::variant<CompletionRelationCost, CompletionRelationFailure> VerifyCloseOutcomeRelation(
    const abc::MethodBody&, abc::ProfileId, std::uint64_t frame_size,
    const ExceptionFlow&, const ExceptionSsa&, CloseOutcomeQuery,
    std::span<const CompletionEntry>, std::span<const CompletionExit>,
    const CloseOutcomeRelation&, CompletionReplay = CompletionReplay::kAwaits,
    const CompletionRelationInputs* = nullptr);
}  // namespace abcd::analysis
#endif
