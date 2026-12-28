// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_CALL_OPERANDS_H_
#define ABCD_ANALYSIS_CALL_OPERANDS_H_

#include "abcd/analysis/operation_effects.h"
#include "abcd/ir/call_view.h"
#include "semantic_operation.h"
#include "value_operands.h"

namespace abcd::analysis {
enum class CallOperandError : std::uint8_t {
  kUnsupported, kCount, kSlot, kWrite, kResourceLimit, kWorkLimit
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
  [[nodiscard]] static bool Supports(const SemanticOperation& operation) {
    return IsSemanticOperation<OrdinaryCall>(operation) ||
           IsSemanticOperation<ReceiverCall>(operation) ||
           IsSemanticOperation<ConstructorCall>(operation) ||
           IsSemanticOperation<SuperRange>(operation) || FixedConstruction(operation);
  }
  [[nodiscard]] static std::variant<CallOperands, CallOperandError> Build(
      const SemanticInstruction& instruction);
  [[nodiscard]] std::uint32_t Count() const;
  [[nodiscard]] std::optional<InputOperand> At(std::uint32_t index) const;
  [[nodiscard]] ir::CallView<const CallOperands&, LanguagePhase> View(
      const SemanticInstruction& instruction) const & {
    return {{instruction.pc.value, instruction.origin.value_or(instruction.pc).value},
            form_ == Form::kImplicit ? ir::TargetSource::kImplicit : ir::TargetSource::kIndirect,
            ir::CallTransfer::kOrdinary, *this, ProjectEffects(instruction.effects)};
  }
  ir::CallView<const CallOperands&, LanguagePhase> View(const SemanticInstruction&) const && = delete;
 private:
  enum class Form : std::uint8_t {
    kOrdinary, kReceiver, kConstructor, kImplicit, kApply, kSpread, kForward
  };
  CallOperands() = default;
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
