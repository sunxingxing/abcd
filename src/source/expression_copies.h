#ifndef ABCD_SOURCE_EXPRESSION_COPIES_H_
#define ABCD_SOURCE_EXPRESSION_COPIES_H_

#include "expression_forest.h"

namespace abcd::source {
struct ExceptionResultStageIndex;
struct ForOfEmissionView;
struct ForInEmissionView;
// Internal construction step after verified evaluation/binding and capacity
// admission. Appends exclusively owned copy expressions and synthetic origins;
// Transfers checked phi-expression ownership; selected logical edges are
// consumed by the enclosing expression. No allocations beyond admitted vectors.
// Failure leaves an unpublished partial forest, which the caller must discard.
[[nodiscard]] std::variant<std::uint64_t, ExpressionFailure>
AppendCopyExpressions(const analysis::ValueProgram& graph,
                      const EvaluationPlan& evaluation,
                      ExpressionForest& forest, FunctionOwnerId owner,
                      CallableKind callable, std::uint64_t work,
                      std::span<const std::uint8_t> selected_edges = {},
                      const ExceptionResultStageIndex* results = nullptr,
                      const ForOfEmissionView* iteration = nullptr,
                      const ForInEmissionView* enumeration = nullptr);
}  // namespace abcd::source
#endif
