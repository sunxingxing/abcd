// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdint>
#include <exception>

namespace abcd::arm64 {
namespace detail {
// Floating values stay in their original encoding, including NaN payloads.
template <unsigned Bits>
struct ScalarFloat {
  static_assert(Bits == 16 || Bits == 32 || Bits == 64);
  using Word = std::uint64_t;
  static constexpr unsigned fraction = Bits == 16 ? 10 : Bits == 32 ? 23 : 52;
  static constexpr Word sign = Word{1} << (Bits - 1);
  static constexpr Word magnitude = sign - 1;
  static constexpr Word quiet = Word{1} << (fraction - 1);
  static constexpr Word infinity = magnitude & ~(2 * quiet - 1);
  static bool Nan(Word value) { return (value & magnitude) > infinity; }
  static bool Signaling(Word value) { return Nan(value) && !(value & quiet); }
  static bool Equal(Word a, Word b) { return a == b || !((a | b) & magnitude); }
  static bool Less(Word a, Word b) {
    if ((a ^ b) & sign) return (a & sign) != 0;
    return (a & sign) ? a > b : a < b;
  }
  template <class State>
  static void Raise(State& s, unsigned bit) {
    if (s.fpcr & (bit << 8)) {
      s.fp_trap(bit);
      std::terminate();  // A trap must not commit a destination.
    }
    s.fpsr |= bit;
  }
  template <class State>
  static Word Unpack(State& s, Word value) {
    value &= sign | magnitude;
    constexpr unsigned flush = Bits == 16 ? 19 : 24;
    if ((s.fpcr & (1u << flush)) && (value & magnitude) &&
        !(value & infinity)) {
      if constexpr (Bits != 16) Raise(s, 1u << 7);
      return value & sign;
    }
    return value;
  }

  template <class State>
  static Word Extremum(State& s, Word a, Word b, bool minimum, bool number) {
    a = Unpack(s, a);
    b = Unpack(s, b);
    if (Nan(a) || Nan(b)) {
      const bool invalid = Signaling(a) || Signaling(b);
      if (invalid) Raise(s, 1);
      if (number && !invalid && Nan(a) != Nan(b)) return Nan(a) ? b : a;
      if (s.fpcr & (1u << 25)) return infinity | quiet;
      // Signaling inputs take priority over quiet inputs, then operand order.
      return (Signaling(a) || (!Signaling(b) && Nan(a)) ? a : b) | quiet;
    }
    if (Equal(a, b)) return minimum ? a | b : a & b;
    return Less(a, b) == minimum ? a : b;
  }
};
}  // namespace detail

template <unsigned Bits, class State>
void CompareFloat(State& s, std::uint64_t a, std::uint64_t b,
                  bool signal_all_nans) {
  using Format = detail::ScalarFloat<Bits>;
  a = Format::Unpack(s, a);
  b = Format::Unpack(s, b);
  const bool unordered = Format::Nan(a) || Format::Nan(b);
  if (unordered &&
      (signal_all_nans || Format::Signaling(a) || Format::Signaling(b)))
    Format::Raise(s, 1);
  const bool equal = !unordered && Format::Equal(a, b);
  const bool less = !unordered && !equal && Format::Less(a, b);
  s.n = less;
  s.z = equal;
  s.c = !less;
  s.v = unordered;
}

template <unsigned Bits, class State>
std::uint64_t FloatMin(State& s, std::uint64_t a, std::uint64_t b) {
  return detail::ScalarFloat<Bits>::Extremum(s, a, b, true, false);
}

template <unsigned Bits, class State>
std::uint64_t FloatMax(State& s, std::uint64_t a, std::uint64_t b) {
  return detail::ScalarFloat<Bits>::Extremum(s, a, b, false, false);
}

template <unsigned Bits, class State>
std::uint64_t FloatMinNumber(State& s, std::uint64_t a, std::uint64_t b) {
  return detail::ScalarFloat<Bits>::Extremum(s, a, b, true, true);
}

template <unsigned Bits, class State>
std::uint64_t FloatMaxNumber(State& s, std::uint64_t a, std::uint64_t b) {
  return detail::ScalarFloat<Bits>::Extremum(s, a, b, false, true);
}
}  // namespace abcd::arm64
