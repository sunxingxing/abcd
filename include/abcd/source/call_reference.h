// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CALL_REFERENCE_H_
#define ABCD_SOURCE_CALL_REFERENCE_H_
#include "abcd/analysis/value_ir.h"
#include "abcd/source/evaluation_kind.h"
namespace abcd::source {
enum class CallReferenceError : std::uint8_t {
  kNotPropertyResult, kNotInline, kSharedCallee, kJoinedReference, kReceiverIdentity,
  kSavedAcrossEffect
};
enum class GuardedCallError : std::uint8_t { kIdentity, kUse, kOrder, kReference, kCatchState, kCorrespondence };
struct GuardedCallFailure {
  GuardedCallError kind = GuardedCallError::kOrder;
  analysis::OpId call, read, guard;
  analysis::UseId use;
  std::optional<abc::CodeOffset> read_pc, read_working_pc, guard_pc, guard_working_pc;
  bool operator==(const GuardedCallFailure&) const = default;
};
// Which check of the phased selection route refused this call, and at which
// operation. Diagnostic only: nothing reads it to decide placement.
enum class CallRouteGate : std::uint8_t {
  kConsumerShape, kCalleeShape, kCalleeNotRoot, kLocalStage, kSplitCatch,
  kPrefixEntry, kPrefixLocalStage, kPrefixImpure, kPrefixCatch, kPrefixEvent, kPrefixEdge, kPrefixUnfinished,
  kScope, kNestedArm, kParentSelection,
  kLaterEntry, kLaterLocalStage, kLaterCatch, kLaterEvent, kLaterEdge, kLaterUnfinished
};
struct CallRouteRefusal {
  CallRouteGate gate = CallRouteGate::kCalleeShape;
  std::optional<analysis::OpId> at;
  std::optional<EvaluationKind> at_kind;
  bool operator==(const CallRouteRefusal&) const = default;
};
// Diagnostic evidence only; never an admission certificate or a rewrite hint.
struct CallReferenceEvidence {
  CallReferenceError kind;
  analysis::OpId call;
  std::optional<analysis::OpId> property;
  std::optional<EvaluationKind> placement;
  std::optional<TemporaryReason> temporary;
  std::optional<analysis::UseId> consumer;
  std::optional<GuardedCallFailure> checked;
  std::optional<CallRouteRefusal> route;
  bool operator==(const CallReferenceEvidence&) const = default;
};
}  // namespace abcd::source
#endif
