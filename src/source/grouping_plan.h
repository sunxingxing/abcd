// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_GROUPING_PLAN_H_
#define ABCD_SOURCE_GROUPING_PLAN_H_

#include "tree_print_tokens.h"
#include "tree_checks.h"
#include <span>

namespace abcd::source {
enum class PrinterPolicy : std::uint8_t { kReadableV1 = 1 };
inline constexpr PrinterPolicy kReadablePrinterPolicy = PrinterPolicy::kReadableV1;
// Only the two inequality complements authorized by the readable policy.
[[nodiscard]] std::optional<analysis::BinaryOperator> ReadableNegatedEquality(
    analysis::BinaryOperator, PrinterPolicy);
// The printer follows each binding edge to retain occurrence positions.
// It only needs to know whether the chain ends in a complementable inequality.
enum class EqualityProjection : std::uint8_t { kUnseen, kVisiting, kOther, kInequality };
[[nodiscard]] std::vector<EqualityProjection> BuildEqualityProjections(
    const FunctionTree&, std::span<const std::optional<ExprId>>, PrinterPolicy = kReadablePrinterPolicy);
enum class GroupingReason : std::uint8_t {
  kNone, kPrecedence, kStatementStart, kDirective, kNoIn,
  kArrowBody, kChainBoundary, kUnknown
};
// Decisions belong to uses, not ExprIds: projection may print an expression
// in several different grammatical contexts without changing its identity.
struct GroupingContext {
  TreeOperatorContext operand;
  bool statement_start = false;
  bool directive_position = false;
  bool allow_in = true;
  bool arrow_body = false;
  bool chain_boundary = false;
};
struct GroupingOccurrence { ExprId expression; GroupingContext context; };
struct ExpressionSyntaxFacts {
  bool statement_hazard = false;
  bool string_literal = false;
  bool contains_in = false;
  bool object_literal = false;
  auto operator<=>(const ExpressionSyntaxFacts&) const = default;
};
[[nodiscard]] bool StatementIdentifierGrouping(std::u16string_view, const GroupingContext&);
[[nodiscard]] ExpressionSyntaxFacts ExpressionHeadFacts(const TreeExpression&);
struct GroupingDecision {
  GroupingReason reason = GroupingReason::kNone;
  [[nodiscard]] bool Parenthesized() const { return reason != GroupingReason::kNone; }
  auto operator<=>(const GroupingDecision&) const = default;
};
[[nodiscard]] GroupingDecision ReadableGrouping(const TreeExpression&, const GroupingContext&,
    ExpressionSyntaxFacts = {});
// Synthesized literal spelling has its own grammar (undefined prints void 0).
[[nodiscard]] GroupingDecision ReadableLiteralEnvelope(const TreeLiteral&,const TreeOperatorContext&);
struct GroupingPlan {
  PrinterPolicy policy = PrinterPolicy::kReadableV1;
  std::vector<ExpressionSyntaxFacts> facts;
  std::vector<GroupingDecision> occurrences;
};
[[nodiscard]] GroupingPlan BuildGroupingPlan(const FunctionTree&,
    std::span<const GroupingOccurrence>);
[[nodiscard]] bool VerifyGroupingPlan(const FunctionTree&,
    std::span<const GroupingOccurrence>, const GroupingPlan&);
}  // namespace abcd::source
#endif
