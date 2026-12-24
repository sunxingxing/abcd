// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <bit>
#include <cstdio>

#include "abcd/graph/dense_components.h"

namespace {
// Exhaust all directed four-node graphs, including self edges. The
// independent oracle uses transitive closure rather than a DFS.
struct Adjacency {
  std::array<unsigned, 4> rows;
  unsigned Size() const { return 4; }
  unsigned First(unsigned node) const {
    return rows[node] ? rows[node] : UINT32_MAX;
  }
  unsigned Next(unsigned, unsigned bits) const {
    bits &= bits - 1;
    return bits ? bits : UINT32_MAX;
  }
  unsigned Target(unsigned, unsigned bits) const {
    return std::countr_zero(bits);
  }
};

bool Check(unsigned mask) {
  Adjacency graph{};
  for (unsigned i = 0; i < 4; ++i) graph.rows[i] = (mask >> (4 * i)) & 15;
  auto reachable = graph.rows;
  for (unsigned k = 0; k < 4; ++k)
    for (auto& row : reachable)
      if (row & (1u << k)) row |= reachable[k];

  std::array<std::byte, 512> buffer;
  std::pmr::monotonic_buffer_resource memory(buffer.data(), buffer.size());
  unsigned retired = 0;
  bool valid = true;
  abcd::graph::VisitDenseComponents(
      graph, memory, [&](auto group, bool cyclic) {
        unsigned members = 0;
        for (auto node : group) {
          if (node >= 4 || ((members | retired) & (1u << node))) {
            valid = false;
            return;
          }
          members |= 1u << node;
        }
        if (!members) valid = false;
        for (auto node : group) {
          if (cyclic != bool(reachable[node] & (1u << node))) valid = false;
          if (reachable[node] & ~(members | retired)) valid = false;
          for (unsigned i = 0; i < 4; ++i) {
            const bool equivalent =
                node == i || ((reachable[node] & (1u << i)) &&
                              (reachable[i] & (1u << node)));
            if (equivalent != bool(members & (1u << i))) valid = false;
          }
        }
        retired |= members;
      });
  return valid && retired == 15;
}

// Wide cursors and a long cycle exercise both non-recursive stacks.
struct Ring {
  unsigned Size() const { return 100000; }
  std::uint64_t First(unsigned) const { return 1ull << 34; }
  std::uint64_t Next(unsigned, std::uint64_t) const { return UINT64_MAX; }
  unsigned Target(unsigned id, std::uint64_t cursor) const {
    return cursor == First(id) ? (id + 1) % Size() : id;
  }
};
}  // namespace

int main() {
  for (unsigned mask = 0; mask < 65536; ++mask)
    if (!Check(mask)) {
      std::fprintf(stderr, "component mismatch for graph %04x\n", mask);
      return 1;
    }
  Ring ring;
  unsigned groups = 0;
  std::size_t members = 0;
  abcd::graph::VisitDenseComponents(ring, *std::pmr::new_delete_resource(),
                                    [&](auto group) {
                                      ++groups;
                                      members += group.size();
                                    });
  return groups == 1 && members == ring.Size() ? 0 : 2;
}
