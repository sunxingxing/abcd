// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <variant>

#include "abcd/arm64/decode.h"
#include "abcd/arm64/open_state.h"

namespace {

bool ExpectedArm64LogicalMask(std::uint32_t sf, std::uint32_t n,
                              std::uint32_t imms, std::uint32_t immr,
                              std::uint64_t& value) {
  if (sf == 0 && n != 0) return false;
  unsigned len = 0;
  for (unsigned bit = 0; bit < 7; ++bit) {
    if (bit == 6 ? n != 0 : ((imms >> bit) & 1u) == 0) len = bit;
  }
  if (len == 0) return false;
  const unsigned size = 1u << len;
  const unsigned levels = size - 1;
  const unsigned ones = imms & levels;
  if (ones == levels) return false;
  std::uint64_t element = (std::uint64_t{1} << (ones + 1)) - 1;
  const unsigned rotation = immr & levels;
  if (rotation != 0) {
    element = (element >> rotation) | (element << (size - rotation));
    if (size != 64) element &= (std::uint64_t{1} << size) - 1;
  }
  value = 0;
  for (unsigned offset = 0; offset < (sf ? 64u : 32u); offset += size) {
    value |= element << offset;
  }
  return true;
}

std::uint32_t Arm64LogicalAndWord(std::uint32_t sf, std::uint32_t n,
                                  std::uint32_t imms, std::uint32_t immr) {
  return (sf << 31) | (0x24u << 23) | (n << 22) | (immr << 16) | (imms << 10) |
         (1u << 5) | 2u;
}

}  // namespace

int main() {
  for (std::uint32_t sf = 0; sf < 2; ++sf) {
    for (std::uint32_t n = 0; n < 2; ++n) {
      for (std::uint32_t imms = 0; imms < 64; ++imms) {
        for (std::uint32_t immr = 0; immr < 64; ++immr) {
          std::uint64_t expected = 0;
          const bool valid =
              ExpectedArm64LogicalMask(sf, n, imms, immr, expected);
          const std::uint32_t word = Arm64LogicalAndWord(sf, n, imms, immr);
          const auto decoded = abcd::arm64::Baseline(word, 0);
          const bool operation =
              std::holds_alternative<abcd::native::Operation>(decoded);
          if (valid != operation) return 1;
          // The mask validity is independent of Rd and opc. With Rd=31,
          // only ANDS discards the result rather than replacing SP.
          for (unsigned opc = 0; opc < 4; ++opc) {
            const auto encoding = word | (opc << 29) | 31u;
            const auto stack = abcd::arm64::Baseline(encoding, 0);
            const auto* op = std::get_if<abcd::native::Operation>(&stack);
            if (valid != (op != nullptr)) return 3;
            if (!op) continue;
            if (op->LogicalStackWrite() != (opc != 3) ||
                op->TruncatesStack() != (!sf && opc != 3) ||
                op->flags != (opc == 3) || op->value != expected ||
                op->left_stack || op->left != 1 || op->dst != 31)
              return 4;
            if (!abcd::arm64::MatchesStateStep(encoding, *op)) return 5;
            auto changed = *op;
            changed.destination_stack = !op->destination_stack;
            if (abcd::arm64::MatchesStateStep(encoding, changed)) return 6;
            changed = *op;
            changed.value ^= 1;
            if (abcd::arm64::MatchesStateStep(encoding, changed)) return 7;
          }
          if (valid) {
            const auto& op = std::get<abcd::native::Operation>(decoded);
            if (op.op != abcd::native::Op::kAnd || !op.immediate ||
                op.dst != 2 || op.left != 1 || op.bits != (sf ? 64u : 32u) ||
                op.value != expected)
              return 2;
          }
        }
      }
    }
  }
  return 0;
}
