// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_READABLE_STATEMENTS_H_
#define ABCD_SOURCE_READABLE_STATEMENTS_H_
#include <string_view>
#include "binding_initializer.h"
#include "loop_syntax.h"
#include "nullish_syntax.h"
namespace abcd::source {
enum class ReadableGuard : std::uint8_t {
  kNone, kNoCertificate, kBinding, kRhsEffect, kProjection, kRemove
};
enum class ReadableBranch : std::uint8_t { kKeep, kDropElse, kInvert,
  kGuardSuffix, kGuardGroup, kPredicateTerm, kDisjunct, kNegatedDisjunct, kDispatch, kCase, kCaseList,
  kGuardReturn, kMoved, kFlipChain, kEndThen, kEndElse,
  kExitTail, kGuardTransfer, kGuardTail, kReturn, kReturnTrue, kReturnFalse, kReturnNull, kLoopExit, kRelocate, kDetached, kTrySuccess, kFlat,
  kSelectionScope, kSelectLiteral, kSelectionStore, kSelectedStore,
  kMatchScope, kMatchTest, kMatchBody, kMatchLoop, kMatchBreak, kSharedCondition, kTerminalTerm, kTerminalLeaf, kSearchMiss, kSearchElse, kPropagateMatch, kPropagateSelection,
  kMatchNext, kMatchThen, kRelocateJoin, kJoinedArms, kJoinedArmsExit, kJoinedTerminal, kJoinedDecision, kSkipJoin, kReturnStored,
  kGuardCase, kCaseKey, kCaseTail, kTransferCase, kInlineTransfer, kElseLink, kElseSuffix, kContinue, kActionContinue, kConsumedSelector, kReturnLocal, kThrowLocal,
  kChoiceGate, kChoiceElse, kChoiceTest, kChoiceInverse,
  kFallthroughReturn, kNextIteration, kLeaveSwitch, kDetachedReturn, kDetachedThrow, kDetachedContinue, kDetachedActionContinue, kDetachedBreak, kDetachedForward, kDeadReturn, kSharedStore, kTerminalAtExit, kForwardExit, kBreakAtJoin, kNegatedChain,
  kFallthroughCases, kFallthroughDispatch, kFallthroughHead, kFallthroughKey, kFallthroughDefault, kSwitchExit, kRelocatedElseIf, kSharedCompletion };
constexpr bool IsJoinedBranch(ReadableBranch branch) {
  return branch == ReadableBranch::kJoinedArms || branch == ReadableBranch::kJoinedArmsExit ||
         branch == ReadableBranch::kJoinedTerminal;
}
// These branches own a continuation outside the emitted if. An enclosing
// else cannot present them as a single unbraced statement.
constexpr bool RequiresElseBlock(ReadableBranch branch) {
  return IsJoinedBranch(branch) || branch == ReadableBranch::kEndThen ||
      branch == ReadableBranch::kEndElse || branch == ReadableBranch::kTransferCase ||
      branch == ReadableBranch::kGuardReturn || branch == ReadableBranch::kGuardTail;
}
struct ReceiverInitializer {
  StmtId statement;
  ExprId assignment;
  SymbolId binding;
  bool operator==(const ReceiverInitializer&) const = default;
};
// The printer and its independent verifier consume these by statement ID.
// Keep the common decisions in one row and the rare switch payload separate.
struct ReadableStatement {
  ReadableGuard guard = ReadableGuard::kNone;
  ReadableBranch branch = ReadableBranch::kKeep;
  bool plain_break : 1 = false;
  bool omit_label : 1 = false;
  bool omit_snapshot : 1 = false;
  // A tail continue and falling off the loop body both execute the update/test.
  bool omit_continue : 1 = false;
  bool join_next : 1 = false;
  bool join_previous : 1 = false;
  bool next_case : 1 = false;
  bool trailing_case : 1 = false;
  bool omit_break : 1 = false;
  bool exit_in_alternate : 1 = false;
  bool stop_case : 1 = false;
  bool flat_case : 1 = false;
  bool grouped_case : 1 = false;
  bool default_test : 1 = false;
  bool case_in_alternate : 1 = false;
  bool selector_on_right : 1 = false;
  bool dispatch_rejected : 1 = false;
  bool Detached() const {
    return branch == ReadableBranch::kDetached || branch == ReadableBranch::kDetachedReturn ||
           branch == ReadableBranch::kDetachedContinue || branch == ReadableBranch::kDetachedActionContinue ||
           branch == ReadableBranch::kDetachedBreak ||
           branch == ReadableBranch::kDetachedForward || branch == ReadableBranch::kDetachedThrow;
  }
  bool operator==(const ReadableStatement&) const = default;
};
struct ReadableStatements {
#ifdef ABCD_TRACE_EXIT_RECOVERY
  // Indexed by the physical label, never by its temporary group owner.
  struct ExitEvidence {
    enum class Guard { kInactive, kProtected, kLayout, kNoTail, kIncomplete, kComplete };
    struct Refusal {
      std::string_view reason = "none";
      std::optional<StmtId> witness;
      bool operator==(const Refusal&) const = default;
    };
    Refusal guard_list, fallthrough;
    Guard guard = Guard::kInactive;
    std::uint32_t required = 0, staged = 0;
    std::optional<StmtId> group;
    std::uint32_t joint = 0;
    long long remaining = 0;
    bool operator==(const ExitEvidence&) const = default;
  };
  std::vector<ExitEvidence> exit_evidence;
#endif
  std::vector<ReceiverInitializer> receivers;
  std::vector<StmtId> receiver_declarations;
  std::vector<ReadableStatement> statements;
  // Rare cross-statement continuations. Indexed by the original statement.
  std::vector<StmtId> continuation;
  bool match_binding = false;
  // A grouped case can mix key === selector and selector === key.
  // Allocate only when a grouped leaf needs its operands reversed.
  std::vector<bool> reversed_case_operands;
  bool SelectorOnRight(ExprId leaf) const {
    return !reversed_case_operands.empty() && reversed_case_operands[leaf.value];
  }
  std::vector<std::optional<ExprId>> switch_values;
  std::optional<ExprId> SwitchValue(StmtId id) const {
    return switch_values.empty() ? std::nullopt : switch_values[id.value];
  }
  bool operator==(const ReadableStatements&) const = default;
};
// Printer-only equivalences over the final, independently verified projections.
// No recovery/ownership permission is granted to a tree by this certificate.
[[nodiscard]] ReadableStatements BuildReadableStatements(const FunctionTree&,
    const BindingInitializers&, const NullishSyntax&, const LoopSyntax&,
    const OriginalFlow*);
[[nodiscard]] bool VerifyReadableStatements(const FunctionTree&,
    const BindingInitializers&, const NullishSyntax&, const LoopSyntax&,
    const OriginalFlow*, const ReadableStatements&);
}
#endif
