// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_CALL_OPERANDS_H_
#define ABCD_ANALYSIS_CALL_OPERANDS_H_

#include "abcd/analysis/operation_effects.h"
#include "abcd/ir/call_view.h"
#include "invocation_effects.h"
#include "semantic_operation.h"
#include "value_operands.h"

namespace abcd::analysis {
enum class CallOperandError : std::uint8_t {
  kUnsupported, kCount, kSlot, kWrite
};
// Compact typed occurrence view. No expanded argument array and no borrowed
// instruction pointer. Equal registers in different roles remain separate
// occurrences. This is NOT an evaluation-order or source-call certificate.
class CallOperands {
 public:
  [[nodiscard]] static bool FixedConstruction(const SemanticOperation& operation) {
    return IsSemanticOperation<ApplyConstructorCall>(operation) ||
           IsSemanticOperation<SuperSpread>(operation) ||
           IsSemanticOperation<SuperForward>(operation);
  }
  [[nodiscard]] static std::optional<InvocationEffects> EffectsFor(const SemanticOperation& op) {
    if (auto* value = std::get_if<OrdinaryCall>(&op)) return InvocationEffects::For(*value);
    if (auto* value = std::get_if<ReceiverCall>(&op)) return InvocationEffects::For(*value);
    if (auto* value = std::get_if<ConstructorCall>(&op)) return InvocationEffects::For(*value);
    if (auto* value = std::get_if<SuperRange>(&op)) return InvocationEffects::For(*value);
    if (auto* value = std::get_if<ApplyConstructorCall>(&op)) return InvocationEffects::For(*value);
    if (auto* value = std::get_if<SuperSpread>(&op)) return InvocationEffects::For(*value);
    if (auto* value = std::get_if<SuperForward>(&op)) return InvocationEffects::For(*value);
    return {};
  }
  [[nodiscard]] static std::variant<CallOperands, CallOperandError> Build(
      const SemanticInstruction& instruction);
  [[nodiscard]] std::uint32_t Count() const;
  [[nodiscard]] std::optional<InputOperand> At(std::uint32_t index) const;
  [[nodiscard]] ir::TargetSource TargetKind() const {
    return form_ == Form::kImplicit ? ir::TargetSource::kImplicit : ir::TargetSource::kIndirect;
  }
  static bool IsTarget(const InputOperand& operand) {
    return operand.role == OperandRole::kCallee || operand.role == OperandRole::kConstructor;
  }
  [[nodiscard]] std::uint32_t UnitStrideSuffix() const;
  [[nodiscard]] ir::CallView<const CallOperands&, LanguagePhase> View(
      const SemanticInstruction& instruction) const & {
    return {{instruction.pc.value, instruction.origin.value_or(instruction.pc).value},
            TargetKind(),
            ir::CallTransfer::kOrdinary, *this, ProjectEffects(instruction.effects)};
  }
  ir::CallView<const CallOperands&, LanguagePhase> View(const SemanticInstruction&) const && = delete;
 private:
  enum class Form : std::uint8_t {
    kOrdinary, kReceiver, kConstructor, kImplicit, kApply, kSpread, kForward
  };
  CallOperands() = default;
  std::uint32_t ArgumentStart() const;
  ScalarSlot target_ = Accumulator{};
  abc::RegisterId receiver_{};
  // A range stores only its first register. Fixed reads retain repetitions.
  std::array<abc::RegisterId, kFixedCallArguments> arguments_{};
  std::uint32_t count_ = 0;
  Form form_ = Form::kOrdinary;
  bool range_ = false;
};
}  // namespace abcd::analysis
#endif
