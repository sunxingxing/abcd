// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <iostream>

#include "abcd/arm64/decode.h"

namespace {
using namespace abcd;
using native::Op;
using native::Operation;
bool CheckFrameAddresses() {
  for (unsigned n : {7u, 31u})
    for (unsigned d : {9u, 31u})
      for (unsigned sub : {0u, 1u})
        for (unsigned shift : {0u, 1u})
          for (unsigned imm = 0; imm < 4096; ++imm) {
            const auto word = 0x91000000u | (sub << 30) | (shift << 22) |
                              (imm << 10) | (n << 5) | d;
            const auto decoded = arm64::Baseline(word, 0);
            const auto* op = std::get_if<Operation>(&decoded);
            if (!op || op->bits != 64 || op->flags || op->left != n ||
                op->dst != d)
              return false;
            if (n != 31 && d != 31) {
              if (op->op != (sub ? Op::kSub : Op::kAdd)) return false;
              continue;
            }
            const auto delta = std::int64_t(imm) * (shift ? 4096 : 1);
            const auto expected = d != 31   ? Op::kStackAddress
                                  : n == 31 ? Op::kAdjustStack
                                            : Op::kSetStack;
            if (op->op != expected ||
                op->displacement != (sub ? -delta : delta))
              return false;
          }
  return true;
}
bool CheckExtendedStack() {
  for (unsigned n : {7u, 31u})
    for (unsigned d : {9u, 31u})
      for (unsigned sub : {0u, 1u})
        for (unsigned option = 0; option < 8; ++option)
          for (unsigned shift = 0; shift < 8; ++shift) {
            const auto word = 0x8b220000u | (sub << 30) | (option << 13) |
                              (shift << 10) | (n << 5) | d;
            const auto decoded = arm64::Baseline(word, 0);
            const auto* op = std::get_if<Operation>(&decoded);
            if (shift > 4) {
              if (op) return false;
              continue;
            }
            if (!op || op->right != 2 || op->distance != shift ||
                op->right_extension.width != (8u << (option & 3)) ||
                op->right_extension.sign != (option >= 4))
              return false;
            if (op->StackRegisterOffset() != (n == 31 || d == 31) ||
                op->NeedsStackIndex(false) != (d == 31) ||
                op->ReadsAddressBase() != (n != 31 && d == 31) ||
                (op->StackRegisterOffset() && op->subtract_offset != bool(sub)))
              return false;
          }
  return true;
}
bool CheckWide(unsigned bits) {
  const auto mask = bits == 64 ? UINT64_MAX : UINT32_MAX;
  for (unsigned kind = 0; kind < 4; ++kind) {
    for (unsigned position = 0; position < 4; ++position) {
      const auto shift = position * 16;
      for (unsigned literal = 0; literal < 65536; ++literal) {
        const auto word = (bits == 64 ? 0x92800003u : 0x12800003u) |
                          (kind << 29) | (position << 21) | (literal << 5);
        auto decoded = arm64::Baseline(word, 0);
        auto* op = std::get_if<Operation>(&decoded);
        if (kind == 1 || shift >= bits) {
          if (op) return false;
          continue;
        }
        const auto field = std::uint64_t{literal} << shift;
        if (!op || op->bits != bits || op->dst != 3 ||
            op->op != (kind == 3 ? Op::kInsert : Op::kConstant) ||
            op->distance != shift ||
            op->value != (kind == 0 ? mask ^ field : field))
          return false;
      }
    }
  }
  return true;
}
bool CheckField(unsigned bits) {
  for (unsigned kind = 0; kind < 4; ++kind)
    for (unsigned n = 0; n < 2; ++n)
      for (unsigned rotate = 0; rotate < 64; ++rotate)
        for (unsigned last = 0; last < 64; ++last) {
          const auto word = (bits == 64 ? 0x93000020u : 0x13000020u) |
                            (kind << 29) | (n << 22) | (rotate << 16) |
                            (last << 10);
          auto decoded = arm64::Baseline(word, 0);
          auto* op = std::get_if<Operation>(&decoded);
          if (kind == 3 || n != (bits == 64) || rotate >= bits ||
              last >= bits) {
            if (op) return false;
            continue;
          }
          constexpr Op kinds[] = {Op::kSignedField, Op::kMergeField,
                                  Op::kUnsignedField};
          if (!op || op->op != kinds[kind] || op->bits != bits ||
              op->left != 1 || op->dst != 0)
            return false;
          auto [source, destination, width] = op->field;
          if (!width || source + width != last + 1 ||
              destination + width > bits || (source && destination) ||
              (source + bits - destination) % bits != rotate)
            return false;
        }
  return true;
}
bool CheckScalarExtensions(unsigned bits) {
  constexpr Op kinds[] = {Op::kMaxSigned, Op::kMaxUnsigned, Op::kMinSigned,
                          Op::kMinUnsigned};
  for (unsigned kind = 0; kind < 4; ++kind)
    for (unsigned imm = 0; imm < 256; ++imm) {
      const auto word =
          (bits == 64 ? 0x91c00020u : 0x11c00020u) | (kind << 18) | (imm << 10);
      if (!std::holds_alternative<native::Failure>(arm64::Baseline(word, 0)))
        return false;
      auto decoded = arm64::Decode(word, 0, {.cssc = true});
      auto* op = std::get_if<Operation>(&decoded);
      const std::int64_t expected = kind % 2 == 0 && imm >= 128
                                        ? static_cast<int>(imm) - 256
                                        : static_cast<int>(imm);
      if (!op || op->op != kinds[kind] || !op->immediate || op->bits != bits ||
          op->value != (static_cast<std::uint64_t>(expected) &
                        (bits == 64 ? UINT64_MAX : UINT32_MAX)))
        return false;
    }
  return true;
}
}  // namespace
int main() {
  if (!CheckFrameAddresses() || !CheckExtendedStack()) return 5;
  for (unsigned bits : {32u, 64u}) {
    if (!CheckWide(bits)) return 1;
    if (!CheckField(bits)) return 2;
    if (!CheckScalarExtensions(bits)) return 3;
  }
  for (auto word : {0x13c00000u, 0x13a00000u, 0x13808000u, 0x93800000u,
                    0x0b201400u, 0x8b201800u, 0x8b201c00u, 0x1a800800u}) {
    if (!std::holds_alternative<abcd::native::Failure>(
            abcd::arm64::Baseline(word, 0))) {
      std::cerr << "unexpected encoding " << std::hex << word << '\n';
      return 4;
    }
  }
}
