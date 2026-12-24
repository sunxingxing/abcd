// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdint>

namespace abcd::native {
namespace detail {
template <unsigned Element>
inline constexpr std::uint64_t lane_mask = ~std::uint64_t{0} >> (64 - Element);

template <unsigned Element, class Vector>
std::uint64_t Lane(const Vector& source, unsigned index) {
  return (std::uint64_t(source[index * Element / 64]) >>
          (index * Element % 64)) &
         lane_mask<Element>;
}

template <unsigned Element, bool Unsigned>
std::uint64_t ExtendLane(std::uint64_t value) {
  if constexpr (Unsigned) return value;
  constexpr auto sign = std::uint64_t{1} << (Element - 1);
  return (value ^ sign) - sign;
}

// Always commit whole words after reading sources. This also zeroes the
// inactive high half of short vectors and handles every register alias.
template <unsigned Bits, unsigned Element, class Vector, class Function>
Vector BuildLanes(Function generate) {
  static_assert(Bits == 64 || Bits == 128);
  static_assert(Element == 8 || Element == 16 || Element == 32 ||
                Element == 64);
  Vector result{};
  for (unsigned i = 0; i < Bits / 64; ++i) {
    std::uint64_t word = 0;
    for (unsigned offset = 0; offset < 64; offset += Element) {
      const auto value = generate((64 * i + offset) / Element);
      word |= (std::uint64_t(value) & lane_mask<Element>) << offset;
    }
    result[i] = word;
  }
  return result;
}
}  // namespace detail

template <unsigned Bits, unsigned Element, class Function, class Vector,
          class... Other>
Vector MapLanes(Function apply, const Vector& first, const Other&... other) {
  return detail::BuildLanes<Bits, Element, Vector>([&](unsigned i) {
    return apply(detail::Lane<Element>(first, i),
                 detail::Lane<Element>(other, i)...);
  });
}

// Select a pair or a single lane from the concatenated active inputs.
template <unsigned Bits, unsigned Element, class Vector>
std::uint64_t JoinedLane(const Vector& left, const Vector& right,
                         unsigned index) {
  constexpr unsigned count = Bits / Element;
  return detail::Lane<Element>(index < count ? left : right, index % count);
}

template <unsigned Bits, unsigned Element, class Function, class Vector>
Vector ShuffleLanes(Function index, const Vector& left, const Vector& right) {
  return detail::BuildLanes<Bits, Element, Vector>([&](unsigned i) {
    return JoinedLane<Bits, Element>(left, right, index(i, Bits / Element));
  });
}

template <unsigned Bits, unsigned Element, class Function, class Vector>
Vector PairLanes(Function apply, const Vector& left, const Vector& right) {
  return detail::BuildLanes<Bits, Element, Vector>([&](unsigned i) {
    return apply(JoinedLane<Bits, Element>(left, right, 2 * i),
                 JoinedLane<Bits, Element>(left, right, 2 * i + 1));
  });
}

template <unsigned Bits, unsigned Input, unsigned Output, bool Unsigned,
          class Function, class Vector>
Vector ReduceLanes(Function apply, const Vector& source) {
  const auto read = [&](unsigned i) {
    return detail::ExtendLane<Input, Unsigned>(detail::Lane<Input>(source, i));
  };
  auto value = read(0);
  for (unsigned i = 1; i < Bits / Input; ++i) value = apply(value, read(i));
  Vector result{};
  result[0] = value & detail::lane_mask<Output>;
  return result;
}

template <unsigned Input, bool Unsigned, bool Upper, class Function,
          class Vector, class... Accumulator>
Vector WidenLanes(Function apply, const Vector& left, const Vector& right,
                  const Accumulator&... accumulator) {
  return detail::BuildLanes<128, 2 * Input, Vector>([&](unsigned i) {
    const unsigned source = i + (Upper ? 64 / Input : 0);
    return apply(
        detail::ExtendLane<Input, Unsigned>(detail::Lane<Input>(left, source)),
        detail::ExtendLane<Input, Unsigned>(detail::Lane<Input>(right, source)),
        detail::Lane<2 * Input>(accumulator, i)...);
  });
}

enum class Narrowing { kTruncate, kSigned, kUnsigned, kSignedToUnsigned };

// The caller commits this word to the selected register half. Compare
// magnitudes in unsigned arithmetic even for the most negative input.
template <unsigned Output, Narrowing Mode, class Vector, class OnSaturation>
std::uint64_t NarrowLanes(const Vector& source, OnSaturation notify) {
  static_assert(Output == 8 || Output == 16 || Output == 32);
  constexpr unsigned input = 2 * Output;
  constexpr auto mask = detail::lane_mask<Output>;
  constexpr auto negative_limit = std::uint64_t{1} << (Output - 1);
  constexpr auto positive_limit =
      Mode == Narrowing::kSigned ? negative_limit - 1 : mask;
  bool saturated = false;
  std::uint64_t result = 0;
  for (unsigned i = 0; i < 64 / Output; ++i) {
    auto value = detail::Lane<input>(source, i);
    if constexpr (Mode != Narrowing::kTruncate) {
      if (Mode != Narrowing::kUnsigned && (value >> (input - 1))) {
        const auto magnitude =
            (std::uint64_t{0} - value) & detail::lane_mask<input>;
        if (Mode == Narrowing::kSignedToUnsigned ||
            magnitude > negative_limit) {
          saturated = true;
          value = Mode == Narrowing::kSignedToUnsigned ? 0 : negative_limit;
        }
      } else if (value > positive_limit) {
        saturated = true;
        value = positive_limit;
      }
    }
    result |= (value & mask) << (i * Output);
  }
  if (saturated) notify();
  return result;
}

// Detect signed overflow using the sign bits of inputs and result. No
// signed host overflow or wider-than-64-bit arithmetic is required.
template <unsigned Bits, unsigned Element, bool Unsigned, bool Subtract,
          class Vector, class OnSaturation>
Vector SaturatingLanes(const Vector& left, const Vector& right,
                       OnSaturation notify) {
  bool saturated = false;
  auto result = MapLanes<Bits, Element>(
      [&](std::uint64_t a, std::uint64_t b) -> std::uint64_t {
        constexpr auto mask = detail::lane_mask<Element>;
        constexpr auto sign = std::uint64_t{1} << (Element - 1);
        const auto value = Subtract ? a - b : a + b;
        if constexpr (Unsigned) {
          if (Subtract ? a < b : a > mask - b) {
            saturated = true;
            return Subtract ? 0 : mask;
          }
        } else if ((a ^ value) & (Subtract ? (a ^ b) : ~(a ^ b)) & sign) {
          saturated = true;
          return (a & sign) ? sign : sign - 1;
        }
        return value;
      },
      left, right);
  if (saturated) notify();
  return result;
}
}  // namespace abcd::native
