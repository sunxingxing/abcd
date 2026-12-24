// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <variant>

#include "abcd/arm64/decode.h"

int main() {
  using namespace abcd;
  using native::AddressMode;
  constexpr std::array modes{AddressMode::kOffset, AddressMode::kPostIndex,
                             AddressMode::kOffset, AddressMode::kPreIndex};
  for (unsigned size : {0u, 1u, 2u}) {
    const int bytes = size == 2 ? 8 : 4;
    for (unsigned load = 0; load < 2; ++load) {
      for (unsigned mode = 0; mode <= 3; ++mode) {
        for (int offset = -64; offset < 64; ++offset) {
          const auto word = 0x28000000u | (size << 30) | (mode << 23) |
                            (load << 22) |
                            ((static_cast<unsigned>(offset) & 127u) << 15) |
                            (2u << 10) | (3u << 5) | 1u;
          const auto vector = arm64::Baseline(word | (1u << 26), 0);
          auto* data = std::get_if<native::Operation>(&vector);
          {
            const unsigned width = 32u << size;
            const auto view = size == 2 ? native::RegisterView::kVectorFull
                                        : native::RegisterView::kVectorLow;
            if (!data || data->data_view != view ||
                data->TransferBytes() != width / 4 ||
                data->op != (load ? native::Op::kLoad : native::Op::kStore) ||
                !data->memory.pair || data->memory.sign ||
                data->memory.non_temporal != (mode == 0) ||
                data->memory.mode != modes[mode] || data->bits != width ||
                data->memory.bits != width ||
                data->displacement != offset * int(width / 8))
              return 6;
          }
          const auto result = arm64::Baseline(word, 0);
          auto* op = std::get_if<native::Operation>(&result);
          if (size == 1 && (!load || !mode)) {
            if (op) return 1;  // Neither STGP nor a non-temporal LDPSW.
            continue;
          }
          if (!op ||
              op->op != (load ? native::Op::kLoad : native::Op::kStore) ||
              op->bits != (size == 0 ? 32u : 64u) || op->dst != 1 ||
              op->memory.second != 2 || op->left != 3 ||
              op->displacement != offset * bytes)
            return 2;
          const auto& memory = op->memory;
          if (!memory.pair || memory.non_temporal != (mode == 0) ||
              memory.stack || memory.mode != modes[mode] ||
              memory.bits != bytes * 8 || memory.sign != (size == 1))
            return 3;
        }
      }
    }
  }
  for (auto word :
       {0xa9400020u, 0xa8c10400u, 0xa9810420u, 0xad400040u, 0xed400440u,
        0xa8400040u, 0x68400440u, 0x68000440u, 0xec400440u, 0xe9400440u}) {
    if (!std::holds_alternative<native::Failure>(arm64::Baseline(word, 0)))
      return 4;
  }
}
