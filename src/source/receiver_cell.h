// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RECEIVER_CELL_H_
#define ABCD_SOURCE_RECEIVER_CELL_H_

#include "abcd/source/source_tree.h"
#include "cell_evaluation.h"
#include "evaluation_plan.h"
#include "literal_plan.h"
#include "function_context.h"

namespace abcd::source {
inline bool InitializerReceiverLoad(const FunctionContext* owner, const analysis::ValueOp& op) {
  if (!owner || !owner->InitializerSite()) return false;
  const auto& initializer = *owner->InitializerSite();
  const auto* load = std::get_if<analysis::SendableLoad>(&op.operation);
  return initializer.kind == ClassInitializerKind::kStatic && load && !load->address.depth.value &&
      initializer.sendable_receiver == load->address.slot;
}

// A read of a method's own receiver cell used only as the receiver of `super`
// member syntax. es2abc stores the receiver into a private environment slot
// when a closure captures `this` (`lda a2; stlexvar`) and then reads that slot
// for `ldsuperbyname`. In a method `this` is immutable and no source construct
// writes that slot, so the read is the native receiver: its only store in this
// function is the receiver entry, the cell is local, and every live use is the
// receiver operand of a super member read or of the call made through it.
// Constructors are excluded (a derived constructor rebinds `this`). This grants
// `this` syntax only to these receiver positions, never to ordinary uses.
inline bool IsSuperMemberRead(const analysis::ValueOp& op) {
  if (const auto* read = std::get_if<analysis::ValueNamedRead>(&op.operation))
    return read->lookup == analysis::PropertyLookup::kSuper;
  if (const auto* read = std::get_if<analysis::ValuePropertyRead>(&op.operation))
    return read->lookup == analysis::PropertyLookup::kSuper;
  return false;
}
inline bool ReceiverCellLoad(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    CallableKind callable, analysis::OpId id) {
  using namespace analysis;
  if (!IsMethodCallable(callable) || !evaluation.cells || id.value >= graph.ops.size()) return false;
  const auto& op = graph.ops[id.value];
  if (op.life != ValueLife::kLive || !std::holds_alternative<ValueLexicalLoad>(op.operation) || !op.result) return false;
  const auto& plan = evaluation.cells->cells;
  if (id.value >= plan.operations.size() || !plan.operations[id.value] ||
      plan.operations[id.value]->value >= plan.cells.size()) return false;
  const auto& cell = plan.cells[plan.operations[id.value]->value];
  if (!std::holds_alternative<AllocatedCell>(cell.storage) || cell.first > plan.accesses.size() ||
      cell.count > plan.accesses.size() - cell.first) return false;
  std::size_t stores = 0;
  for (std::uint32_t a = 0; a < cell.count; ++a) {
    const auto& access = plan.accesses[cell.first + a];
    if (access.kind != CellAccessKind::kStore) continue;
    if (++stores != 1 || access.operation.value >= graph.ops.size()) return false;
    const auto& store = graph.ops[access.operation.value];
    if (!std::holds_alternative<ValueLexicalStore>(store.operation) || store.use_count != 1 ||
        store.first_use.value >= graph.uses.size() ||
        !IsReceiverOperand(graph, graph.uses[store.first_use.value].operand)) return false;
  }
  if (stores != 1) return false;
  bool any = false;
  for (auto use = graph.values[op.result->value].first_use; use; use = graph.uses[use->value].next) {
    const auto& occurrence = graph.uses[use->value];
    if (occurrence.life != ValueLife::kLive) continue;
    const auto* owner = std::get_if<OpId>(&occurrence.owner);
    if (!owner || owner->value >= graph.ops.size()) return false;
    const auto& user = graph.ops[owner->value];
    if (IsSuperMemberRead(user) && *use == user.first_use) { any = true; continue; }
    const auto* invoke = std::get_if<ValueInvoke>(&user.operation);
    if (!invoke || invoke->receiver != InvokeReceiver::kExplicit || occurrence.role != OperandRole::kReceiver ||
        user.use_count < 2) return false;
    const auto* callee = std::get_if<ValueId>(&graph.uses[user.first_use.value].operand);
    const auto* source = callee ? std::get_if<OpResult>(&graph.values[callee->value].origin) : nullptr;
    if (!source || source->op.value >= graph.ops.size() || !IsSuperMemberRead(graph.ops[source->op.value])) return false;
    const auto& base = graph.uses[graph.ops[source->op.value].first_use.value].operand;
    const auto* same = std::get_if<ValueId>(&base);
    if (!same || *same != *op.result) return false;
    any = true;
  }
  return any;
}
}  // namespace abcd::source
#endif
