// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_DERIVED_NATIVE_PROTOCOL_H_
#define ABCD_SOURCE_DERIVED_NATIVE_PROTOCOL_H_
#include <algorithm>

#include "../analysis/value_edits.h"
#include "abcd/analysis/value_ir.h"
#include "abcd/source/source_tree.h"
namespace abcd::source {
inline std::optional<analysis::ValueId> InitializedReceiverCheckInput(
    const analysis::ValueProgram& graph, analysis::OpId id) {
  const auto& operation = graph.ops[id.value];
  const auto* check = std::get_if<analysis::ValueSuperCheck>(&operation.operation);
  if (!check || check->kind != analysis::SuperCheckKind::kRequireInitialized ||
      operation.life != analysis::ValueLife::kLive || operation.result ||
      operation.use_count != 1 || operation.first_use.value >= graph.uses.size()) return {};
  const auto& use = graph.uses[operation.first_use.value];
  const auto* operand = std::get_if<analysis::ValueId>(&use.operand);
  if (use.life != analysis::ValueLife::kLive || use.owner != decltype(use.owner){id} ||
      use.role != analysis::OperandRole::kGuardValue || use.purpose != analysis::ReadPurpose::kProtocol ||
      !operand || operand->value >= graph.values.size()) return {};
  const auto& value = graph.values[operand->value];
  if (value.life != analysis::ValueLife::kLive || !value.domain.IsLanguage()) return {};
  return *operand;
}
inline std::optional<analysis::OpId> CapturedReceiverLoad(
    const analysis::ValueProgram& graph, analysis::ValueId value) {
  const auto* result = std::get_if<analysis::OpResult>(&graph.values[value.value].origin);
  if (!result || result->op.value >= graph.ops.size()) return {};
  const auto& load = graph.ops[result->op.value];
  if (load.life != analysis::ValueLife::kLive || load.result != value ||
      !std::holds_alternative<analysis::ValueLexicalLoad>(load.operation)) return {};
  return result->op;
}
// Pinned JSFunction::Construct allocates the base receiver before body entry.
// Bind this premise to the entry SSA value, never an overwritten ABI slot.
inline bool IsInitializedGuardEntry(CallableKind callable,
                                    const analysis::ValueDefinition& value) {
  const auto* entry = std::get_if<analysis::EntryDefinition>(&value.origin);
  // The invocation function itself is always an object, including
  // when a default initializer reads it before a receiver is available.
  return entry && (std::holds_alternative<analysis::CallableEntry>(*entry) ||
      (callable == CallableKind::kBaseConstructor &&
       std::holds_alternative<analysis::ReceiverEntry>(*entry)));
}
// A phased LDA may leave a pure SSA copy between the entry and its guard.
// Inspect the actual producer and its operand, never the current ABI slot.
// One hop keeps the proof bounded even for many guards sharing a value.
inline bool IsInitializedGuardInput(CallableKind callable, const analysis::ValueProgram& graph,
                                    analysis::ValueId value) {
  if (value.value >= graph.values.size()) return false;
  const auto& definition = graph.values[value.value];
  if (definition.life != analysis::ValueLife::kLive || !definition.domain.IsLanguage()) return false;
  if (IsInitializedGuardEntry(callable, definition)) return true;
  const auto* result = std::get_if<analysis::OpResult>(&definition.origin);
  if (!result || result->op.value >= graph.ops.size()) return false;
  const auto& copy = graph.ops[result->op.value];
  if (copy.life != analysis::ValueLife::kLive || copy.result != value ||
      !std::holds_alternative<analysis::ValueCopy>(copy.operation) || !analysis::CanErasePureOp(copy) ||
      copy.use_count != 1 || copy.first_use.value >= graph.uses.size()) return false;
  const auto& use = graph.uses[copy.first_use.value];
  const auto* source = std::get_if<analysis::ValueId>(&use.operand);
  if (use.life != analysis::ValueLife::kLive || use.owner != decltype(use.owner){result->op} ||
      use.role != analysis::OperandRole::kInput || use.purpose != analysis::ReadPurpose::kOperand ||
      !source || source->value >= graph.values.size()) return false;
  const auto& entry = graph.values[source->value];
  return entry.life == analysis::ValueLife::kLive && entry.domain.IsLanguage() &&
      IsInitializedGuardEntry(callable, entry);
}
// Fresh protocol membership is checked at every consumer. The original-body
// proof additionally owns identity, execution domains and effect ordering.
inline bool IsExplicitSuperConstruction(const analysis::ValueOperation& operation) {
  if (const auto* call = std::get_if<analysis::ValueSuperCall>(&operation))
    return call->source == analysis::SuperArgumentSource::kExplicit &&
        call->callee == analysis::SuperCalleeSource::kInvocationFunction;
  return std::holds_alternative<analysis::ValueSuperSpread>(operation);
}
inline bool CheckDerivedNativeProtocol(const analysis::ValueProgram& graph,
                                const DerivedNativeProtocol& protocol) {
  const auto sorted = [&](const auto& ids) {
    for (std::size_t i = 0; i < ids.size(); ++i) {
      if (ids[i].value >= graph.ops.size() || (i && !(ids[i - 1] < ids[i])))
        return false;
    }
    return true;
  };
  if (!sorted(protocol.calls) || !sorted(protocol.returns) || !sorted(protocol.implicit_returns) ||
      !sorted(protocol.reads))
    return false;
  for (const auto id : protocol.implicit_returns) {
    if (!std::ranges::binary_search(protocol.returns, id)) return false;
  }
  for (const auto id : protocol.calls) {
    const auto& op = graph.ops[id.value];
    if (op.life != analysis::ValueLife::kLive || !IsExplicitSuperConstruction(op.operation))
      return false;
  }
  for (const auto id : protocol.returns) {
    if (graph.ops[id.value].life != analysis::ValueLife::kLive ||
        !std::holds_alternative<analysis::ValueReturn>(
            graph.ops[id.value].operation))
      return false;
  }
  for (const auto id : protocol.reads) {
    const auto& op = graph.ops[id.value];
    const auto* check = std::get_if<analysis::ValueSuperCheck>(&op.operation);
    if (op.life != analysis::ValueLife::kLive || !check ||
        check->kind != analysis::SuperCheckKind::kRequireInitialized)
      return false;
  }
  for (std::size_t i = 0; i < protocol.bindings.size(); ++i) {
    const auto binding = protocol.bindings[i];
    if (binding.guard.value >= graph.ops.size() ||
        (i &&
         !(protocol.bindings[i - 1].guard < binding.guard ||
           (protocol.bindings[i - 1].guard == binding.guard &&
            protocol.bindings[i - 1].construction < binding.construction))) ||
        !std::binary_search(protocol.calls.begin(), protocol.calls.end(),
                            binding.construction))
      return false;
    const auto& guard = graph.ops[binding.guard.value];
    const auto* check =
        std::get_if<analysis::ValueSuperCheck>(&guard.operation);
    if (guard.life != analysis::ValueLife::kLive || !check ||
        check->kind != analysis::SuperCheckKind::kRequireUninitialized ||
        std::binary_search(protocol.reads.begin(), protocol.reads.end(),
                           binding.guard))
      return false;
  }
  std::size_t calls = 0, returns = 0;
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (op.life != analysis::ValueLife::kLive) continue;
    const auto* call = std::get_if<analysis::ValueSuperCall>(&op.operation);
    if ((call && call->source == analysis::SuperArgumentSource::kExplicit) ||
        std::holds_alternative<analysis::ValueSuperSpread>(op.operation)) {
      if (calls == protocol.calls.size() || protocol.calls[calls++].value != i)
        return false;
    }
    if (std::holds_alternative<analysis::ValueReturn>(op.operation)) {
      if (returns == protocol.returns.size() ||
          protocol.returns[returns++].value != i)
        return false;
    }
  }
  return calls == protocol.calls.size() && returns == protocol.returns.size();
}
}  // namespace abcd::source
#endif
