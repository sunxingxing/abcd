// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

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
// consumed by the enclosing expression. The expression arena grows against
// the caller's live allowance. Other writes use their admitted vectors.
// Failure leaves an unpublished partial forest, which the caller must discard.
[[nodiscard]] std::variant<std::uint64_t, ExpressionFailure>
AppendCopyExpressions(const analysis::ValueProgram& graph,
                      const EvaluationPlan& evaluation,
                      ExpressionForest& forest, FunctionOwnerId owner,
                      CallableKind callable, std::size_t& available, std::uint64_t work,
                      std::span<const std::uint8_t> selected_edges = {},
                      const ExceptionResultStageIndex* results = nullptr,
                      const ForOfEmissionView* iteration = nullptr,
                      const ForInEmissionView* enumeration = nullptr);
// Lower the same normal schedule directly into an enclosing operand. The
// caller consumes the returned assignments in order and owns this edge.
EdgeExpressions AppendSelectedEdgeCopies(const analysis::ValueProgram&,
    const EvaluationPlan&, ExpressionForest&, FunctionOwnerId, CallableKind,
    std::size_t bundle, std::size_t& available, std::uint64_t& work,
    const ForOfEmissionView*, const ForInEmissionView*);
}  // namespace abcd::source
#endif
