// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "contract.h"
#include "high_product.h"  // Word

#include <array>
#include <optional>
#include <string_view>

namespace quality {
// Resolve a single post-index field load, its updated argument at a linked
// BL and the two reaching operands of the returned sum. Never consult the
// recovered program or assume a particular saved register or instruction ID.
inline Json InspectWriteback(std::string_view code, const Access& field, const ReadArgument& argument,
                             std::optional<std::size_t> call) {
  std::size_t pc = 0;
  auto reject = [&](const char* reason) {
    Json result{{"kind", "unverified"}, {"reason", reason}, {"offset", pc}};
    if (pc + 4 <= code.size()) result["word"] = Word(code, pc);
    return result;
  };
  if (!call || *call >= code.size() || code.size() % 4 || *call % 4 ||
      (Word(code, *call) & 0xfc000000u) != 0x94000000u) return reject("missing_direct_call");
  auto writeback = [](std::uint32_t word) {
    return (word & 0xffe00400u) == 0xf8400400u && ((word >> 5) & 31u) != 31;  // LDR Xt,[Xn],#imm or pre
  };
  bool candidate = false;
  for (; pc < code.size(); pc += 4) candidate |= writeback(Word(code, pc));
  if (!candidate) return {{"kind", "no_writeback"}};

  enum class Value {
    kOther, kBase, kRawIndex, kIndex, kElementOffset, kElement, kField, kUpdated, kReturn, kSum
  };
  using enum Value;
  std::array<Value, 32> regs{};
  regs.at(field.base) = kBase;
  if (field.stride) regs.at(argument.index_slot) = kRawIndex;
  Json proof{{"kind", "verified"}, {"call_offset", *call}, {"argument", argument.slot},
             {"stride", field.stride}};
  for (pc = 0; pc < code.size(); pc += 4) {
    const auto word = Word(code, pc);
    const unsigned dst = word & 31u, left = (word >> 5) & 31u, right = (word >> 16) & 31u;
    const auto a = regs[left], b = regs[right];
    if (word == 0xd503201fu) continue;
    if (pc == *call) {
      if (regs.at(argument.slot) != kUpdated) return reject("wrong_call_argument");
      for (unsigned r = 0; r < 19; ++r) regs[r] = kOther;
      regs[30] = kOther;
      regs[0] = kReturn;
      continue;
    }
    if (word == 0xd65f03c0u) {
      if (regs[0] != kSum) return reject("wrong_return");
      for (pc += 4; pc < code.size(); pc += 4)
        if (Word(code, pc) != 0xd503201fu) return reject("unexpected_suffix");
      return proof;
    }
    // SP-relative saves cannot manufacture a field or a result. Restores
    // kill their destinations, including a restore before the addition.
    if (left == 31) {
      const bool pair = (word & 0xfe000000u) == 0xa8000000u && ((word >> 23) & 3u);
      if (pair || (word & 0xff800000u) == 0xf9000000u ||
          (word & 0xffa00000u) == 0xf8000000u) {
        if (word & (1u << 22)) {
          regs[dst] = kOther;
          if (pair) regs[(word >> 10) & 31u] = kOther;
        }
        continue;
      }
      if ((word & 0xbf800000u) == 0x91000000u) {  // ADD/SUB from SP, including MOV FP,SP
        regs[dst] = kOther;
        continue;
      }
    }
    if (dst == 31) return reject("discarded_or_stack_result");
    if (writeback(word)) {
      const auto delta = int(((word >> 12) & 511u) ^ 256u) - 256;
      if (proof.contains("load_offset") || pc >= *call || left == dst || (word & 0x800u) ||
          a != (field.stride ? kElement : kBase) || field.write || field.bits != 64 ||
          field.displacement || field.base != argument.base || field.stride != argument.stride ||
          delta != argument.displacement) return reject("wrong_writeback");
      regs[dst] = kField;
      regs[left] = kUpdated;
      proof["load_offset"] = pc;
      proof["load_register"] = dst;
      proof["base_register"] = left;
      proof["delta"] = delta;
    } else if ((word & 0x7fe0ffe0u) == 0x2a0003e0u) {  // MOV W/X
      regs[dst] = word >> 31 ? b : (b == kRawIndex || b == kIndex ? kIndex : kOther);
    } else if ((word & 0xffc0fc00u) == 0xd3407c00u && (a == kRawIndex || a == kIndex)) {
      // UXTW or UBFIZ of the entire low word.
      const auto rotate = (word >> 16) & 63u;
      if (!rotate) regs[dst] = kIndex;
      else if (rotate > 31 && (1ull << (64 - rotate)) == field.stride) regs[dst] = kElementOffset;
      else return reject("wrong_index_width");
    } else if ((word & 0xffe00000u) == 0x8b000000u) {  // ADD Xd,Xn,Xm,LSL #n
      const auto shift = (word >> 10) & 63u;
      if (a == kBase && b == kIndex && (1ull << shift) == field.stride)
        regs[dst] = kElement;
      else if (!shift && ((a == kBase && b == kElementOffset) || (b == kBase && a == kElementOffset)))
        regs[dst] = kElement;
      else if (!shift && ((a == kReturn && b == kField) || (b == kReturn && a == kField))) {
        if (proof.contains("add_offset")) return reject("ambiguous_sum");
        regs[dst] = kSum;
        proof["add_offset"] = pc;
        proof["add_register"] = dst;
        proof["field_operand"] = a == kField ? left : right;
        proof["return_operand"] = a == kReturn ? left : right;
      } else return reject("wrong_add_operands");
    } else {
      return reject("unsupported_instruction");
    }
  }
  return reject("missing_return");
}
}  // namespace quality
