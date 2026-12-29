// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_OPERANDS_H_
#define ABCD_ANALYSIS_VALUE_OPERANDS_H_

#include "abcd/analysis/semantic_validation.h"
#include "abcd/analysis/value_ir.h"

namespace abcd::analysis {
// A read ordinal identifies an occurrence, not the storage it reads.
// Match both scalar values and SSA slots without constructing a temporary
// variant. A literal never matches a register or the accumulator.
template<class... Alternatives>
[[nodiscard]] bool MatchesOperandSlot(const ScalarSlot& slot,
                                      const std::variant<Alternatives...>& operand) {
  if (const auto* reg = std::get_if<abc::RegisterId>(&slot)) {
    const auto* actual = std::get_if<abc::RegisterId>(&operand);
    return actual && *actual == *reg;
  }
  return std::holds_alternative<Accumulator>(operand);
}

struct InputOperand {
  OperandRole role;
  ScalarValue value;
  ReadPurpose purpose = ReadPurpose::kOperand;
  std::optional<std::uint32_t> read_ordinal;
};
// Bounded G1 adapter. Calls/ranges have a separate variable-sized adapter;
// they must never be truncated to this fixed scalar capacity.
inline constexpr std::size_t kScalarOperandCapacity = kFixedRegisterReads;
struct ValueOperands {
  std::array<InputOperand, kScalarOperandCapacity> operands{};
  std::uint8_t count = 0;
  std::optional<ScalarSlot> write;
};
enum class OperandError : std::uint8_t {
  kUnsupportedOperation, kReadCount, kReadSlot, kWriteSlot
};
// Derive roles from typed fields first, then check their occurrences against
// the independent register-effect contract. Equal slots remain distinct uses.
[[nodiscard]] std::optional<OperandError> DescribeValueOperands(
    const SemanticInstruction& instruction, ValueOperands& plan);
[[nodiscard]] std::variant<ValueOperands, OperandError> DescribeValueOperands(
    const SemanticInstruction& instruction);
[[nodiscard]] ValueOperation ImportValueOperation(const SemanticOperation& operation,
    std::optional<abc::CodeOffset> pc = {});
[[nodiscard]] EntryDefinition ImportEntryValue(const ScalarSlot& slot, const abc::FrameLayout& frame,
    FrameLocalInitialization frame_locals = FrameLocalInitialization::kUnproved);
[[nodiscard]] bool MatchesEntryValue(const EntryDefinition& entry, const ScalarSlot& slot,
    const abc::FrameLayout& frame,
    FrameLocalInitialization frame_locals = FrameLocalInitialization::kUnproved);
[[nodiscard]] bool MatchesValueLiteral(const ScalarValue& expected, const ValueOperand& actual);
}  // namespace abcd::analysis
#endif
