// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_OPERAND_VIEW_H_
#define ABCD_ANALYSIS_OPERAND_VIEW_H_

#include <span>
#include "abcd/analysis/register_ssa.h"
#include "call_operands.h"

namespace abcd::analysis {
enum class OperandViewError : std::uint8_t {
  kUnsupported, kMismatch
};
// One indexed interface for scalar, call and argument-snapshot inputs. This view
// owns compact descriptions only; expanded use storage belongs to ValueProgram.
class OperandView {
  struct BuildKey {
    explicit BuildKey() = default;
  };
 public:
  explicit OperandView(BuildKey) noexcept {}
  // Both importers use the same error mapping and construct directly in
  // their return slot. Correspondence checks retain the error-valued API.
  [[nodiscard]] static OperandView ForImport(const SemanticInstruction& instruction);
  [[nodiscard]] static std::variant<OperandView, OperandViewError> Build(
      const SemanticInstruction& instruction);
  [[nodiscard]] std::uint32_t Count() const;
  [[nodiscard]] std::optional<InputOperand> At(std::uint32_t index) const;
  [[nodiscard]] std::optional<ScalarSlot> Write() const;
  [[nodiscard]] bool MatchesResult(std::optional<ValueId> result,
                                   std::span<const RegisterValue> values) const;
 private:
  [[nodiscard]] std::optional<OperandViewError> Populate(const SemanticInstruction& instruction);
  std::variant<std::monostate, ValueOperands, CallOperands, ArgumentWindow, ObjectRest> operands_;
};
}  // namespace abcd::analysis
#endif
