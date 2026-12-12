// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_COPY_OBSERVATIONS_H_
#define ABCD_ANALYSIS_COPY_OBSERVATIONS_H_

#include <memory_resource>
#include "abcd/analysis/value_simplify.h"
#include "value_edits.h"

#include <stdexcept>

namespace abcd::analysis {
// Enumerate terminal occurrences through live, effect-free register copies.
// Verified def-use and availability make this a forest with one source per
// copy. A phi input is still an observation on its own edge. Callers decide
// which observations their effect/ownership proof can admit.
template<class Observer>
[[nodiscard]] std::variant<std::monostate, ValueSimplifyError> VisitCopyObservations(
    const ValueProgram& graph, ValueId root, Observer&& observe) {
  using Error = ValueSimplifyError;
  try {
    std::pmr::memory_resource& scratch = *std::pmr::new_delete_resource();
    std::pmr::vector<ValueId> pending(&scratch);
    if (graph.values[root.value].first_use) pending.push_back(root);
    for (std::size_t i = 0; i < pending.size(); ++i) {
      for (auto next = graph.values[pending[i].value].first_use; next;
           next = graph.uses[next->value].next) {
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
    return std::monostate{};
  } catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::analysis

#endif  // ABCD_ANALYSIS_COPY_OBSERVATIONS_H_
