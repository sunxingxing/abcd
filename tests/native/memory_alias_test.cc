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

// True when Baseline holds the expected variant alternative for the word.
bool DecodesTo(std::uint32_t word, bool want_operation) {
  const auto result = Baseline(word, 0);
  return want_operation ? std::holds_alternative<Operation>(result)
                        : std::holds_alternative<Failure>(result);
}

}  // namespace

int main() {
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
