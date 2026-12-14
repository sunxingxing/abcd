// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_NULLISH_SYNTAX_H_
#define ABCD_SOURCE_NULLISH_SYNTAX_H_
#include "tree_structure.h"
namespace abcd::source {
struct NullishEffectId {std::uint32_t value;bool operator==(const NullishEffectId&)const=default;};
struct NullishEffectSequence {NullishEffectId first,second;};
// Keep the owner of a full expression statement so later binding projection
// can apply its statement-level replacement or omission at this occurrence.
struct NullishExpressionEffect { ExprId expression; StmtId statement; };
using NullishEffect = std::variant<ExprId, StmtId, NullishEffectSequence, NullishExpressionEffect>;
// Keep the whole original postfix spine, including calls. Only access begins
// optional evaluation; later links remain mandatory (x?.f().a must throw when
// f returns nullish). Access may be a member or an indirect value invocation.
struct OptionalMemberSyntax {
  ExprId member, base, access;
  std::optional<NullishEffectId> effects;
  std::optional<ExprId> guarded_prefix;
  // Earlier eager formation already established these private copies.
  std::optional<ExprId> redundant_prefix;
};
// Retain the original call/arguments. A member call guards its receiver and
// keeps its reference; a value call guards the stored callable and stays indirect.
struct OptionalCallSyntax {
  ExprId call, base;
  std::optional<ExprId> prefix, access;
  std::optional<NullishEffectId> effects;
  // Original sequence enclosing this postfix expression on the non-nullish
  // arm. Print its prefixes before the original first call argument.
  std::optional<ExprId> guarded_prefix;
  std::optional<ExprId> redundant_prefix;
};
struct NullishFallbackSyntax { ExprId value; ExprId fallback; };
enum class NullishForm : std::uint8_t { kOptionalMember, kOptionalCall, kFallback };
using NullishRoot = std::variant<ExprId, StmtId>;
using OptionalPrefix = std::variant<OptionalMemberSyntax, OptionalCallSyntax>;
// Compose independent nullish domains through a private result binding. The
// continuation keeps its own projection; input receives the preceding guard.
struct OptionalContinuationSyntax {
  ExprId result;
  NullishRoot continuation;
  ExprId input, base;
  std::optional<ExprId> formation;
  NullishForm form;
  OptionalPrefix prefix;
};
using NullishProjection = std::variant<OptionalMemberSyntax, OptionalCallSyntax, NullishFallbackSyntax, OptionalContinuationSyntax>;
struct NullishExpressionPrefix {
  ExprId first, predicate;
};
enum class NullishStatementForm : std::uint8_t { kExpression, kProgram };
struct GuardedCallCompletion {
  NullishEffectId skipped, taken;
  // Both paths can reduce to copies retired by binding allocation.
  bool needs_activation = true;
};
struct JoinedOptionalInvocation {
  ExprId base;
  std::uint32_t first_member, member_count;
};

// Native nullish syntax over an unchanged verified expression/statement tree.
// Tests refer to one binding/receiver domain. An ordered reference-forming
// expression is retained as the base; keys/getters/calls keep their ownership.
struct NullishSyntax {
  std::vector<NullishEffect> effects;
  std::vector<std::optional<NullishProjection>> projections;
  // Original leading comma operands still execute before every outcome of
  // the optional expression, including the short-circuited outcomes.
  std::vector<std::optional<NullishExpressionPrefix>> expression_prefixes;
  std::vector<std::optional<ExprId>> omitted_by;
  std::vector<std::optional<ExprId>> omitted_properties_by;
  std::vector<std::optional<NullishProjection>> statement_projections;
  // Representative store. A route-local destination may replace another
  // only when its private uses and all outgoing values have been checked.
  std::vector<std::optional<ExprId>> statement_assignments;
  // A common value is evaluated after the optional operation completes. It
  // is outside the nullish activation, but never outside an enclosing guard.
  std::vector<std::optional<ExprId>> statement_continuations;
  // Ordered effects shared by all normal exits of a discarded statement.
  // Allocated only for projections that keep a multi-effect continuation.
  std::vector<std::optional<NullishEffectId>> statement_tail_effects;
  // Separate normal continuations of a native optional invocation. A local
  // activation marker is set by its first argument and read after the call.
  std::vector<std::optional<GuardedCallCompletion>> guarded_call_completions;
  std::vector<std::optional<StmtId>> statement_transfers;
  std::vector<NullishStatementForm> statement_forms;
  std::vector<std::optional<StmtId>> statement_omitted_by;
  std::vector<std::optional<StmtId>> statement_expressions_by;
  std::vector<std::optional<StmtId>> statement_retained_by;
  std::vector<std::optional<StmtId>> statement_properties_by;
  // A verified native callee at a mandatory invocation. The guard's original
  // statement owns source positions for discarded private transfer stores.
  std::vector<std::optional<StmtId>> joined_calls;
  std::vector<std::optional<JoinedOptionalInvocation>> joined_optional_invocations;
  std::vector<ExprId> joined_optional_members;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  [[nodiscard]] std::size_t Storage() const;
  [[nodiscard]] bool Retains(ExprId root, ExprId child) const;
  [[nodiscard]] ExprId Base(const FunctionTree& tree, ExprId root) const;
  [[nodiscard]] NullishForm Form(ExprId root) const;
  [[nodiscard]] const NullishProjection& Projection(NullishRoot root) const;
  [[nodiscard]] bool Retains(NullishRoot root, ExprId child) const;
  [[nodiscard]] ExprId Base(const FunctionTree& tree, NullishRoot root) const;
  [[nodiscard]] NullishForm Form(NullishRoot root) const;
  [[nodiscard]] std::optional<NullishRoot> Omission(ExprId id) const;
  [[nodiscard]] std::optional<NullishRoot> Omission(StmtId id) const;
  [[nodiscard]] std::optional<NullishRoot> Omission(PropertyId id) const;
};
// Interpret predicates over the language's null/undefined/other partition.
// Discarded statements share that domain and ordered formation. Native syntax
// retains the original effect occurrence; declarations/abrupt completions and
// additional effects keep their original statements, never disappear by shape.
// Resolve arbitrary arena order with bounded worklists, never a
// fixed guard count, branch layout or per-candidate subtree replay.
[[nodiscard]] std::variant<NullishSyntax, TreeStructureError>
PlanNullishSyntax(const FunctionTree& tree);
}
#endif
