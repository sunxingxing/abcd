// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_COPY_OBSERVATIONS_H_
#define ABCD_ANALYSIS_COPY_OBSERVATIONS_H_

#include "abcd/analysis/detail/idf_scratch.h"
#include "abcd/analysis/value_simplify.h"
#include "value_edits.h"

#include <stdexcept>

namespace abcd::analysis {
// Enumerate terminal occurrences through live, effect-free register copies.
// Verified def-use and availability make this a forest with one source per
// copy. A phi input is still an observation on its own edge. Callers decide
// which observations their effect/ownership proof can admit.
template<class Observer>
[[nodiscard]] std::variant<std::uint64_t, ValueSimplifyError> VisitCopyObservations(
    const ValueProgram& graph, ValueId root, SemanticBudget budget, Observer&& observe) {
  using Error = ValueSimplifyError;
  try {
    detail::IdfScratch scratch(budget.bytes);
    std::pmr::vector<ValueId> pending(&scratch);
    if (graph.values[root.value].first_use) pending.push_back(root);
    std::uint64_t work = 0;
    for (std::size_t i = 0; i < pending.size(); ++i) {
      for (auto next = graph.values[pending[i].value].first_use; next;
           next = graph.uses[next->value].next) {
        if (work == budget.work) return Error::kWorkLimit;
        ++work;
        const auto& use = graph.uses[next->value];
        if (use.life != ValueLife::kLive) continue;
        if (const auto* owner = std::get_if<OpId>(&use.owner)) {
          const auto& op = graph.ops[owner->value];
          if (op.life == ValueLife::kLive && op.result && op.use_count == 1 &&
              op.first_use == *next && std::holds_alternative<ValueCopy>(op.operation) &&
              CanErasePureOp(op)) {
            if (graph.values[op.result->value].first_use) pending.push_back(*op.result);
            continue;
          }
        }
        observe(*next, use);
      }
    }
    return work;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::analysis

#endif  // ABCD_ANALYSIS_COPY_OBSERVATIONS_H_
