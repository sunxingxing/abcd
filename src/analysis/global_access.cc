// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/global_access.h"

namespace abcd::analysis {
std::variant<GlobalAccess, GlobalAccessError> LiftGlobalAccess(
    const abc::DecodedInstruction& instruction) {
  GlobalOp operation;
  std::uint64_t cache_max = UINT16_MAX;
  using abc::Opcode;
  // Deprecated global-record initializations (interpreter-inl.cpp:6359-6424)
  // run the same StGlobalRecord as the current forms: CONST with isConst true,
  // LET and CLASS with false. Their only operand is an ID32 that the handler
  // narrows to a uint16_t pool slot, so only ids the narrowing preserves are
  // admitted; the accumulator is the value and is restored afterwards.
  switch (instruction.opcode) {
    case Opcode::kDEPRECATED_STCONSTTOGLOBALRECORD_PREF_ID32:
    case Opcode::kDEPRECATED_STLETTOGLOBALRECORD_PREF_ID32:
    case Opcode::kDEPRECATED_STCLASSTOGLOBALRECORD_PREF_ID32:
      if (instruction.operand_count != 1 ||
          instruction.operands[0].kind != abc::OperandKind::kString ||
          instruction.operands[0].raw_bits > UINT16_MAX)
        return GlobalAccessError::kMalformedInstruction;
      return GlobalAccess{
          instruction.opcode == Opcode::kDEPRECATED_STCONSTTOGLOBALRECORD_PREF_ID32
              ? GlobalOp::kInitConst : GlobalOp::kInitMutable,
          {static_cast<std::uint32_t>(instruction.operands[0].raw_bits)}};
    default:
      break;
  }
  switch (instruction.opcode) {
    case Opcode::kTRYLDGLOBALBYNAME_IMM8_ID16:
      cache_max = UINT8_MAX;
      [[fallthrough]];
    case Opcode::kTRYLDGLOBALBYNAME_IMM16_ID16:
      operation = GlobalOp::kReadName;
      break;
    case Opcode::kTRYSTGLOBALBYNAME_IMM8_ID16:
      cache_max = UINT8_MAX;
      [[fallthrough]];
    case Opcode::kTRYSTGLOBALBYNAME_IMM16_ID16:
      operation = GlobalOp::kWriteName;
      break;
    case Opcode::kLDGLOBALVAR_IMM16_ID16:
      operation = GlobalOp::kReadVar;
      break;
    case Opcode::kSTGLOBALVAR_IMM16_ID16:
      operation = GlobalOp::kWriteVar;
      break;
    case Opcode::kSTCONSTTOGLOBALRECORD_IMM16_ID16:
      operation = GlobalOp::kInitConst;
      break;
    case Opcode::kSTTOGLOBALRECORD_IMM16_ID16:
      operation = GlobalOp::kInitMutable;
      break;
    default:
      return GlobalAccessError::kUnsupportedOpcode;
  }
  constexpr std::size_t kCache = 0, kName = 1, kOperands = 2;
  if (instruction.operand_count != kOperands ||
      instruction.operands[kCache].kind != abc::OperandKind::kImmediate ||
      instruction.operands[kCache].raw_bits > cache_max ||
      instruction.operands[kName].kind != abc::OperandKind::kString ||
      instruction.operands[kName].raw_bits > UINT16_MAX)
    return GlobalAccessError::kMalformedInstruction;
  return GlobalAccess{
      operation,
      {static_cast<std::uint32_t>(instruction.operands[kName].raw_bits)}};
}
bool ReadsGlobal(GlobalOp operation) {
  switch (operation) {
    case GlobalOp::kReadName:
    case GlobalOp::kReadVar:
      return true;
    case GlobalOp::kWriteName:
    case GlobalOp::kWriteVar:
    case GlobalOp::kInitConst:
    case GlobalOp::kInitMutable:
      return false;
  }
  std::terminate();
}
}  // namespace abcd::analysis
