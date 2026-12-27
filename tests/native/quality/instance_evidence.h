// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "contract.h"

#include <algorithm>
#include <string_view>

namespace quality::instances {
// These straight-line functions have dense physical instruction indices.
// Find the definition independently of the published offset and view ID.
inline bool Pair(std::uint32_t word) { return (word & 0x3e000000u) == 0x28000000u; }
inline bool Single(std::uint32_t word) { return (word & 0x3e000000u) == 0x38000000u; }

inline std::optional<std::size_t> Definition(const Json& words, std::size_t call,
                                             const ReadArgument& argument) {
  if (call % 4 || call / 4 >= words.size() ||
      (words.at(call / 4).get<std::uint32_t>() & 0x7c000000u) != 0x14000000u) return {};
  const unsigned reg = argument.slot;
  for (auto i = call / 4; i;) {
    const auto word = words.at(--i).get<std::uint32_t>();
    if ((word & 0x1c000000u) == 0x14000000u) return {};
    if (word == 0xd503201fu) continue;
    const auto left = (word >> 5) & 31u;
    if (Single(word) || Pair(word)) {
      const bool update = Pair(word) ? (word & (1u << 23)) : (word & 0x03200400u) == 0x400u;
      if (update && left == reg) return {};
      if ((word & (1u << 22)) && ((word & 31u) == reg || (Pair(word) && ((word >> 10) & 31u) == reg)))
        return {};
      continue;
    }
    if ((word & 31u) != reg) continue;
    if ((word & 0xbf800000u) != 0x91000000u || left == 31) return {};
    const std::int64_t amount = ((word >> 10) & 4095u) << ((word & (1u << 22)) ? 12 : 0);
    if ((word & (1u << 30) ? -amount : amount) != argument.displacement) return {};
    return i * 4;
  }
  return {};
}

// Check the address definition relative to every callback and direct call,
// including stack accesses that parameter layouts intentionally omit.
inline std::vector<string> EvaluationOrder(const Json& words, std::span<const std::size_t> offsets) {
  std::vector<string> operations;
  for (std::size_t i = 0; i < words.size(); ++i) {
    const auto word = words.at(i).get<std::uint32_t>();
    if (std::ranges::find(offsets, i * 4) != offsets.end())
      operations.push_back("child" + std::to_string(i + 1));
    // A terminal B is the linked tail transfer. Internal B instructions
    // in the forwarding diamond only connect blocks.
    if ((word & 0xfc000000u) == 0x94000000u ||
        (i + 1 == words.size() && (word & 0xfc000000u) == 0x14000000u))
      operations.emplace_back("call");
    if (!Single(word) && !Pair(word)) continue;
    const string op = word & (1u << 22) ? "load" : "store";
    operations.push_back(op + (Pair(word) ? "_pair_le" : "_le"));
  }
  return operations;
}

struct Syntax {
  std::size_t headers = 0, declarations = 0;
  std::size_t element_fields = 0;
  std::size_t field_bases = 0;
  bool ordered = false;
  std::vector<string> operations;

  static constexpr std::string_view header = "#include \"abcd/native/guest_subobject.h\"";

  void CheckPrefix(std::string_view source, std::size_t arrays, std::size_t fields) {
    string expected;
    if (arrays) expected += "#include \"abcd/native/address_array.h\"\n";
    if (fields) expected += "#include \"abcd/native/guest_field.h\"\n";
    expected += header;
    ordered = headers == 1 && arrays <= 1 && fields <= 1 && source.starts_with(expected + "\n");
  }
};
}  // namespace quality::instances
