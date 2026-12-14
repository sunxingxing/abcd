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
enum class ReadableBranch : std::uint8_t { kKeep, kDropElse, kInvert };
struct ReceiverInitializer {
  StmtId statement;
  ExprId assignment;
  SymbolId binding;
  bool operator==(const ReceiverInitializer&) const = default;
};
struct ReadableStatements {
  std::vector<ReceiverInitializer> receivers;
  std::vector<StmtId> receiver_declarations;
  std::vector<ReadableGuard> guards;
  std::vector<ReadableBranch> branches;
  std::vector<std::uint8_t> plain_breaks, omit_labels, omit_snapshots;
  // `continue` in tail position of its own loop's body: equivalent to falling
  // off the end of the body (both run the update/test, then the next iteration).
  std::vector<std::uint8_t> omit_continues;
  std::vector<std::optional<ExprId>> switch_values;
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
