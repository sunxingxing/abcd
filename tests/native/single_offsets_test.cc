// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <variant>

#include "abcd/arm64/decode.h"

namespace {

struct Form {
  std::uint32_t scaled;
  std::uint32_t unscaled;
  unsigned bits;
};

constexpr Form kForms[] = {
    {0xB9000000, 0xB8000000, 32},  // STR W
    {0xB9400000, 0xB8400000, 32},  // LDR W
    {0xF9000000, 0xF8000000, 64},  // STR X
    {0xF9400000, 0xF8400000, 64},  // LDR X
};

constexpr std::uint32_t kRn = 9;
constexpr std::uint32_t kRt = 7;
constexpr std::uint32_t kSimd = 1U << 26;
constexpr std::uint32_t kUnprivileged = 1U << 11;

bool Accepts(const Form& form, std::uint32_t word, std::int64_t displacement,
             bool unprivileged = false) {
  const auto decoded = abcd::arm64::Baseline(word, 0x1000);
  if (!std::holds_alternative<abcd::native::Operation>(decoded)) {
    return false;
  }
  const auto& operation = std::get<abcd::native::Operation>(decoded);
  return operation.GeneralData() == !(word & kSimd) && !operation.memory.sign &&
         operation.memory.unprivileged_request == unprivileged &&
         !operation.memory.stack && !operation.memory.pair &&
         !operation.memory.Writeback() && operation.memory.bits == form.bits &&
         operation.op == ((word & (1u << 22)) ? abcd::native::Op::kLoad
                                              : abcd::native::Op::kStore) &&
         operation.displacement == displacement && operation.dst == kRt &&
         operation.left == kRn && operation.bits == form.bits;
}

bool Rejects(std::uint32_t word) {
  return std::holds_alternative<abcd::native::Failure>(
      abcd::arm64::Baseline(word, 0x1000));
}

}  // namespace
int main() {
  for (const Form form : {Form{0x3d800000u, 0x3c800000u, 128},
                          Form{0x3dc00000u, 0x3cc00000u, 128}}) {
    const auto registers = (kRn << 5) | kRt;
    for (unsigned imm = 0; imm < 4096; ++imm)
      if (!Accepts(form, form.scaled | (imm << 10) | registers, imm * 16))
        return 4;
    for (int offset = -256; offset <= 255; ++offset)
      if (!Accepts(form,
                   form.unscaled | ((unsigned(offset) & 511) << 12) | registers,
                   offset))
        return 5;
    for (unsigned size = 1; size < 4; ++size)
      if (!Rejects(form.scaled | (size << 30) | registers)) return 6;
    for (unsigned option = 0; option < 8; ++option)
      for (unsigned scale = 0; scale < 2; ++scale) {
        const auto word = form.unscaled | 0x00200800u | (option << 13) |
                          (scale << 12) | registers;
        const auto decoded = abcd::arm64::Baseline(word, 0);
        auto* op = std::get_if<abcd::native::Operation>(&decoded);
        if (bool(op) != bool(option & 2)) return 7;
        if (op && (op->distance != scale * 4 || op->memory.bits != 128 ||
                   op->memory.sign ||
                   op->data_view != abcd::native::RegisterView::kVectorFull))
          return 8;
      }
  }
  for (const Form form : kForms) {
    for (std::uint32_t immediate = 0; immediate < 4096; ++immediate) {
      const auto word = form.scaled | (immediate << 10) | (kRn << 5) | kRt;
      if (!Accepts(form, word, std::int64_t{immediate} * (form.bits / 8)) ||
          !Accepts(form, word | kSimd,
                   std::int64_t{immediate} * (form.bits / 8))) {
        return 1;
      }
    }
    for (int offset = -256; offset <= 255; ++offset) {
      const auto immediate = static_cast<std::uint32_t>(offset) & 0x1ffU;
      const auto word = form.unscaled | (immediate << 12) | (kRn << 5) | kRt;
      if (!Accepts(form, word, offset) ||
          !Accepts(form, word | kSimd, offset) ||
          !Accepts(form, word | kUnprivileged, offset, true) ||
          !Rejects(word | kSimd | kUnprivileged)) {
        return 2;
      }
    }
    const auto registers = (kRn << 5) | kRt;
    if (!Accepts(form, form.scaled | registers | kSimd, 0)) {
      return 3;
    }
  }
  return 0;
}
