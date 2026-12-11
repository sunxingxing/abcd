// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/ordinary_call.h"

namespace abcd::analysis {
std::uint32_t OrdinaryCall::Count() const {
  return std::visit(
      [](const auto& args) { return std::uint32_t{args.count}; },
      arguments);
}

std::optional<abc::RegisterId> OrdinaryCall::At(std::uint32_t position) const {
  if (position >= Count()) return {};
  if (const auto* fixed = std::get_if<CallRegisters>(&arguments)) {
    if (position >= fixed->values.size()) return {};
    return fixed->values[position];
  }
  const auto range = std::get<CallRange>(arguments);
  if (position > UINT32_MAX - range.first.value) return {};
  return abc::RegisterId{range.first.value + position};
}

namespace {
// Register operands only; the callee register precedes its arguments.
std::optional<std::variant<OrdinaryCall, CallError>> LiftDeprecatedCall(
    const abc::DecodedInstruction& instruction, std::uint64_t frame_size) {
  std::uint8_t count = 0;
  switch (instruction.opcode) {
    case abc::Opcode::kDEPRECATED_CALLARG0_PREF_V8: break;
    case abc::Opcode::kDEPRECATED_CALLARG1_PREF_V8_V8: count = 1; break;
    case abc::Opcode::kDEPRECATED_CALLARGS2_PREF_V8_V8_V8: count = 2; break;
    case abc::Opcode::kDEPRECATED_CALLARGS3_PREF_V8_V8_V8_V8: count = 3; break;
    case abc::Opcode::kDEPRECATED_CALLRANGE_PREF_IMM16_V8: {
      if (instruction.operand_count != 2 ||
          instruction.operands[0].kind != abc::OperandKind::kImmediate ||
          instruction.operands[0].raw_bits > UINT16_MAX ||
          instruction.operands[1].kind != abc::OperandKind::kRegister ||
          instruction.operands[1].raw_bits > UINT8_MAX) return CallError::kMalformedInstruction;
      const auto size = instruction.operands[0].raw_bits;
      const auto callee = instruction.operands[1].raw_bits;
      if (callee >= frame_size || size > frame_size - callee - 1) return CallError::kRegisterRange;
      OrdinaryCall call{CallRange{{static_cast<std::uint32_t>(callee + 1)}, static_cast<std::uint16_t>(size)}};
      call.callee = abc::RegisterId{static_cast<std::uint32_t>(callee)};
      return call;
    }
    default: return {};
  }
  if (instruction.operand_count != std::size_t(count) + 1) return CallError::kMalformedInstruction;
  std::array<abc::RegisterId, kFixedCallArguments + 1> registers{};
  for (std::size_t i = 0; i <= count; ++i) {
    const auto& operand = instruction.operands[i];
    if (operand.kind != abc::OperandKind::kRegister || operand.raw_bits > UINT8_MAX)
      return CallError::kMalformedInstruction;
    if (operand.raw_bits >= frame_size) return CallError::kRegisterRange;
    registers[i] = {static_cast<std::uint32_t>(operand.raw_bits)};
  }
  CallRegisters arguments;
  arguments.count = count;
  for (std::size_t i = 0; i < count; ++i) arguments.values[i] = registers[i + 1];
  OrdinaryCall call{arguments};
  call.callee = registers[0];
  return call;
}
}  // namespace

std::variant<OrdinaryCall, CallError> LiftOrdinaryCall(
    const abc::DecodedInstruction& instruction, std::uint64_t frame_size) {
  // OH7 C++ interpreter:1483 and AOT bytecodes.cpp:1126 agree with ISA.
  // The asm stub:5097 reads the count high byte; source recovery must opt in.
  if (instruction.opcode == abc::Opcode::kWIDE_CALLRANGE_PREF_IMM16_V8) {
    if (instruction.operand_count != 2 ||
        instruction.operands[0].kind != abc::OperandKind::kImmediate ||
        instruction.operands[0].raw_bits > UINT16_MAX ||
        instruction.operands[1].kind != abc::OperandKind::kRegister ||
        instruction.operands[1].raw_bits > UINT8_MAX) return CallError::kMalformedInstruction;
    const auto count = instruction.operands[0].raw_bits;
    const auto first = instruction.operands[1].raw_bits;
    if (count && (first >= frame_size || count > frame_size - first)) return CallError::kRegisterRange;
    return OrdinaryCall{CallRange{{static_cast<std::uint32_t>(first)},static_cast<std::uint16_t>(count)},RangeCallSemantics::kIsaLayout};
  }
  if (auto deprecated = LiftDeprecatedCall(instruction, frame_size)) return *deprecated;
  constexpr std::size_t kCache = 0;
  constexpr std::size_t kRangeCount = 1;
  constexpr std::size_t kRangeFirst = 2;
  constexpr std::size_t kRangeOperands = 3;
  std::uint8_t count = 0;
  bool range = false;
  switch (instruction.opcode) {
    case abc::Opcode::kCALLARG0_IMM8:
      break;
    case abc::Opcode::kCALLARG1_IMM8_V8:
      count = 1;
      break;
    case abc::Opcode::kCALLARGS2_IMM8_V8_V8:
      count = 2;
      break;
    case abc::Opcode::kCALLARGS3_IMM8_V8_V8_V8:
      count = 3;
      break;
    case abc::Opcode::kCALLRANGE_IMM8_IMM8_V8:
      range = true;
      break;
    default:
      return CallError::kUnsupportedOpcode;
  }
  const auto operands = range ? kRangeOperands : std::size_t(count) + 1;
  if (instruction.operand_count != operands ||
      instruction.operands[kCache].kind != abc::OperandKind::kImmediate ||
      instruction.operands[kCache].raw_bits > UINT8_MAX)
    return CallError::kMalformedInstruction;
  if (range) {
    const auto& size = instruction.operands[kRangeCount];
    const auto& first = instruction.operands[kRangeFirst];
    if (size.kind != abc::OperandKind::kImmediate ||
        size.raw_bits > UINT8_MAX ||
        first.kind != abc::OperandKind::kRegister || first.raw_bits > UINT8_MAX)
      return CallError::kMalformedInstruction;
    if (size.raw_bits != 0 && (first.raw_bits >= frame_size ||
                               size.raw_bits > frame_size - first.raw_bits))
      return CallError::kRegisterRange;
    return OrdinaryCall{CallRange{{static_cast<std::uint32_t>(first.raw_bits)},
                                  static_cast<std::uint8_t>(size.raw_bits)}};
  }
  CallRegisters registers;
  registers.count = count;
  for (std::size_t i = 0; i < count; ++i) {
    const auto& operand = instruction.operands[i + 1];
    if (operand.kind != abc::OperandKind::kRegister ||
        operand.raw_bits > UINT8_MAX)
      return CallError::kMalformedInstruction;
    if (operand.raw_bits >= frame_size) return CallError::kRegisterRange;
    registers.values[i] = {static_cast<std::uint32_t>(operand.raw_bits)};
  }
  return OrdinaryCall{registers};
}
}  // namespace abcd::analysis
