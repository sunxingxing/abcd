// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "contract.h"
#include "high_product.h"  // Word

#include <algorithm>
#include <string_view>
#include <utility>

namespace quality {
// Independent oracle for the straight-line forms of the address-join
// experiments. The caller supplies a tail site only after resolving B to
// the source callee in this image. No recovered facts enter this proof.
inline Json InspectJoinSignature(const Example& example, std::string_view code,
                                 std::optional<std::size_t> tail) {
  const bool local = example.join == AddressJoin::kLocal;
  const bool indexed = example.join == AddressJoin::kForwarded;
  const bool dynamic = example.join == AddressJoin::kDifferent;
  std::size_t pc = 0;
  auto reject = [&](const char* reason) {
    Json result{{"kind", "unverified"}, {"reason", reason}, {"offset", pc}};
    if (pc + 4 <= code.size()) result["word"] = Word(code, pc);
    return result;
  };
  if (!example.Joined() || example.result != Type::kU64 ||
      example.inputs.size() != (local ? 2u : indexed ? 3u : 1u) ||
      example.inputs.front() != Type::kPointer ||
      (!dynamic && example.inputs.back() != Type::kU32) ||
      (local && example.accesses.size() != 2) ||
      (indexed && (!example.read_argument || !example.read_argument->stride ||
                   example.inputs[1] != Type::kU32)) ||
      (dynamic && (example.accesses.size() != 1 || !example.choice_stride)))
    return reject("unsupported_contract");
  if (code.empty() || code.size() % 4 || local == tail.has_value())
    return reject("missing_return_or_tail");

  // The sole variable term is either a zero-extended W input or the low
  // bit of the specified field. Raw X input bits cannot supply a W index.
  enum class Kind { kUnknown, kPointer, kRawIndex, kTerm, kField, kSum };
  struct Value {
    Kind kind = Kind::kUnknown;
    std::uint64_t offset = 0, scale = 0;
    unsigned bits = 0;
  };
  using enum Kind;
  std::array<Value, 32> registers{};
  registers[0] = {kPointer};
  if (indexed) registers[1] = {kRawIndex};
  auto narrow = [](Value v) -> Value {
    if (v.kind == kRawIndex) return {kTerm, 0, 1, 32};
    if ((v.kind == kField || v.kind == kTerm) && v.bits <= 32) return v;
    return {};
  };
  auto shift = [](Value v, unsigned amount, unsigned width) -> Value {
    if (!amount) return v;
    if (v.kind != kTerm || v.bits + amount > width) return {};
    v.scale <<= amount;
    v.bits += amount;
    return v;
  };
  std::vector<bool> loaded(example.accesses.size());
  bool tested_bit = false;
  auto reads = Json::array();
  for (; pc < code.size(); pc += 4) {
    const auto word = Word(code, pc);
    if (word == 0xd503201fu) continue;  // NOP
    const unsigned dst = word & 31u, rn = (word >> 5) & 31u, rm = (word >> 16) & 31u;
    const unsigned width = word >> 31 ? 64 : 32;
    const auto and_one = width == 64 ? 0x92400000u : 0x12000000u;
    const auto a = registers[rn], b = registers[rm];
    const auto immediate = (word >> 10) & 4095u;
    if (pc == tail || word == 0xd65f03c0u) {
      if ((local && word != 0xd65f03c0u) ||
          (!local && (pc != tail || (word & 0xfc000000u) != 0x14000000u)))
        return reject("wrong_exit");
      for (auto after = pc + 4; after < code.size(); after += 4)
        if (Word(code, after) != 0xd503201fu) return reject("unexpected_suffix");
      const auto value = registers[0];
      if (std::find(loaded.begin(), loaded.end(), false) != loaded.end() ||
          (local ? value.kind != kSum : value.kind != kPointer))
        return reject("wrong_result_or_argument");
      if (indexed) {
        const auto& arg = *example.read_argument;
        if (arg.base != 0 || arg.slot != 0 || arg.displacement < 0 ||
            value.offset != static_cast<std::uint64_t>(arg.displacement) || value.scale != arg.stride)
          return reject("wrong_indexed_argument");
      }
      if (dynamic && (value.offset || value.scale != example.choice_stride))
        return reject("wrong_dynamic_argument");
      Json proof{{"kind", dynamic ? "dynamic_tail" : "selector_eliminated"},
                 {"exit_offset", pc}, {"reads", std::move(reads)}, {"base", 0}};
      if (!local) {
        proof["argument"] = 0;
        proof["displacement"] = value.offset;
        proof["stride"] = value.scale;
      }
      if (indexed) proof["index"] = {{"slot", 1}, {"bits", 32}, {"sign", false}};
      if (dynamic) proof["selector_bit"] = 0;
      else proof["eliminated_slot"] = example.inputs.size() - 1;
      return proof;
    }

    Value out;
    if ((word & 0x3fc00000u) == 0x39400000u) {  // Unsigned LDR[B/H] W or LDR X
      const unsigned bits = 8u << (word >> 30);
      const auto offset = a.offset + immediate * (bits / 8);
      if (a.kind != kPointer || a.scale || offset < a.offset) return reject("unverified_load_base");
      for (std::size_t i = 0; i < example.accesses.size(); ++i) {
        const auto& field = example.accesses[i];
        // A compiler may narrow a bit-zero test to the little-endian low byte.
        if (loaded[i] || field.base || field.stride || field.write || field.displacement < 0 ||
            static_cast<std::uint64_t>(field.displacement) != offset ||
            (dynamic ? bits > field.bits : bits != field.bits)) continue;
        loaded[i] = true;
        out = {kField, offset, 0, bits};
        reads.push_back({{"site", pc}, {"offset", offset}, {"bits", bits}});
        break;
      }
    } else if ((word & 0x7fe0ffe0u) == 0x2a0003e0u) {  // MOV W/X
      out = width == 32 ? narrow(b) : b;
    } else if ((word & 0xff800000u) == 0x91000000u && a.kind == kPointer) {
      out = a;  // ADD Xd,Xn,#imm
      out.offset += std::uint64_t(immediate) << ((word & (1u << 22)) ? 12 : 0);
      if (out.offset < a.offset) return reject("offset_overflow");
    } else if ((word & 0xffe00000u) == 0x8b000000u ||
               (word & 0xffe0e000u) == 0x8b204000u) {  // ADD LSL or UXTW
      const bool extend = word & (1u << 21);
      const unsigned amount = (word >> 10) & (extend ? 7u : 63u);
      if (extend && amount > 4) return reject("invalid_extension");
      const auto right = shift(extend ? narrow(b) : b, amount, 64);
      if (local && a.kind == kField && right.kind == kField && a.offset != right.offset) {
        out = {kSum};
      } else {
        const auto& base = a.kind == kPointer ? a : right;
        const auto& term = a.kind == kPointer ? right : a;
        if (base.kind == kPointer && !base.scale && term.kind == kTerm)
          out = {kPointer, base.offset, term.scale};
      }
    } else if ((word & 0xffc00000u) == 0xd3400000u ||
               (word & 0xffe08000u) == 0x53000000u) {  // UBFM: UBFIZ, LSL, UXTW
      const auto rotate = (word >> 16) & 63u, end = (word >> 10) & 63u;
      const unsigned amount = (width - rotate) % width;
      if (dynamic && a.kind == kField && end == 0)
        out = shift({kTerm, 0, 1, 1}, amount, width);
      else if (indexed && end == 31 && (rotate == 0 || rotate > end))
        out = shift(narrow(a), amount, width);
      else if (a.kind == kTerm && rotate == end + 1)
        out = shift(a, amount, width);
    } else if (dynamic && a.kind == kField && (word & 0xfffffc00u) == and_one) {
      out = {kTerm, 0, 1, 1};
    } else if (dynamic && a.kind == kField && (word & 0xfffffc1fu) == (and_one | 0x6000001fu)) {
      // TST #1 is ANDS to the zero register. Both opcode bits differ
      // from AND. Neither ORR nor EOR establishes the condition.
      tested_bit = true;
      continue;
    } else if (tested_bit && (word & 0xffe0ec00u) == 0x9a800000u &&
               a.kind == kPointer && !a.scale && b.kind == kPointer && !b.scale) {
      const auto zero = (word & 4096u) ? b : a;  // CSEL EQ/NE
      const auto one = (word & 4096u) ? a : b;
      if (!zero.offset) out = {kPointer, 0, one.offset};
    } else {
      return reject("unsupported_instruction");
    }
    // Any read of the putatively unused selector, unknown entry bits,
    // or an unrelated value invalidates the proof even if overwritten later.
    if (out.kind == kUnknown || dst == 31 || dst == 30) return reject("unverified_operand");
    registers[dst] = out;
  }
  return reject("missing_exit");
}
}  // namespace quality
