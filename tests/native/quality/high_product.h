// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string_view>
#include <variant>

namespace quality {
inline std::uint32_t Word(std::string_view code, std::size_t offset) {
  std::uint32_t word = 0;
  for (unsigned j = 0; j < 4; ++j)
    word |= std::uint32_t(static_cast<unsigned char>(code.at(offset + j))) << (8 * j);
  return word;
}

struct HighProduct {
  std::size_t offset;
  std::uint32_t word;
  unsigned left_slot, right_slot;
  bool is_signed;
  bool Direct() const { return offset == 0 && (word & 31u) == 0; }
};

struct UnverifiedProduct {
  std::size_t offset;
  std::uint32_t word;
  const char* reason;
};

// Prove the two arguments at a direct transfer using only its straight-line
// prefix. Stack coordinates are relative to entry SP. Only full, aligned
// words in the current allocation can carry an identity.
using ProductArguments = std::array<unsigned, 2>;
inline std::variant<ProductArguments, UnverifiedProduct> InspectProductArguments(
    std::string_view prefix, bool tail) {
  using Slot = std::optional<unsigned>;
  std::array<Slot, 32> inputs{};
  inputs[0] = 0;
  inputs[1] = 1;
  std::map<std::int64_t, Slot> stack;
  std::int64_t sp = 0;
  std::optional<std::int64_t> frame;
  auto adjust = [&](std::int64_t delta) {
    sp += delta;
    if (sp > 0 || sp % 16) return false;
    if (delta > 0) stack.erase(stack.begin(), stack.lower_bound(sp));
    return true;
  };
  if (prefix.size() % 4) return UnverifiedProduct{prefix.size(), 0, "partial_instruction"};
  for (std::size_t i = 0; i < prefix.size(); i += 4) {
    const auto word = Word(prefix, i);
    auto reject = [&](const char* reason) { return UnverifiedProduct{i, word, reason}; };
    const unsigned dst = word & 31u, base = (word >> 5) & 31u;
    auto assign = [&](unsigned reg, Slot input) {
      if (reg == 29) frame.reset();
      if (reg != 31) inputs[reg] = input;
    };
    if ((word & 0xffe0ffe0u) == 0xaa0003e0u) {  // MOV Xd,Xm
      assign(dst, inputs[(word >> 16) & 31u]);
      continue;
    }
    const auto immediate = (word >> 10) & 4095u;
    if ((word & 0xbfc003ffu) == 0x910003ffu) {  // ADD/SUB SP,SP,#imm
      if (!adjust((word & (1u << 30) ? -1ll : 1ll) * immediate)) return reject("bad_stack_adjustment");
      continue;
    }
    if ((word & 0xffc003ffu) == 0x910003fdu) {  // ADD X29,SP,#imm
      inputs[29].reset();
      frame = sp + immediate;
      continue;
    }
    if (base != 31 && !(base == 29 && frame)) return reject("unsupported_argument_instruction");
    std::int64_t address = base == 31 ? sp : *frame;
    const bool pair = (word & 0xfe000000u) == 0xa8000000u;
    std::int64_t post = 0;
    if (pair) {  // STP/LDP Xt,Xt2 with optional SP writeback
      const auto mode = (word >> 23) & 3u;
      const int delta = (int(((word >> 15) & 127u) ^ 64u) - 64) * 8;
      if (!mode || (mode != 2 && base != 31)) return reject("unsupported_pair_address");
      if (mode == 1) post = delta;
      else address += delta;
      if (mode == 3 && !adjust(delta)) return reject("bad_pair_adjustment");
    } else if ((word & 0xff800000u) == 0xf9000000u) {  // STR/LDR Xt
      address += 8 * immediate;
    } else if ((word & 0xffa00c00u) == 0xf8000000u) {  // STUR/LDUR Xt
      address += int(((word >> 12) & 511u) ^ 256u) - 256;
    } else {
      return reject("unsupported_argument_instruction");
    }
    if (address % 8 || address < sp || address + (pair ? 16 : 8) > 0)
      return reject("invalid_argument_slot");
    for (unsigned part = 0; part < (pair ? 2u : 1u); ++part) {
      const auto reg = part ? (word >> 10) & 31u : dst;
      auto& saved = stack[address + 8 * part];
      if (word & (1u << 22)) assign(reg, saved);
      else saved = inputs[reg];
    }
    if (post && !adjust(post)) return reject("bad_pair_adjustment");
  }
  if (tail && sp) return UnverifiedProduct{prefix.size(), 0, "unbalanced_tail"};
  if (!inputs[0] || !inputs[1]) return UnverifiedProduct{prefix.size(), 0, "unknown_argument"};
  return ProductArguments{*inputs[0], *inputs[1]};
}

// Independent check for the two-input, straight-line high-product corpus.
// Only linked bytes enter this function. Track full X-register identities
// separately from the high half that contributes to the returned value.
inline std::variant<HighProduct, UnverifiedProduct> InspectHighProduct(std::string_view code) {
  enum class Value { kOther, kFirst, kSecond, kProduct };
  std::array<Value, 32> registers{};
  registers[0] = Value::kFirst;
  registers[1] = Value::kSecond;
  std::map<unsigned, Value> spills;
  unsigned frame = 0;
  std::optional<HighProduct> product;
  if (code.size() % 4) return UnverifiedProduct{code.size(), 0, "partial_instruction"};
  for (std::size_t i = 0; i < code.size(); i += 4) {
    const auto word = Word(code, i);
    const auto reject = [&](const char* reason) { return UnverifiedProduct{i, word, reason}; };
    const unsigned dst = word & 31u;
    const auto left = registers[(word >> 5) & 31u];
    const auto right = registers[(word >> 16) & 31u];
    if (word == 0xd65f03c0u) {  // RET X30
      if (i + 4 != code.size() || frame) return reject("invalid_epilogue");
      if (!product) return reject("missing_high_product");
      if (registers[0] != Value::kProduct) return reject("lost_product_result");
      return *product;
    }
    // One aligned frame, with exact eight-byte slots. No aliases, partial
    // stores, writeback, calls or control transfers are accepted.
    const auto adjust = word & 0xffc003ffu;
    if (adjust == 0xd10003ffu || adjust == 0x910003ffu) {
      const auto bytes = (word >> 10) & 4095u;
      const bool allocate = adjust == 0xd10003ffu;
      if (!bytes || bytes % 16 || (allocate ? frame != 0 : frame != bytes))
        return reject("unsupported_frame_adjustment");
      frame = allocate ? bytes : 0;
      spills.clear();
      continue;
    }
    const auto memory = word & 0xffc003e0u;
    if (memory == 0xf90003e0u || memory == 0xf94003e0u) {  // STR/LDR Xt,[SP,#imm]
      const auto offset = ((word >> 10) & 4095u) * 8;
      if (offset + 8 > frame) return reject("outside_frame");
      if (memory == 0xf90003e0u) {
        spills[offset] = registers[dst];
      } else {
        const auto stored = spills.find(offset);
        if (stored == spills.end()) return reject("uninitialized_reload");
        if (dst != 31) registers[dst] = stored->second;
      }
      continue;
    }
    Value result = Value::kOther;
    const auto high = word & 0xffe0fc00u;
    if (high == 0x9b407c00u || high == 0x9bc07c00u) {  // SMULH / UMULH
      if (product) return reject("multiple_high_products");
      if (!((left == Value::kFirst && right == Value::kSecond) ||
            (left == Value::kSecond && right == Value::kFirst)))
        return reject("unproven_multiplicands");
      product = HighProduct{i, word, unsigned(left == Value::kSecond),
                            unsigned(right == Value::kSecond), high == 0x9b407c00u};
      result = Value::kProduct;
    } else if ((word & 0xffe0ffe0u) == 0xaa0003e0u) {  // MOV Xd,Xm
      result = right;
    } else if ((word & 0xffc0fc00u) == 0x9340fc00u) {  // ASR Xd,Xn,#imm
      if (((word >> 16) & 63u) == 0) result = left;
      else if (left == Value::kProduct) return reject("shifted_product");
    } else if ((word & 0xffe00000u) == 0x9b000000u) {  // MADD/MSUB, including MUL
      // Keep the coefficient of the high half at +1 or -1. Never hide
      // another copy in a correction term that might cancel it.
      if (left == Value::kProduct || right == Value::kProduct)
        return reject("multiplied_product");
      if (registers[(word >> 10) & 31u] == Value::kProduct) result = Value::kProduct;
    } else if ((word & 0xbfe0fc00u) == 0x8b000000u) {  // Unshifted ADD/SUB Xd,Xn,Xm
      if (left == Value::kProduct && right == Value::kProduct)
        return reject("combined_products");
      if (left == Value::kProduct || right == Value::kProduct) result = Value::kProduct;
    } else {
      return reject("unsupported_instruction");
    }
    if (dst != 31) registers[dst] = result;
  }
  return UnverifiedProduct{code.size(), 0, "missing_return"};
}
}  // namespace quality
