// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "member_definitions.h"
#include "../analysis/value_edits.h"

namespace abcd::source {
// A naming flag of false does not make the key a string constant. Admit
// a saved receiver call only when its actual result has one direct use.
// Keep the call in the ordinary effect graph, including its abrupt exit.
inline std::optional<analysis::OpId> AccessorKeyCall(
    const analysis::ValueProgram& graph, analysis::UseId key) {
  using namespace analysis;
  if (!graph.phases.empty() || key.value >= graph.uses.size()) return {};
  const auto& use = graph.uses[key.value];
  const auto* owner = std::get_if<OpId>(&use.owner);
  if (!owner || owner->value >= graph.ops.size()) return {};
  const auto& install = graph.ops[owner->value];
  if (!std::holds_alternative<ValueDefineAccessor>(install.operation) || install.use_count != 5 ||
      install.first_use.value > graph.uses.size() || graph.uses.size() - install.first_use.value < 5 ||
      install.first_use.value + 1 != key.value) return {};
  const auto& flag = graph.uses[install.first_use.value + 4];
  if (flag.role != OperandRole::kNameFlag || flag.purpose != ReadPurpose::kProtocol) return {};
  const auto* literal = &flag.operand;
  if (const auto* id = std::get_if<ValueId>(literal)) {
    if (id->value >= graph.values.size()) return {};
    const auto* source = std::get_if<OpResult>(&graph.values[id->value].origin);
    if (!source || source->op.value >= graph.ops.size()) return {};
    const auto& copy = graph.ops[source->op.value];
    if (!std::holds_alternative<ValueCopy>(copy.operation) || copy.use_count != 1 ||
        copy.first_use.value >= graph.uses.size() || !CanErasePureOp(copy)) return {};
    literal = &graph.uses[copy.first_use.value].operand;
  }
  if (*literal != ValueOperand{SpecialValue::kFalse}) return {};
  const auto* value = std::get_if<ValueId>(&use.operand);
  if (use.life != ValueLife::kLive || use.role != OperandRole::kKey ||
      use.purpose != ReadPurpose::kOperand || use.previous || use.next ||
      !value || value->value >= graph.values.size()) return {};
  const auto& definition = graph.values[value->value];
  const auto* result = std::get_if<OpResult>(&definition.origin);
  if (definition.life != ValueLife::kLive || definition.first_use != key ||
      !result || result->op.value >= graph.ops.size()) return {};
  const auto& op = graph.ops[result->op.value];
  const auto* call = std::get_if<ValueInvoke>(&op.operation);
  if (!call || op.life != ValueLife::kLive || op.result != *value ||
      call->receiver != InvokeReceiver::kExplicit || call->form != CallArgumentForm::kRegisters ||
      op.use_count < 2 || op.use_count - 2 != call->arguments ||
      op.first_use.value > graph.uses.size() || op.use_count > graph.uses.size() - op.first_use.value)
    return {};
  for (std::uint32_t i = 0; i < op.use_count; ++i) {
    const auto& operand = graph.uses[op.first_use.value + i];
    if (operand.life != ValueLife::kLive || operand.owner != decltype(operand.owner){result->op} ||
        std::holds_alternative<ValueId>(operand.operand) != (i < 2)) return {};
  }
  return result->op;
}
}  // namespace abcd::source
