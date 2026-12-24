// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <array>
#include <cstdint>

namespace abcd::arm64 {
template <class Form>
struct Encoding {
  unsigned mask;
  unsigned bits;
  Form form;
};

// Key selects five bit positions, preserving AND. A don't-care key bit
// replicates an index, never an instruction descriptor. The final mask
// check still validates all 32 bits, including reserved fields.
template <unsigned Mask, unsigned Bits, auto Key, const auto& Patterns>
struct EncodingTable {
  static constexpr bool Matches(unsigned word) { return (word & Mask) == Bits; }

  static consteval auto Boundaries() {
    std::array<unsigned, 33> offsets{};
    for (unsigned i = 0; i < std::size(Patterns); ++i) {
      const auto& p = Patterns[i];
      if ((p.bits & ~p.mask) || (p.mask & Mask) != Mask || !Matches(p.bits))
        throw "invalid encoding pattern";
      for (unsigned j = 0; j < i; ++j) {
        const auto& q = Patterns[j];
        if (((p.bits ^ q.bits) & p.mask & q.mask) == 0)
          throw "overlapping encodings";
      }
      for (unsigned key = 0; key < 32; ++key)
        if ((key & Key(p.mask)) == Key(p.bits)) ++offsets[key + 1];
    }
    for (unsigned i = 1; i < offsets.size(); ++i) offsets[i] += offsets[i - 1];
    return offsets;
  }
  static constexpr auto offsets = Boundaries();

  static consteval auto Indices() {
    static_assert(std::size(Patterns) <= 256);
    std::array<std::uint8_t, offsets.back()> indices{};
    auto cursor = offsets;
    for (unsigned i = 0; i < std::size(Patterns); ++i) {
      const auto& p = Patterns[i];
      for (unsigned key = 0; key < 32; ++key)
        if ((key & Key(p.mask)) == Key(p.bits))
          indices[cursor[key]++] = static_cast<std::uint8_t>(i);
    }
    return indices;
  }

  // Caller has already selected the major instruction class.
  static auto Classify(unsigned word) {
    static constexpr auto indices = Indices();
    const auto key = Key(word);
    for (auto i = offsets[key]; i < offsets[key + 1]; ++i) {
      const auto& p = Patterns[indices[i]];
      if ((word & p.mask) == p.bits) return p.form;
    }
    using Form = decltype(Patterns[0].form);
    return Form::kInvalid;
  }
};
}  // namespace abcd::arm64
