// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RESULT_STAGE_EXPRESSIONS_H_
#define ABCD_SOURCE_RESULT_STAGE_EXPRESSIONS_H_

#include "exception_result_stages.h"
#include "expression_forest.h"
#include "tree_checks.h"
#include <limits>

namespace abcd::source {
enum class ResultStageUse : std::uint8_t { kValue, kReference };
// Construction-only owner of normal-result assignments. The caller supplies a
// freshly verified IndexExceptionResultStages result and pre-admitted expression
// capacity. Preserve the original RHS node: operations/results correspond to it,
// while the returned enclosing expression belongs to its consuming value site.
// Publication still requires original-copy coverage and independent source-flow
// value/count/order checks. A Reference cannot be replaced by an assignment's
// value (notably a member callee); its surrounding lowering must preserve it.
class ResultStageExpressions {
 public:
  ResultStageExpressions(const ExceptionResultStageIndex& index, ExpressionForest& forest,
      TreeCheckBudget& budget)
      : index_(index), forest_(forest) {
    budget.Array(assignments_, index.writes.size());
  }
  ResultStageExpressions(const ResultStageExpressions&) = delete;
  ResultStageExpressions& operator=(const ResultStageExpressions&) = delete;
  ExprId Emit(analysis::OpId producer, ExprId value, TreeOriginId origin, ResultStageUse use, TreeCheckBudget& budget) {
    budget.Step(); Need(producer.value < index_.producers.size());
    const auto range = index_.producers[producer.value];
    if (!range.count) return value;
    Need(use == ResultStageUse::kValue);
    return EmitWrites(range, producer, value, origin, budget);
  }
  ExprId EmitInvocation(std::size_t write, ExprId value, TreeOriginId origin, TreeCheckBudget& budget) {
    Need(write >= index_.invocation.first && write - index_.invocation.first < index_.invocation.count);
    return EmitWrites({write, 1}, std::nullopt, value, origin, budget);
  }
  // Flat index order lets original-copy coverage refer to one physical node.
  // Missing or duplicate producers are construction failures, not omissions.
  std::vector<ExprId> Finish(TreeCheckBudget& budget) const {
    std::vector<ExprId> result; budget.Array(result, assignments_.size());
    for (std::size_t i = 0; i < assignments_.size(); ++i) {
      budget.Step(); Need(assignments_[i].has_value()); result[i] = *assignments_[i];
    }
    return result;
  }
 private:
  ExprId EmitWrites(ExceptionResultWriteRange range, std::optional<analysis::OpId> producer,
      ExprId value, TreeOriginId origin, TreeCheckBudget& budget) {
    Need(value.value < forest_.expressions.size() && origin.value < forest_.origins.size());
    Need(range.first <= index_.writes.size() && range.count <= index_.writes.size() - range.first);
    // Check the whole enclosure before appending. Catch storage must retain
    // its own typed identity, never borrow a parameter/cell/result binding.
    for (std::size_t j = 0; j < range.count; ++j) {
      budget.Step(); const auto i = range.first + j; const auto& write = index_.writes[i];
      Need(write.producer == producer && !assignments_[i] && write.slot.value < forest_.bindings.catch_slots.size());
      const auto symbol = forest_.bindings.catch_slots[write.slot.value];
      Need(symbol.value < forest_.bindings.symbols.size());
      const auto* slot = std::get_if<CatchSlotBinding>(&forest_.bindings.symbols[symbol.value]);
      Need(slot && slot->slot == write.slot);
    }
    RequireTree(forest_.expressions.size() <= std::numeric_limits<std::uint32_t>::max() &&
        range.count <= forest_.expressions.capacity() - forest_.expressions.size() &&
        range.count <= std::numeric_limits<std::uint32_t>::max() - forest_.expressions.size(),
        TreeStructureError::kResourceLimit);
    // Inner-to-outer assignment order follows the canonical physical index.
    // If evaluating value throws, no assignment commits. Every successful
    // assignment yields precisely that same value, including object identity.
    for (std::size_t j = 0; j < range.count; ++j) {
      budget.Step(); const auto i = range.first + j;
      const auto symbol = forest_.bindings.catch_slots[index_.writes[i].slot.value];
      const ExprId assignment{static_cast<std::uint32_t>(forest_.expressions.size())};
      forest_.expressions.push_back({AssignmentExpr{SymbolTarget{symbol}, value}, origin});
      assignments_[i] = assignment; value = assignment;
    }
    return value;
  }
  static void Need(bool ok) { RequireTree(ok, TreeStructureError::kOwnership); }
  const ExceptionResultStageIndex& index_;
  ExpressionForest& forest_;
  std::vector<std::optional<ExprId>> assignments_;
};
}  // namespace abcd::source
#endif
