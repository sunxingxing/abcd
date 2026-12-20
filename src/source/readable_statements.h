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
  kGuardSuffix, kDisjunct, kNegatedDisjunct, kDispatch, kCase, kCaseList,
  kGuardReturn, kMoved, kFlipChain, kEndThen, kEndElse,
  kExitTail, kGuardTransfer, kGuardTail, kReturn, kReturnTrue, kReturnFalse, kReturnNull, kLoopExit, kRelocate, kDetached, kFlat,
  kMatchScope, kMatchTest, kMatchBody, kMatchLoop, kMatchBreak,
  kMatchNext, kMatchThen, kRelocateJoin, kJoinedArms, kJoinedArmsExit, kSkipJoin, kReturnStored,
  kGuardCase, kCaseKey, kCaseTail, kTransferCase, kInlineTransfer, kElseSuffix, kContinue, kReturnLocal,
  kChoiceGate, kChoiceElse, kChoiceTest, kChoiceInverse,
  kFallthroughReturn, kNextIteration };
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
