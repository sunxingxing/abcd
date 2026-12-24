// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
//
// Standalone ARM64 decode checks for integer single LDR/STR X: exhaustive
// Rt/Rn alias coverage over pre/post-index writeback and unsigned offset.

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <variant>

#include "abcd/arm64/decode.h"

namespace {

using abcd::arm64::Baseline;
using abcd::native::Failure;
using abcd::native::Operation;

// Cover the full scalar register-offset encoding table independently of
// the immediate and writeback forms. Rows are size, columns are opc.
// A negative result width denotes a signed load, zero an unsupported kind.
bool IndexedForms() {
  constexpr int widths[4][4] = {
      {32, 32, -64, -32}, {32, 32, -64, -32}, {32, 32, -64, 0}, {64, 64, 0, 0}};
  for (unsigned size = 0; size < 4; ++size)
    for (unsigned kind = 0; kind < 4; ++kind)
      for (unsigned option = 0; option < 8; ++option)
        for (unsigned scaled = 0; scaled < 2; ++scaled) {
          const auto word = 0x38200800u | (size << 30) | (kind << 22) |
                            (option << 13) | (scaled << 12) | (5u << 16) |
                            (31u << 5) | 9u;
          const auto decoded = Baseline(word, 0);
          const auto* op = std::get_if<Operation>(&decoded);
          const int width = widths[size][kind];
          const bool valid = width && (option == 2 || option == 3 ||
                                       option == 6 || option == 7);
          if (size == 3 && kind == 2 && (option & 2)) {
            if (!op || !op->Prefetch() || !op->memory.Indexed() ||
                op->memory.prefetch_code != 9 || op->distance != scaled * 3 ||
                op->NeedsStackIndex(false) || op->AccessesMemory())
              return false;
            continue;
          }
          if (valid != (op != nullptr)) return false;
          if (!op) continue;
          if (!op->memory.Indexed() || op->memory.Writeback() ||
              !op->memory.stack || op->memory.pair ||
              op->memory.bits != (8u << size) ||
              op->memory.sign != (width < 0) ||
              op->bits != static_cast<unsigned>(width < 0 ? -width : width) ||
              op->op !=
                  (kind ? abcd::native::Op::kLoad : abcd::native::Op::kStore) ||
              op->right_extension.width !=
                  ((option == 2 || option == 6) ? 32 : 64) ||
              op->right_extension.sign != (option >= 6) ||
              op->distance != scaled * size || op->left != 31 ||
              op->right != 5 || op->dst != 9 || op->displacement)
            return false;
        }
  // No aliasing restriction for register-offset accesses without writeback.
  for (unsigned base = 0; base < 32; ++base)
    for (unsigned index = 0; index < 32; ++index)
      for (unsigned data = 0; data < 32; ++data)
        for (auto opcode : {0xf8606800u, 0xf8206800u}) {
          auto decoded =
              Baseline(opcode | (base << 5) | (index << 16) | data, 0);
          auto* op = std::get_if<Operation>(&decoded);
          if (!op || !op->memory.Indexed() ||
              op->memory.stack != (base == 31) || op->dst != data ||
              op->left != base || op->right != index)
            return false;
        }
  return true;
}

// True when Baseline holds the expected variant alternative for the word.
bool DecodesTo(std::uint32_t word, bool want_operation) {
  const auto result = Baseline(word, 0);
  return want_operation ? std::holds_alternative<Operation>(result)
                        : std::holds_alternative<Failure>(result);
}

}  // namespace

int main() {
  if (!IndexedForms()) return 1;
  constexpr std::uint32_t kImm9 = 16u << 12;       // writeback byte offset
  constexpr std::uint32_t kImm12 = 2u << 10;       // unsigned offset: 16 bytes
  constexpr std::uint32_t kPreLdr = 0xF8400C00u;   // LDR Xt, [Xn, #imm]!
  constexpr std::uint32_t kPreStr = 0xF8000C00u;   // STR Xt, [Xn, #imm]!
  constexpr std::uint32_t kPostLdr = 0xF8400400u;  // LDR Xt, [Xn], #imm
  constexpr std::uint32_t kPostStr = 0xF8000400u;  // STR Xt, [Xn], #imm
  constexpr std::uint32_t kUOffLdr = 0xF9400000u;  // LDR Xt, [Xn, #imm]
  constexpr std::uint32_t kUOffStr = 0xF9000000u;  // STR Xt, [Xn, #imm]

  int errors = 0;
  for (std::uint32_t rt = 0; rt < 32u; ++rt) {
    for (std::uint32_t rn = 0; rn < 32u; ++rn) {
      const bool alias = rt == rn;
      const bool sp_base = rn == 31u;
      // Writeback may alias Rt only with an SP base: Rt == XZR discards
      // the loaded value and only the stack pointer is written back.
      const bool want_ok = !(alias && !sp_base);
      const std::uint32_t writeback = kImm9 | (rn << 5) | rt;
      for (std::uint32_t base : {kPreLdr, kPreStr, kPostLdr, kPostStr}) {
        if (!DecodesTo(base | writeback, want_ok)) ++errors;
      }
      const std::uint32_t unsigned_off = kImm12 | (rn << 5) | rt;
      if (!DecodesTo(kUOffLdr | unsigned_off, true)) ++errors;
      if (!DecodesTo(kUOffStr | unsigned_off, true)) ++errors;
    }
  }
  if (errors != 0) {
    std::printf("memory_alias_test: %d unexpected decode results\n", errors);
    return 1;
  }
  return 0;
}
