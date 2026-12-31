// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_LOOP_SYNTAX_H_
#define ABCD_SOURCE_LOOP_SYNTAX_H_
#include "packed_columns.h"
#include "tree_structure.h"
namespace abcd::source {
struct NullishSyntax;
// Object destructuring owns both the printed statement and the operations
// subsumed by that statement. Neither can move into an expression list.
struct LoopObjectRestOwners {
  std::span<const std::optional<std::uint32_t>> anchors;
  std::span<const std::optional<ExprId>> elisions;
};
// A statement prefix expressible as ordered effects and a Boolean normal
// completion and one typed transfer owner (break or continue).
// This is a syntax domain, not an opcode/effect whitelist: every expression,
// including await/yield/getters, retains its complete existing occurrence.
enum class LoopCompletionTransfer : std::uint8_t { kBreak, kContinue };
struct LoopCompletionMeaning {
  bool expressible = false;
  bool normal = false;
  std::optional<StmtId> exit;
  std::optional<bool> literal;
  LoopCompletionTransfer transfer = LoopCompletionTransfer::kBreak;
};
struct LoopConditionSyntax {
  std::uint32_t header_count;
  // A branch's continuing arm remains an original block in the loop body.
  // Its complementary arm must complete only with the owned loop break.
  std::optional<StmtId> body;
  // Header and residual statements share this original block. Only
  // singleton, unlabelled, binding-free wrappers may separate it from
  // the loop body. The flow graph retains those scope entries.
  StmtId header;
};
struct LoopTransitionSyntax { StmtId block; std::uint32_t first; std::uint32_t end; };
struct LoopInitializerRoot { StmtId statement; BlockBoundary boundary; };
struct LoopInitializerSyntax { std::uint32_t first; std::uint32_t end; };
// Printing uses only the truth of a literal and the presence of a transfer.
// Nullish effect sequences can use these facts even in a loop-free method.
struct LoopHeaderFacts {
  bool exits : 1 = false;
  bool known : 1 = false;
  bool value : 1 = false;
  // A local break in the final decision reaches the body. Falling
  // through reaches the explicit loop break instead.
  bool local_gate : 1 = false;
  bool invert_completion : 1 = false;

  std::optional<bool> Literal() const {
    if (!known) return std::nullopt;
    return static_cast<bool>(value);
  }
};
struct LoopSyntax {
  bool syntax_only_iteration = false;
  std::vector<LoopHeaderFacts> headers;
  LoopHeaderFacts Header(StmtId id) const {
    return headers.empty() ? LoopHeaderFacts{} : headers[id.value];
  }
  PackedColumn<std::optional<LoopConditionSyntax>> conditions;
  PackedColumn<std::optional<LoopTransitionSyntax>> transitions;
  PackedColumn<std::optional<std::uint32_t>> tail_starts;
  std::vector<LoopInitializerRoot> initializer_roots;
  PackedColumn<std::optional<LoopInitializerSyntax>> initializers;
  PackedColumn<std::optional<StmtId>> initializer_owners;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
// Project the already verified tree's completion algebra into while/for syntax.
// Sequencing is comma/short-circuit AND, decisions are conditional expressions;
// no value/phi/effect reordering, duplicated subtrees or inferred transfer targets.
// Crossed blocks must bind no names and own no label. Declaration/try/return/
// continue in headers remain statements. Transition programs can contain only
// their exact owned continue; all other completions stay in the original body.
// Declaration/try prefixes lack an expression representation of scope/handlers.
// These are coverage gaps, not VM invariants. Disjoint prefix/transition scans
// plus an indexed def-use closure cost O(N + R log N) time and O(N) storage,
// N = statement/expression/child/symbol/scope counts, R = dependency reads.
// Independent of arena/CFG/register layout; no per-variable graph walks.
// Initializer roots form a disjoint entry stream through transparent blocks.
// A shared write census selects condition-read bindings written inside the loop;
// prior definitions/intervening effects retain source order and exact ownership.
[[nodiscard]] std::variant<LoopSyntax, TreeStructureError>
PlanLoopSyntax(const FunctionTree& tree, const NullishSyntax* nullish = nullptr,
    LoopObjectRestOwners rests = {});
// Internal continuation ownership and carried-binding dependency projection.
// Moves an ordered program, never an opcode or a numeric-update pattern.
void PlanLoopTransitions(const FunctionTree&, LoopSyntax&, std::span<const std::uint8_t> bound,
    std::span<const LoopCompletionMeaning> meanings);
// Entry expressions retain their ordered occurrences and scope/handler owner.
// Transparent blocks can separate roots from the loop; no same-block premise.
void PlanLoopInitializers(const FunctionTree&, LoopSyntax&, std::span<const std::uint8_t> bound,
    std::span<const LoopCompletionMeaning> meanings);
}
#endif
