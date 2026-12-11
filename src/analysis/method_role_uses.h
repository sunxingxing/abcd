// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_METHOD_ROLE_USES_H_
#define ABCD_ANALYSIS_METHOD_ROLE_USES_H_

#include "abcd/analysis/creation_site_instructions.h"

namespace abcd::analysis {
template <class Visit>
bool VisitMethodRoleUses(abc::EntityOffset caller, const abc::DecodedInstruction& instruction, Visit visit) {
  bool constructor = false;
  switch (instruction.opcode) {
    case abc::Opcode::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8:
    case abc::Opcode::kDEFINECLASSWITHBUFFER_IMM16_ID16_ID16_IMM16_V8:
    case abc::Opcode::kCALLRUNTIME_DEFINESENDABLECLASS_PREF_IMM16_ID16_ID16_IMM16_V8:
      constructor = true;
      break;
    case abc::Opcode::kDEPRECATED_CREATEARRAYWITHBUFFER_PREF_IMM16:
    case abc::Opcode::kDEPRECATED_CREATEOBJECTWITHBUFFER_PREF_IMM16:
    case abc::Opcode::kDEPRECATED_DEFINECLASSWITHBUFFER_PREF_ID16_IMM16_IMM16_V8_V8:
      return false;
    default:
      break;
  }
  for (const auto& operand : std::span(instruction.operands).first(instruction.operand_count)) {
    const bool literal = operand.kind == abc::OperandKind::kLiteralArray;
    if (!literal && !(constructor && operand.kind == abc::OperandKind::kMethod)) continue;
    if (!visit(MethodRoleUse{caller, abc::PoolIndex{static_cast<std::uint32_t>(operand.raw_bits)},
                            literal ? abc::PoolEntityKind::kLiteralArray : abc::PoolEntityKind::kMethod}))
      return false;
  }
  return true;
}
}  // namespace abcd::analysis

#endif
