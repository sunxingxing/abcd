// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_MEMBER_INSTALLATION_H_
#define ABCD_SOURCE_MEMBER_INSTALLATION_H_

#include "abcd/source/source_tree.h"
#include "abcd/analysis/value_ir.h"
namespace abcd::source {
// A dynamic read is retained as the installation target. The creation's
// implicit home must be that exact SSA value, and only the installation
// may consume the function. No class/prototype identity is inferred.
inline MemberInstallation DynamicInstallation(const analysis::ValueProgram& graph, const analysis::ValueOp& op) {
  using namespace analysis;
  using I = MemberInstallation;
  const auto* named = std::get_if<ValueOwnWrite>(&op.operation);
  if (named ? named->kind != OwnWriteKind::kStore || named->name_setting != PropertyNameSetting::kNone ||
              op.use_count != 2 || op.result.has_value() :
      !std::holds_alternative<ValueDefineAccessor>(op.operation) || op.use_count != 5 || !op.result ||
      op.result->value >= graph.values.size() || graph.values[op.result->value].first_use) return I::kNone;
  if (op.life != ValueLife::kLive || op.first_use.value > graph.uses.size() ||
      op.use_count > graph.uses.size() - op.first_use.value) return I::kNone;
  const auto input = [&](unsigned i) -> const OperandUse& { return graph.uses[op.first_use.value + i]; };
  const auto source = [&](const ValueOperand& operand) -> const ValueOp* {
    const auto* v = std::get_if<ValueId>(&operand);
    if (!v || v->value >= graph.values.size()) return nullptr;
    const auto* result = std::get_if<OpResult>(&graph.values[v->value].origin);
    if (!result || result->op.value >= graph.ops.size()) return nullptr;
    const auto& producer = graph.ops[result->op.value];
    return producer.life == ValueLife::kLive && producer.result == *v && producer.block == op.block &&
        producer.order < op.order ? &producer : nullptr;
  };
  const auto* base = source(input(0).operand);
  const auto* read = base ? std::get_if<ValuePropertyRead>(&base->operation) : nullptr;
  if (!read || read->lookup != PropertyLookup::kObject || input(0).role != OperandRole::kBase) return I::kNone;
  auto kind = I::kMethod;
  unsigned ordinal = 1;
  if (!named) {
    const auto* flag = source(input(4).operand);
    if (input(4).previous || input(4).next || input(4).role != OperandRole::kNameFlag ||
        input(4).purpose != ReadPurpose::kProtocol ||
        !flag || !std::holds_alternative<ValueCopy>(flag->operation) || flag->use_count != 1 ||
        flag->first_use.value >= graph.uses.size() ||
        graph.uses[flag->first_use.value].operand != ValueOperand{SpecialValue::kFalse}) return I::kNone;
    if (input(2).operand == ValueOperand{SpecialValue::kUndefined}) { kind = I::kSetter; ordinal = 3; }
    else if (input(3).operand == ValueOperand{SpecialValue::kUndefined}) { kind = I::kGetter; ordinal = 2; }
    else return I::kNone;
  }
  const auto& use = input(ordinal);
  const auto* method = source(use.operand);
  if (!method || base->order >= method->order || use.previous || use.next || method->use_count != 1 || method->first_use.value >= graph.uses.size() ||
      graph.uses[method->first_use.value].role != OperandRole::kHomeObject ||
      graph.uses[method->first_use.value].purpose != ReadPurpose::kProtocol ||
      graph.uses[method->first_use.value].operand != input(0).operand) return I::kNone;
  const auto* creation = std::get_if<ValueFunctionCreation>(&method->operation);
  if (!creation || creation->kind != CreationKind::kMethod || creation->home_object != HomeObjectInput::kAccumulator ||
      (kind == I::kGetter && creation->length) || (kind == I::kSetter && creation->length > 1)) return I::kNone;
  return kind;
}
inline bool IsInstalledMethod(const analysis::ValueProgram& graph, const analysis::ValueOp& op) {
  if (!std::holds_alternative<analysis::ValueFunctionCreation>(op.operation) ||
      !op.result || op.result->value >= graph.values.size()) return false;
  const auto use = graph.values[op.result->value].first_use;
  if (!use || use->value >= graph.uses.size()) return false;
  const auto* owner = std::get_if<analysis::OpId>(&graph.uses[use->value].owner);
  return owner && owner->value < graph.ops.size() &&
      DynamicInstallation(graph, graph.ops[owner->value]) != MemberInstallation::kNone;
}

inline bool InstallationFlag(const analysis::ValueProgram& graph, const analysis::OperandUse& use, SourceContract contract) {
  if (contract != SourceContract::kLanguageSourceV10 || use.role != analysis::OperandRole::kNameFlag ||
      use.purpose != analysis::ReadPurpose::kProtocol || use.previous || use.next) return false;
  const auto* owner = std::get_if<analysis::OpId>(&use.owner);
  return owner && owner->value < graph.ops.size() &&
      DynamicInstallation(graph, graph.ops[owner->value]) != MemberInstallation::kNone;
}
}  // namespace abcd::source
#endif
