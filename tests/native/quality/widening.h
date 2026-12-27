// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "high_product.h"

namespace quality {
// Independently inspect the linked prefix of a two-word widening probe.
// Track W identities only. An X spill clobbers both overlapping words.
inline std::optional<std::array<std::size_t, 2>> WideningSites(std::string_view code) {
  if (code.size() % 4) return {};
  std::array<int, 32> inputs;
  inputs.fill(-1);
  inputs[0] = 0;
  inputs[1] = 1;
  std::map<unsigned, int> words;
  unsigned frame = 0;
  std::array<std::size_t, 2> sites{code.size(), code.size()};
  for (std::size_t i = 0; i < code.size(); i += 4) {
    const auto word = Word(code, i);
    const auto dst = word & 31u, left = (word >> 5) & 31u;
    const auto imm = (word >> 10) & 4095u;
    if (i == 0 && (word & 0xffc003ffu) == 0xd10003ffu) {
      frame = imm;
      continue;
    }
    int origin = -1;
    if ((word & 0xfffffc00u) == 0x93407c00u) {  // SXTW
      origin = inputs[left];
    } else if (left != 31 && (word & 0xffe0fc00u) == 0xcb20c000u) {  // SUB Xd,Xn,Wm,SXTW
      origin = inputs[(word >> 16) & 31u];
    } else if (left == 31 && (word & 0xffc00000u) == 0xb9000000u && 4 * imm + 4 <= frame) {
      words[4 * imm] = inputs[dst];
      continue;
    } else if (left == 31 && (word & 0xffc00000u) == 0xb9800000u) {  // LDRSW
      const auto slot = words.find(4 * imm);
      if (slot == words.end()) return {};
      origin = slot->second;
    } else if (left == 31 && (word & 0xffc00000u) == 0xf9000000u && 8 * imm + 8 <= frame) {
      words.erase(8 * imm);
      words.erase(8 * imm + 4);
      continue;
    } else if (left == 31 && (word & 0xffc00000u) == 0xf9400000u && 8 * imm + 8 <= frame) {
      inputs[dst] = -1;
      continue;
    } else {
      return {};
    }
    if (dst == 31 || origin < 0) return {};
    inputs[dst] = -1;
    sites[origin] = i;
    if (sites[0] < code.size() && sites[1] < code.size()) return sites;
  }
  return {};
}
}  // namespace quality
