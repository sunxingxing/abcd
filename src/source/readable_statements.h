// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_READABLE_STATEMENTS_H_
#define ABCD_SOURCE_READABLE_STATEMENTS_H_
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
  kMatchScope, kMatchTest, kMatchBody, kMatchLoop, kMatchBreak, kSharedCondition, kSearchMiss, kSearchElse, kPropagateMatch, kPropagateSelection,
  kMatchNext, kMatchThen, kRelocateJoin, kJoinedArms, kJoinedArmsExit, kJoinedTerminal, kJoinedDecision, kSkipJoin, kReturnStored,
  kGuardCase, kCaseKey, kCaseTail, kTransferCase, kInlineTransfer, kElseSuffix, kContinue, kReturnLocal, kThrowLocal,
  kChoiceGate, kChoiceElse, kChoiceTest, kChoiceInverse,
  kFallthroughReturn, kNextIteration, kDetachedReturn, kDetachedThrow, kDetachedContinue, kDetachedBreak, kDetachedForward, kDeadReturn, kSharedStore, kTerminalAtExit, kForwardExit, kBreakAtJoin, kNegatedChain,
  kFallthroughCases, kFallthroughHead, kFallthroughKey, kFallthroughDefault, kSwitchExit };
constexpr bool IsJoinedBranch(ReadableBranch branch) {
  return branch == ReadableBranch::kJoinedArms || branch == ReadableBranch::kJoinedArmsExit ||
         branch == ReadableBranch::kJoinedTerminal;
}
// Used only for strict comparisons already accepted by dispatch recovery.
// Each leaf of a logical condition can have its own operand order.
inline bool CaseSelectorOnRight(const FunctionTree& tree, ExprId condition) {
  if (const auto* negation = std::get_if<UnaryExpr>(&tree.expressions[condition.value].expression))
    condition = negation->operand;
  const auto* cmp = std::get_if<BinaryExpr>(&tree.expressions[condition.value].expression);
  if (!cmp || !std::holds_alternative<SymbolExpr>(tree.expressions[cmp->right.value].expression))
    return false;
  const auto& key = tree.expressions[cmp->left.value].expression;
  return std::holds_alternative<TreeLiteral>(key) || std::holds_alternative<MemberExpr>(key);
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
           branch == ReadableBranch::kDetachedContinue || branch == ReadableBranch::kDetachedBreak ||
           branch == ReadableBranch::kDetachedForward || branch == ReadableBranch::kDetachedThrow;
  }
  bool operator==(const ReadableStatement&) const = default;
};
struct ReadableStatements {
  std::vector<ReceiverInitializer> receivers;
  std::vector<StmtId> receiver_declarations;
  std::vector<ReadableStatement> statements;
  // Rare cross-statement continuations. Indexed by the original statement.
  std::vector<StmtId> continuation;
  bool match_binding = false;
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
