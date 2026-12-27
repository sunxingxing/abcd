// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace routes {
// A flat edge list and repeated relaxation avoid sharing the guest's
// adjacency, indexed heap, saturation and callback implementations.
inline std::string Reference() {
  using Word = std::uint32_t;
  struct Edge { Word from, to, time, toll; };
  std::string output;
  for (Word batch = 0; batch < 16; ++batch) {
    const Word size = 17 + batch * 113, seed = batch * 991 + 37;
    const Word split = seed % 2 ? size : size / 2;
    std::vector<Edge> edges;
    Word state = seed;
    for (Word city = 0; city < size; ++city) {
      if (city == split) state = seed + 1;
      const Word offset = city < split ? 0 : split;
      const Word length = city < split ? split : size - split;
      edges.push_back({city, offset + (city - offset + 1) % length, 100, 0});
      for (unsigned i = 0; i < 5; ++i) {
        state = state * 1103515245u + 12345;
        edges.push_back({city, offset + (state >> 8) % length, state % 128 + 1, state >> 28});
      }
    }
    Word reached = 0, maximum = 0, total = 0, checksum = 0;
    for (Word mode = 0; mode < 3; ++mode) {
      std::vector<Word> distance(size, UINT32_MAX);
      distance[(seed + 97 * mode) % size] = 0;
      bool changed = true;
      while (changed) {
        changed = false;
        for (auto [from, to, time, toll] : edges) {
          if (mode == 2 && toll) continue;
          const std::uint64_t candidate = std::uint64_t{distance[from]} + time +
                                          (mode == 1 ? 4 * toll : 0);
          if (candidate < distance[to]) {
            distance[to] = static_cast<Word>(candidate);
            changed = true;
          }
        }
      }
      for (Word city = 0; city < size; ++city) {
        const Word value = distance[city];
        if (value == UINT32_MAX) continue;
        ++reached;
        maximum = std::max(maximum, value);
        total += value;
        checksum ^= city * 65537u ^ value * 257u;
      }
    }
    for (Word word : {1u, reached, maximum, total, checksum})
      for (unsigned shift = 0; shift < 32; shift += 8)
        output.push_back(static_cast<char>(word >> shift));
  }
  return output;
}
}  // namespace routes
