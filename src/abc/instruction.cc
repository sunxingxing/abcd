// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/abc/branch_encoding.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <variant>

namespace abcd::abc {
namespace {

constexpr std::size_t kBitsPerByte = 8;
constexpr std::size_t kPrefixWidth = 2;
constexpr std::size_t kMaxOperandBits = 64;
constexpr std::uint16_t kInvalidInstructionOrdinal = UINT16_MAX;
constexpr std::uint8_t kInvalidPrefixGroup = UINT8_MAX;

struct OperandSpec {
  OperandKind kind;
  OperandAccess access;
  std::uint8_t width_bits;
  std::uint16_t bit_offset;
  bool is_signed;
  bool is_float;
};

struct InstructionSpec {
  Opcode opcode;
  std::uint8_t size;
  std::uint8_t operand_count;
  std::array<OperandSpec, kMaxInstructionOperands> operands;
  bool jump;
  bool conditional;
  bool accumulator_read;
  bool accumulator_write;
  std::uint16_t wider_branch;
};

// Generated from pinned runtime_core isa.yaml through isapi.rb. Never infer
// semantics by spelling or printed bytecode in this decoder.
#include "abcd/abc/generated_isa_table.inc"

bool IsSupported(ProfileId profile) {
  switch (profile) {
    case ProfileId::kDynamic9:
    case ProfileId::kDynamic1102:
    case ProfileId::kDynamic1202:
    case ProfileId::kDynamic1206:
    case ProfileId::kDynamic1301:
    case ProfileId::kDynamic2400:
      return true;
    case ProfileId::kUnknown:
    case ProfileId::kStatic0107:
      return false;
  }
  return false;
}

std::uint16_t InstructionOrdinal(std::uint16_t opcode) {
  const auto primary = std::uint8_t(opcode);
  const auto prefix = kPrefixGroups[primary];
  if (prefix != kInvalidPrefixGroup) return kPrefixedOrdinals[prefix][opcode >> kBitsPerByte];
  return opcode == primary ? kPrimaryOrdinals[primary] : kInvalidInstructionOrdinal;
}

// The v3.2/v4.0 and v4.1 ISAs are subsets of the pinned operand table.
// Reject later encodings at the decoder boundary before any semantic lift.
// See docs/reference/historical-dynamic-isa.md for the encoding comparison.
constexpr bool IsHistoricalEncoding(ProfileId profile, Opcode opcode) {
  switch (opcode) {
    case Opcode::kCALLRUNTIME_DEFINEFIELDBYVALUE_PREF_IMM8_V8_V8:
      // The pinned frontend also emits this encoding for tagged templates
      // when targeting API 9/10. No other later encoding is implied.
      return true;
    case Opcode::kLDPRIVATEPROPERTY_IMM8_IMM16_IMM16:
    case Opcode::kSTPRIVATEPROPERTY_IMM8_IMM16_IMM16_V8:
    case Opcode::kTESTIN_IMM8_IMM16_IMM16:
    case Opcode::kDEFINEFIELDBYNAME_IMM8_ID16_V8:
    case Opcode::kCALLRUNTIME_DEFINEFIELDBYINDEX_PREF_IMM8_IMM32_V8:
    case Opcode::kCALLRUNTIME_TOPROPERTYKEY_PREF_NONE:
    case Opcode::kCALLRUNTIME_CREATEPRIVATEPROPERTY_PREF_IMM16_ID16:
    case Opcode::kCALLRUNTIME_DEFINEPRIVATEPROPERTY_PREF_IMM8_IMM16_IMM16_V8:
    case Opcode::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8:
    case Opcode::kCALLRUNTIME_DEFINESENDABLECLASS_PREF_IMM16_ID16_ID16_IMM16_V8:
    case Opcode::kCALLRUNTIME_LDSENDABLECLASS_PREF_IMM16:
      return profile == ProfileId::kDynamic1102;
    case Opcode::kDEFINEPROPERTYBYNAME_IMM8_ID16_V8:
    case Opcode::kCALLTHIS0WITHNAME_IMM8_ID16_V8:
    case Opcode::kCALLTHIS1WITHNAME_IMM8_ID16_V8_V8:
    case Opcode::kCALLTHIS2WITHNAME_IMM8_ID16_V8_V8_V8:
    case Opcode::kCALLTHIS3WITHNAME_IMM8_ID16_V8_V8_V8_V8:
    case Opcode::kCALLTHISRANGEWITHNAME_IMM8_IMM8_ID16_V8:
    case Opcode::kWIDE_CALLTHISRANGEWITHNAME_PREF_IMM16_ID16_V8:
    case Opcode::kCALLRUNTIME_LDSENDABLEEXTERNALMODULEVAR_PREF_IMM8:
    case Opcode::kCALLRUNTIME_WIDELDSENDABLEEXTERNALMODULEVAR_PREF_IMM16:
    case Opcode::kCALLRUNTIME_NEWSENDABLEENV_PREF_IMM8:
    case Opcode::kCALLRUNTIME_WIDENEWSENDABLEENV_PREF_IMM16:
    case Opcode::kCALLRUNTIME_STSENDABLEVAR_PREF_IMM4_IMM4:
    case Opcode::kCALLRUNTIME_STSENDABLEVAR_PREF_IMM8_IMM8:
    case Opcode::kCALLRUNTIME_WIDESTSENDABLEVAR_PREF_IMM16_IMM16:
    case Opcode::kCALLRUNTIME_LDSENDABLEVAR_PREF_IMM4_IMM4:
    case Opcode::kCALLRUNTIME_LDSENDABLEVAR_PREF_IMM8_IMM8:
    case Opcode::kCALLRUNTIME_WIDELDSENDABLEVAR_PREF_IMM16_IMM16:
    case Opcode::kCALLRUNTIME_ISTRUE_PREF_IMM8:
    case Opcode::kCALLRUNTIME_ISFALSE_PREF_IMM8:
    case Opcode::kCALLRUNTIME_LDLAZYMODULEVAR_PREF_IMM8:
    case Opcode::kCALLRUNTIME_WIDELDLAZYMODULEVAR_PREF_IMM16:
    case Opcode::kCALLRUNTIME_LDLAZYSENDABLEMODULEVAR_PREF_IMM8:
    case Opcode::kCALLRUNTIME_WIDELDLAZYSENDABLEMODULEVAR_PREF_IMM16:
    case Opcode::kCALLRUNTIME_SUPERCALLFORWARDALLARGS_PREF_V8:
    case Opcode::kCALLRUNTIME_LDSENDABLELOCALMODULEVAR_PREF_IMM8:
    case Opcode::kCALLRUNTIME_WIDELDSENDABLELOCALMODULEVAR_PREF_IMM16:
      return false;
    default:
      return true;
  }
}

template <class T>
T LoadUnaligned(const std::uint8_t* bytes) {
  T value;
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}

std::uint64_t ExtractBits(std::span<const std::uint8_t> bytes,
                          std::uint16_t offset, std::uint8_t width) {
  // DecodeInstruction already proved this exact operand lies in the
  // instruction. Never read padding past the last byte of a mapped method.
  const auto* data = bytes.data() + offset / kBitsPerByte;
  const auto shift = offset % kBitsPerByte;
  if (width == 4 && shift <= 4) return (*data >> shift) & 0xfU;
  if constexpr (std::endian::native == std::endian::little) {
    if (shift == 0) {
      switch (width) {
        case 8: return *data;
        case 16: return LoadUnaligned<std::uint16_t>(data);
        case 32: return LoadUnaligned<std::uint32_t>(data);
        case 64: return LoadUnaligned<std::uint64_t>(data);
      }
    }
  }
  std::uint64_t value = 0;
  for (std::uint8_t bit = 0; bit < width; ++bit) {
    const std::size_t absolute = static_cast<std::size_t>(offset) + bit;
    const std::uint64_t part =
        (bytes[absolute / kBitsPerByte] >> (absolute % kBitsPerByte)) & 1U;
    value |= part << bit;
  }
  return value;
}

std::int64_t SignExtend(std::uint64_t value, std::uint8_t width) {
  if (width < kMaxOperandBits && ((value >> (width - 1U)) & 1U) != 0) {
    value |= UINT64_MAX << width;
  }
  return std::bit_cast<std::int64_t>(value);
}

}  // namespace

InstructionResult DecodeInstruction(std::span<const std::uint8_t> remaining,
                                    ProfileId profile) {
  if (!IsSupported(profile)) return InstructionError::kUnsupportedProfile;
  if (remaining.empty()) return InstructionError::kTruncated;
  const std::uint8_t primary = remaining.front();
  const std::uint8_t prefix_group = kPrefixGroups[primary];
  const bool prefixed = prefix_group != kInvalidPrefixGroup;
  if (prefixed && remaining.size() < kPrefixWidth)
    return InstructionError::kTruncated;
  const std::uint16_t ordinal =
      prefixed ? kPrefixedOrdinals[prefix_group][remaining[1]]
               : kPrimaryOrdinals[primary];
  if (ordinal == kInvalidInstructionOrdinal)
    return InstructionError::kInvalidOpcode;
  const InstructionSpec* spec = &kInstructionSpecs[ordinal];
  if ((profile == ProfileId::kDynamic9 ||
       profile == ProfileId::kDynamic1102) &&
      !IsHistoricalEncoding(profile, spec->opcode))
    return InstructionError::kInvalidOpcode;
  if (remaining.size() < spec->size) return InstructionError::kTruncated;
  if (spec->operand_count > kMaxInstructionOperands)
    return InstructionError::kInvalidEncoding;

  DecodedInstruction decoded;
  decoded.opcode = spec->opcode;
  decoded.size = spec->size;
  decoded.operand_count = spec->operand_count;
  decoded.jump = spec->jump;
  decoded.conditional = spec->conditional;
  decoded.accumulator_read = spec->accumulator_read;
  decoded.accumulator_write = spec->accumulator_write;
  for (std::size_t index = 0; index < spec->operand_count; ++index) {
    const OperandSpec& source = spec->operands[index];
    if (source.width_bits == 0 || source.width_bits > kMaxOperandBits ||
        static_cast<std::size_t>(source.bit_offset) + source.width_bits >
            static_cast<std::size_t>(spec->size) * kBitsPerByte)
      return InstructionError::kInvalidEncoding;
    InstructionOperand& operand = decoded.operands[index];
    operand.kind = source.kind;
    operand.access = source.access;
    operand.width_bits = source.width_bits;
    operand.is_signed = source.is_signed;
    operand.is_float = source.is_float;
    operand.raw_bits =
        ExtractBits(remaining, source.bit_offset, source.width_bits);
    if (spec->jump && source.kind == OperandKind::kImmediate &&
        source.is_signed && !decoded.branch_delta) {
      decoded.branch_delta = SignExtend(operand.raw_bits, source.width_bits);
    }
  }
  return decoded;
}

bool SetRelativeBranchOffset(DecodedInstruction& instruction, std::int64_t displacement) {
  if (!instruction.jump || !instruction.branch_delta ||
      instruction.operand_count > instruction.operands.size()) return false;
  for (auto& operand : std::span{instruction.operands}.first(instruction.operand_count)) {
    if (operand.kind != OperandKind::kImmediate || !operand.is_signed || operand.is_float) continue;
    const auto width = operand.width_bits;
    if (!width || width > sizeof(std::int32_t) * kBitsPerByte) return false;
    const auto bound = std::int64_t{1} << (width - 1);
    if (displacement < -bound || displacement >= bound) return false;
    operand.raw_bits = static_cast<std::uint64_t>(displacement) & ((std::uint64_t{1} << width) - 1);
    instruction.branch_delta = displacement;
    return true;
  }
  return false;
}

std::optional<DecodedInstruction> WidenRelativeBranch(const DecodedInstruction& original,
    ProfileId profile) {
  if (!original.jump || !original.branch_delta || !IsSupported(profile)) return {};
  const auto ordinal = InstructionOrdinal(static_cast<std::uint16_t>(original.opcode));
  if (ordinal == kInvalidInstructionOrdinal) return {};
  const auto wider = kInstructionSpecs[ordinal].wider_branch;
  if (wider == kInvalidInstructionOrdinal) return {};
  const auto& spec = kInstructionSpecs[wider];
  if (!spec.jump || spec.operand_count != original.operand_count || spec.conditional != original.conditional ||
      spec.accumulator_read != original.accumulator_read ||
      spec.accumulator_write != original.accumulator_write ||
      ((profile == ProfileId::kDynamic9 || profile == ProfileId::kDynamic1102) &&
       !IsHistoricalEncoding(profile, spec.opcode))) return {};
  auto result = original;
  result.opcode = spec.opcode;
  result.size = spec.size;
  for (std::size_t i = 0; i < spec.operand_count; ++i) {
    const auto& from = original.operands[i];
    const auto& to = spec.operands[i];
    if (from.kind != to.kind || from.access != to.access || from.is_signed != to.is_signed ||
        from.is_float != to.is_float) return {};
    if (from.width_bits == to.width_bits) continue;
    if (from.kind != OperandKind::kImmediate || !from.is_signed || from.width_bits >= to.width_bits)
      return {};
    result.operands[i].width_bits = to.width_bits;
  }
  return SetRelativeBranchOffset(result, *original.branch_delta) ? std::optional{result} : std::nullopt;
}

}  // namespace abcd::abc
