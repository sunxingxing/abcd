// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "numeric_update_recovery.h"
#include "flow_dominance.h"
namespace abcd::source {
void VerifyNumericUpdateRecovery(const FunctionTree& tree, const RecoveryFlow& flow, TreeCheckBudget& budget) {
  if (!flow.original || flow.original->numeric_updates.empty()) return;
  using Error = TreeStructureError;
  std::vector<std::optional<FlowPoint>> writes;
  budget.Array(writes, tree.symbols.size());
  bool any = false;
  for (const auto& pair : flow.original->numeric_updates) {
    budget.Step();
    // Normal scheduling retains its existing independently verified use-order
    // proof, including correlated selected paths. Phased proposals defer this
    // obligation to the current writeback proof; raw dominance must not replace
    // the older proof for candidates which did not use this proposal route.
    switch (pair.reads) {
      case NumericReadOrder::kOriginalSchedule: continue;
      case NumericReadOrder::kSourceWriteback: break;
    }
    RequireTree(pair.syntax.symbol.value < writes.size() && pair.update.value < flow.original_actions.size(), Error::kOwnership);
    const auto& action = flow.original_actions[pair.update.value];
    if (!action || !action->normal) continue; // A replaced update has no retained raw port.
    auto& write = writes[pair.syntax.symbol.value];
    // Tree operand/flow verification already proves one exclusive scratch per
    // pair. Current storage aliases do not change the source symbol's identity.
    RequireTree(!write, Error::kOwnership);
    write = action->normal; any = true;
  }
  if (!any) return;
  auto analyzed = AnalyzeFlowDominance(flow, budget.Remaining());
  if (const auto* error = std::get_if<Error>(&analyzed)) throw *error;
  const auto& order = std::get<FlowDominance>(analyzed);
  budget.Admit(order.allocated_bytes, 1); budget.Step(order.work);
  for (const auto& reference : flow.references) {
    budget.Step();
    if (reference.kind != FlowReferenceKind::kRead) continue;
    const auto* expression = std::get_if<ExprId>(&reference.site);
    if (!expression) continue;
    const auto* read = std::get_if<SymbolExpr>(&tree.expressions[expression->value].expression);
    // The update's own GetValue consumes its pre-conversion input. Only later
    // SymbolExpr occurrences transport the increment/decrement's new result.
    if (!read || !writes[read->symbol.value]) continue;
    if (!order.tree.nodes[reference.point.value].begin) continue;
    RequireTree(order.Dominates(*writes[read->symbol.value], reference.point), Error::kOwnership);
  }
}
}
