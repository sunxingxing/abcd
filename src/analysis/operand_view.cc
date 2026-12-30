// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "operand_view.h"
#include "register_range.h"
#include "abcd/analysis/value_import.h"

namespace abcd::analysis {
std::variant<OperandView, OperandViewError> OperandView::Build(
    const SemanticInstruction& instruction) {
  std::variant<OperandView, OperandViewError> result{std::in_place_type<OperandView>, BuildKey{}};
  if (auto error = std::get<OperandView>(result).Populate(instruction))
    result.emplace<OperandViewError>(*error);
  return result;
}
OperandView OperandView::ForImport(const SemanticInstruction& instruction) {
  OperandView view{BuildKey{}};
  if (const auto error = view.Populate(instruction)) {
    auto failure = ValueImportError::kOperandMismatch;
    switch (*error) {
      case OperandViewError::kUnsupported: failure = ValueImportError::kUnsupportedOperation; break;
      case OperandViewError::kMismatch: break;
    }
    throw ValueImportFailure{failure, instruction.pc};
  }
  return view;
}
std::optional<OperandViewError> OperandView::Populate(const SemanticInstruction& instruction) {
  using Error = OperandViewError;
  if (const auto* rest = std::get_if<ObjectRest>(&instruction.operation)) {
    const auto& r = instruction.effects.normal_registers;
    // Even an empty exclusion list reads the initial Undefined sentinel.
    if (r.read_count != 1 || !std::holds_alternative<abc::RegisterId>(r.reads[0]) ||
        std::get<abc::RegisterId>(r.reads[0]) != rest->object || !r.range ||
        r.range->first != rest->first || r.range->count != rest->count ||
        !rest->count || !FitsReadRange(*r.range, r.read_count) ||
        !r.write || !std::holds_alternative<Accumulator>(*r.write))
      return Error::kMismatch;
    operands_.emplace<ObjectRest>(*rest);
    return {};
  }
  if (const auto* snapshot = std::get_if<ArgumentSnapshot>(&instruction.operation)) {
    const auto& registers = instruction.effects.normal_registers;
    constexpr auto kSnapshotEffects =
        LanguageEffect::kArgumentsRead | LanguageEffect::kAllocation;
    if (registers.read_count != 0 || !registers.range ||
        registers.range->first != snapshot->window.First() ||
        registers.range->count != snapshot->window.Count() ||
        !registers.write || !std::holds_alternative<Accumulator>(*registers.write) ||
        instruction.effects.normal != kSnapshotEffects ||
        instruction.effects.before_throw != kSnapshotEffects ||
        instruction.effects.exceptional != ExceptionalCompletion::kMayThrow)
      return Error::kMismatch;
    operands_.emplace<ArgumentWindow>(snapshot->window);
    return {};
  }
  if (const auto invocation = CallOperands::EffectsFor(instruction.operation)) {
    if (!invocation->Matches(instruction.effects)) return Error::kMismatch;
    auto result = CallOperands::Build(instruction);
    if (auto* call = std::get_if<CallOperands>(&result)) {
      operands_.emplace<CallOperands>(std::move(*call));
      return {};
    }
    switch (std::get<CallOperandError>(result)) {
      case CallOperandError::kUnsupported: return Error::kUnsupported;
      case CallOperandError::kCount:
      case CallOperandError::kSlot:
      case CallOperandError::kWrite: return Error::kMismatch;
    }
  }
  auto& scalar = operands_.emplace<ValueOperands>();
  if (const auto error = DescribeValueOperands(instruction, scalar)) {
    return *error == OperandError::kUnsupportedOperation ? Error::kUnsupported : Error::kMismatch;
  }
  return {};
}
std::uint32_t OperandView::Count() const {
  if(const auto* rest=std::get_if<ObjectRest>(&operands_))return 1+rest->count;
  if (const auto* scalar = std::get_if<ValueOperands>(&operands_)) return scalar->count;
  if (const auto* window = std::get_if<ArgumentWindow>(&operands_)) return window->Count();
  return std::get<CallOperands>(operands_).Count();
}
std::optional<InputOperand> OperandView::At(std::uint32_t index) const {
  if(const auto* rest=std::get_if<ObjectRest>(&operands_)) {
    if(index>rest->count)return {};
    return InputOperand{index?OperandRole::kArgument:OperandRole::kBase, index?abc::RegisterId{rest->first.value + (index - 1)}:rest->object,ReadPurpose::kOperand,index};
  }
  if (const auto* window = std::get_if<ArgumentWindow>(&operands_)) {
    const auto slot = window->At(index);
    if (!slot) return {};
    // The actual invocation count predicates each read. Preserve its SSA
    // dependency without licensing eager JS evaluation of absent arguments.
    return InputOperand{OperandRole::kArgument, *slot, ReadPurpose::kProtocol, index};
  }
  if (const auto* scalar = std::get_if<ValueOperands>(&operands_)) {
    if (index >= scalar->count) return {};
    return scalar->operands[index];
  }
  return std::get<CallOperands>(operands_).At(index);
}
std::optional<ScalarSlot> OperandView::Write() const {
  if (const auto* scalar = std::get_if<ValueOperands>(&operands_)) return scalar->write;
  return Accumulator{};
}

bool OperandView::MatchesResult(std::optional<ValueId> result,
                                std::span<const RegisterValue> values) const {
  const auto write = Write();
  if (!result) return !write;
  return write && result->value < values.size() &&
         MatchesOperandSlot(*write, values[result->value].slot);
}

// The generator compares fixed read roles before pairing SSA values. Project
// fixed construction from the same validated calls as import, never truncate
// a variable-length invocation to fit the scalar result.
std::variant<ValueOperands, OperandError> DescribeValueOperands(
    const SemanticInstruction& instruction) {
  ValueOperands plan;
  if (!CallOperands::FixedConstruction(instruction.operation)) {
    if (auto error = DescribeValueOperands(instruction, plan)) return *error;
    return plan;
  }
  const auto result = CallOperands::Build(instruction);
  if (const auto* error = std::get_if<CallOperandError>(&result)) {
    if (*error == CallOperandError::kCount) return OperandError::kReadCount;
    if (*error == CallOperandError::kSlot) return OperandError::kReadSlot;
    if (*error == CallOperandError::kWrite) return OperandError::kWriteSlot;
    return OperandError::kUnsupportedOperation;
  }
  const auto& call = std::get<CallOperands>(result);
  if (call.Count() > plan.operands.size()) return OperandError::kReadCount;
  for (; plan.count < call.Count(); ++plan.count)
    plan.operands[plan.count] = *call.At(plan.count);
  plan.write = Accumulator{};
  return plan;
}
}  // namespace abcd::analysis
