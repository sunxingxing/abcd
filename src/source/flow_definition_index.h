// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_DEFINITION_INDEX_H_
#define ABCD_SOURCE_FLOW_DEFINITION_INDEX_H_
#include "recovery_flow.h"
#include "tree_checks.h"

namespace abcd::source {
// Simultaneous private commits share one CFG point. Expanding them into a
// chain creates artificial quadratic liveness. Queries still read INCOMING
// state; all definitions at a point become available on its outgoing edges.
// Build once for the exact immutable flow passed to both sparse analyses.
class FlowDefinitionIndex {
 public:
  FlowDefinitionIndex(const RecoveryFlow& flow, TreeCheckBudget& budget) {
    budget.Array(rows_, flow.definitions.size());
    for (std::size_t i = 0; i < rows_.size(); ++i) {
      budget.Step(); const auto& definition = flow.definitions[i];
      RequireTree(definition.point.value < flow.events.size() &&
          definition.binding.value < flow.bindings.size(), TreeStructureError::kOwnership);
      rows_[i] = {definition.point, definition.binding, FlowDefinitionId{static_cast<std::uint32_t>(i)}};
    }
    std::sort(rows_.begin(), rows_.end(), [&](const auto& a, const auto& b) {
      budget.Step(); return Key(a) < Key(b);
    });
    for (std::size_t i = 1; i < rows_.size(); ++i) {
      budget.Step(); RequireTree(Key(rows_[i - 1]) != Key(rows_[i]), TreeStructureError::kOwnership);
    }
  }
  std::optional<FlowDefinitionId> Find(FlowPoint point, SymbolId binding, TreeCheckBudget& budget) const {
    const auto key = std::pair{point, binding};
    const auto at = std::lower_bound(rows_.begin(), rows_.end(), key, [&](const auto& row, const auto& wanted) {
      budget.Step(); return Key(row) < wanted;
    });
    return at != rows_.end() && Key(*at) == key ? std::optional{at->definition} : std::nullopt;
  }
 private:
  struct Row { FlowPoint point; SymbolId binding; FlowDefinitionId definition; };
  static std::pair<FlowPoint, SymbolId> Key(const Row& row) { return std::pair{row.point, row.binding}; }
  std::vector<Row> rows_;
};
}  // namespace abcd::source
#endif
