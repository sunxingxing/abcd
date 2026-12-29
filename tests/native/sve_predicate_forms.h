// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace sve_predicate_forms {
using std::string;
using std::to_string;

struct WhileProbe {
  string name, instruction;
  std::uint32_t word;
  unsigned reg;
};

inline std::vector<WhileProbe> WhilePredicates() {
  std::vector<WhileProbe> result;
  for (unsigned kind = 0; kind < 4; ++kind) {
    const string mnemonic = std::array{"whilelt", "whilele", "whilelo", "whilels"}[kind];
    for (unsigned size = 0; size < 4; ++size) {
      for (unsigned wide : {0u, 1u}) {
        const string prefix = wide ? "x" : "w";
        for (unsigned variant = 0; variant < 4; ++variant) {
          const unsigned dst = variant ? 15 : 0;
          const unsigned left = variant == 1 ? 31 : 0;
          const unsigned right = variant == 2 ? 31 : variant == 3 ? 0 : 1;
          const auto word = 0x25200400u | (size << 22) | (right << 16) | (wide << 12) |
                            ((kind >> 1) << 11) | (left << 5) | ((kind & 1) << 4) | dst;
          const auto reg = [&](unsigned r) { return prefix + (r == 31 ? "zr" : to_string(r)); };
          result.push_back({mnemonic + "_" + to_string(result.size()),
                            mnemonic + " p" + to_string(dst) + "." + "bhsd"[size] + "," +
                                reg(left) + "," + reg(right), word, dst});
        }
      }
    }
  }
  return result;
}

// The assembler checks every destination. Execution additionally compares
// the effects of two ordinary registers and the discard register.
struct Reader {
  string name, instruction;
  std::uint32_t word;
  unsigned governing, operand, size;
  int destination;  // PTEST writes only flags.
};

inline std::vector<Reader> Readers(std::span<const int> destinations) {
  std::vector<Reader> probes;
  probes.reserve(256 * (1 + 4 * destinations.size()));
  for (unsigned pg = 0; pg < 16; ++pg) {
    for (unsigned pn = 0; pn < 16; ++pn) {
      const auto registers = (pg << 10) | (pn << 5);
      const auto pair = to_string(pg) + "_" + to_string(pn);
      const auto operands = "p" + to_string(pg) + ",p" + to_string(pn) + ".";
      probes.push_back({"test_" + pair, "ptest " + operands + "b", 0x2550c000u | registers, pg, pn, 0, -1});
      for (unsigned size = 0; size < 4; ++size) {
        const string suffix(1, "bhsd"[size]);
        for (int rd : destinations) {
          const auto name = "count_" + suffix + "_" + pair + "_" + to_string(rd);
          const auto dest = rd == 31 ? "xzr" : "x" + to_string(rd);
          const auto word = 0x25208000u | (size << 22) | registers | static_cast<unsigned>(rd);
          probes.push_back({name, "cntp " + dest + "," + operands + suffix, word, pg, pn, size, rd});
        }
      }
    }
  }
  return probes;
}
}  // namespace sve_predicate_forms
