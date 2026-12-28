// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "call_operands.h"

#include <algorithm>
#include <limits>

namespace abcd::analysis {
namespace {
// VM call contracts read the callee once, then an explicit receiver only for
// receiver calls; newTarget is implicit and creates no extra read occurrence.
constexpr std::uint32_t kCalleeOperands = 1;
constexpr std::uint32_t kReceiverPrefix = kCalleeOperands + 1;
bool SameSlot(const ScalarSlot& left, const ScalarValue& right) {
  if (std::holds_alternative<Accumulator>(left)) return std::holds_alternative<Accumulator>(right);
  const auto* reg = std::get_if<abc::RegisterId>(&right);
  return reg && *reg == std::get<abc::RegisterId>(left);
}
bool ValidArguments(const std::variant<CallRegisters, CallRange>& arguments) {
  if (const auto* fixed = std::get_if<CallRegisters>(&arguments))
    return fixed->count <= fixed->values.size();
  const auto range = std::get<CallRange>(arguments);
  return range.count == 0 || range.count - 1U <=
      std::numeric_limits<decltype(range.first.value)>::max() - range.first.value;
}
}  // namespace

std::uint32_t CallOperands::Count() const { return count_; }

std::optional<InputOperand> CallOperands::At(std::uint32_t index) const {
  if (index >= count_) return {};
  if (!index && form_ != Form::kImplicit) {
    const auto role = form_ == Form::kOrdinary || form_ == Form::kReceiver
                          ? OperandRole::kCallee : OperandRole::kConstructor;
    const auto purpose = form_ == Form::kForward ? ReadPurpose::kProtocol : ReadPurpose::kOperand;
    return InputOperand{role, std::visit([](auto slot) -> ScalarValue { return slot; }, target_),
                        purpose, index};
  }
  if (form_ == Form::kReceiver && index == 1)
    return InputOperand{OperandRole::kReceiver, receiver_, ReadPurpose::kOperand, index};
  if (form_ == Form::kApply)
    return InputOperand{OperandRole::kInput, Accumulator{}, ReadPurpose::kOperand, index};
  const auto prefix = form_ == Form::kImplicit ? 0U :
                      form_ == Form::kReceiver ? kReceiverPrefix : kCalleeOperands;
  const auto offset = index - prefix;
  const auto slot = range_ ? abc::RegisterId{arguments_[0].value + offset} : arguments_[offset];
  const auto role = form_ == Form::kSpread ? OperandRole::kInput : OperandRole::kArgument;
  return InputOperand{role, slot, ReadPurpose::kOperand, index};
}

std::variant<CallOperands, CallOperandError> CallOperands::Build(
    const SemanticInstruction& instruction) {
  using Error = CallOperandError;
  CallOperands plan;
  std::uint32_t ranged_arguments = 0;
  const auto set_range = [&](abc::RegisterId first, std::uint16_t count) {
    ranged_arguments = count;
    plan.arguments_[0] = first;
    plan.range_ = true;
    plan.count_ += count;
  };
  const auto set_arguments = [&](const auto& call) {
    plan.target_ = call.callee;
    if (const auto* fixed = std::get_if<CallRegisters>(&call.arguments)) {
      plan.arguments_ = fixed->values;
      plan.count_ += fixed->count;
    } else {
      const auto range = std::get<CallRange>(call.arguments);
      set_range(range.first, range.count);
    }
  };
  plan.count_ = kCalleeOperands;
  if (const auto* call = std::get_if<OrdinaryCall>(&instruction.operation)) {
    if (!ValidArguments(call->arguments)) return Error::kCount;
    set_arguments(*call);
  } else if (const auto* call = std::get_if<ReceiverCall>(&instruction.operation)) {
    if (!ValidArguments(call->arguments)) return Error::kCount;
    plan.form_ = Form::kReceiver;
    plan.receiver_ = call->receiver;
    plan.count_ = kReceiverPrefix;
    set_arguments(*call);
  } else if (const auto* call = std::get_if<ConstructorCall>(&instruction.operation)) {
    if (!call->inputs.count || !ValidArguments(call->inputs)) return Error::kCount;
    plan.form_ = Form::kConstructor;
    plan.target_ = call->inputs.first;
    if (call->inputs.count > 1)
      set_range({call->inputs.first.value + 1}, call->inputs.count - 1);
  } else if (const auto* call = std::get_if<SuperRange>(&instruction.operation)) {
    if (!ValidArguments(CallRange{call->first, call->count})) return Error::kCount;
    plan.form_ = call->callee == SuperCalleeSource::kAccumulator ? Form::kConstructor : Form::kImplicit;
    if (plan.form_ == Form::kImplicit) plan.count_ = 0;
    set_range(call->first, call->count);
  } else {
    if (const auto* call = std::get_if<ApplyConstructorCall>(&instruction.operation)) {
      plan.form_ = Form::kApply;
      plan.target_ = call->constructor;
      ++plan.count_;
    } else if (const auto* call = std::get_if<SuperSpread>(&instruction.operation)) {
      plan.form_ = Form::kSpread;
      plan.arguments_[0] = call->arguments;
      ++plan.count_;
    } else if (const auto* call = std::get_if<SuperForward>(&instruction.operation)) {
      plan.form_ = Form::kForward;
      plan.target_ = call->constructor;
    } else return Error::kUnsupported;
    if (instruction.effects.normal_registers.range) return Error::kCount;
  }
  const auto count = plan.Count();
  // Encoded range counts remain uint16, but callee/receiver add occurrences.
  // The shared SSA/value occurrence index must not inherit the encoding width.
  const auto& effect = instruction.effects.normal_registers;
  if (effect.read_count > effect.reads.size() ||
      count != std::uint64_t(effect.read_count) +
          (effect.range ? effect.range->count : 0U)) return Error::kCount;
  if (effect.range && effect.range->count != 0 &&
      effect.range->count - 1U > UINT32_MAX - effect.range->first.value)
    return Error::kCount;
  if (!effect.write || !std::holds_alternative<Accumulator>(*effect.write)) return Error::kWrite;
  const auto call = plan.View(instruction);
  const auto binding = call.Unresolved();
  if (!count && binding.ReadsTarget()) return Error::kCount;
  // A constructor or receiver may be inside the effect range. Fixed
  // effect reads may also cover arguments. Only the common suffix has
  // uniform argument roles and proven non-wrapping unit stride.
  const auto suffix = std::min(ranged_arguments, count - effect.read_count);
  const auto matches = [&](std::uint32_t i, const InputOperand& expected) {
    if (!i && binding.ReadsTarget() !=
        (expected.role == OperandRole::kCallee || expected.role == OperandRole::kConstructor))
      return false;
    if (i < effect.read_count) return SameSlot(effect.reads[i], expected.value);
    const auto* reg = std::get_if<abc::RegisterId>(&expected.value);
    return reg && reg->value == effect.range->first.value + (i - effect.read_count);
  };
  const bool valid = ranged_arguments ? call.MatchWithUnitStrideSuffix(count, suffix, matches)
                                      : call.MatchReads(count, matches);
  if (!valid) return Error::kSlot;
  return plan;
}

}  // namespace abcd::analysis
