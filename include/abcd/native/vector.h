// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <array>
#include <bit>
#include <cstdint>
#include <type_traits>

#include "abcd/native/vector_layout.h"

namespace abcd::native {
// Return the full byte product. The lane builder truncates only for the
// non-widening form, after reading both original operands.
constexpr std::uint16_t PolynomialByteProduct(std::uint8_t a, std::uint8_t b) {
  std::uint16_t result = 0;
  for (unsigned bit = 0; bit < 8; ++bit)
    if ((b >> bit) & 1u) result ^= a << bit;
  return result;
}

// A single 128-bit lane spans both words. Keep shift counts below 64
// without requiring a compiler-specific wide integer type.
template <bool Upper, class Vector>
constexpr Vector PolynomialProductWide(const Vector& left,
                                       const Vector& right) {
  const std::uint64_t a = left[Upper], b = right[Upper];
  Vector result{};
  result[0] = (b & 1) ? a : 0;
  for (unsigned bit = 1; bit < 64; ++bit) {
    if (!((b >> bit) & 1u)) continue;
    result[0] ^= a << bit;
    result[1] ^= a >> (64 - bit);
  }
  return result;
}

// A single captured lane can serve any number of consumers, including
// when its register also supplies the destination or accumulator.
template <unsigned Element>
struct SelectedLane {
  std::uint64_t value;
};

namespace detail {
template <unsigned Element>
std::uint64_t Lane(SelectedLane<Element> source, unsigned) {
  return source.value;
}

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
  static_assert(Bits == Element || Bits == 64 || Bits == 128);
  static_assert(Element == 8 || Element == 16 || Element == 32 ||
                Element == 64);
  Vector result{};
  if constexpr (Bits == Element) {
    result[0] = std::uint64_t(generate(0)) & lane_mask<Element>;
    return result;
  }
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

// Each pair is (real, imaginary). A multiply-add instruction contributes
// one component of the left input, not a full complex multiplication.
template <unsigned Bits, unsigned Element, unsigned Turns, int Pair = -1,
          class Function, class Vector, class... Accumulator>
Vector ComplexLanes(Function apply, const Vector& left, const Vector& right,
                    const Accumulator&... accumulator) {
  static_assert(Turns < 4 && Bits >= 2 * Element);
  static_assert(Pair >= -1 && Pair < int(Bits / (2 * Element)));
  static_assert(sizeof...(Accumulator) == 1 ||
                (sizeof...(Accumulator) == 0 && Pair == -1 && (Turns & 1)));
  constexpr auto sign = std::uint64_t{1} << (Element - 1);
  return detail::BuildLanes<Bits, Element, Vector>([&](unsigned lane) {
    const unsigned base = lane & ~1u;
    const unsigned part = lane & 1;
    const unsigned source = Pair < 0 ? base : 2 * Pair;
    const unsigned component = sizeof...(Accumulator) ? Turns & 1 : part;
    const auto a = detail::Lane<Element>(left, base + component);
    const auto b = detail::Lane<Element>(right, source + (part ^ (Turns & 1)));
    const bool negative =
        Turns == 2 || (Turns == 1 && !part) || (Turns == 3 && part);
    return apply(a, negative ? b ^ sign : b,
                 detail::Lane<Element>(accumulator, lane)...);
  });
}

// Evaluate exactly the selected input lanes before committing any part of
// the destination. In particular a later trapping lane leaves it intact.
template <unsigned Output, unsigned Input, bool Upper, class Function,
          class Vector>
Vector ConvertLanes(Function apply, const Vector& source) {
  static_assert(Output == 2 * Input || Input == 2 * Output);
  static_assert(!Upper || Output > Input);
  constexpr unsigned bits = Output > Input ? 128 : 64;
  constexpr unsigned first = Upper ? 64 / Input : 0;
  return detail::BuildLanes<bits, Output, Vector>([&](unsigned i) {
    return apply(detail::Lane<Input>(source, first + i));
  });
}

// Pair conversions commit two contiguous halves but evaluate corresponding
// lanes alternately. A trap must leave even an aliased destination intact.
template <unsigned Bits, unsigned Input, class Function, class Vector>
Vector NarrowLanePair(Function apply, const Vector& left, const Vector& right) {
  static_assert(Bits == 64 || Bits == 128);
  static_assert(Input == 16 || (Input == 32 && Bits == 64));
  Vector result{};
  constexpr unsigned count = Bits / 16;
  for (unsigned i = 0; i < count; ++i) {
    const auto a = apply(detail::Lane<Input>(left, i));
    const auto b = apply(detail::Lane<Input>(right, i));
    result[0] |= std::uint64_t(a) << (8 * i);
    result[count / 8] |= std::uint64_t(b) << (8 * ((i + count) % 8));
  }
  return result;
}

template <unsigned Bits, unsigned Element, class Function, class Vector,
          class... Other>
Vector MapLanes(Function apply, const Vector& first, const Other&... other) {
  return detail::BuildLanes<Bits, Element, Vector>([&](unsigned i) {
    return apply(detail::Lane<Element>(first, i),
                 detail::Lane<Element>(other, i)...);
  });
}

template <unsigned Bits, unsigned Element, unsigned Group, class Vector>
Vector ReverseGroups(const Vector& source) {
  static_assert(Group <= Bits && Group > Element && std::has_single_bit(Group));
  return detail::BuildLanes<Bits, Element, Vector>([&](unsigned i) {
    return detail::Lane<Element>(source, i ^ (Group / Element - 1));
  });
}

template <unsigned Element>
unsigned CountLeadingSign(std::uint64_t value) {
  // Complement a negative lane within its own width, then omit the sign bit.
  if (value >> (Element - 1)) value ^= detail::lane_mask<Element>;
  return std::countl_zero(value) - (65 - Element);
}

inline unsigned ReverseByte(unsigned value) {
  value = ((value & 0x55) << 1) | ((value >> 1) & 0x55);
  value = ((value & 0x33) << 2) | ((value >> 2) & 0x33);
  return ((value & 15) << 4) | (value >> 4);
}

template <unsigned Element, bool Negate, class Notify>
std::uint64_t SaturatingMagnitude(std::uint64_t value, Notify notify) {
  constexpr auto sign = std::uint64_t{1} << (Element - 1);
  if (value == sign) {
    notify();
    return sign - 1;
  }
  return Negate || (value & sign) ? 0 - value : value;
}

// Bias a signed accumulator to [0, mask]. The operand of the other
// signedness can then be checked against headroom without a wider type.
template <unsigned Element, bool UnsignedAccumulator, class Notify>
std::uint64_t MixedSaturatingAdd(std::uint64_t a, std::uint64_t b,
                                 Notify notify) {
  constexpr auto sign = std::uint64_t{1} << (Element - 1);
  constexpr auto mask = detail::lane_mask<Element>;
  constexpr auto bias = UnsignedAccumulator ? 0 : sign;
  if (UnsignedAccumulator && (b & sign)) {
    const auto magnitude = (0 - b) & mask;
    if (a >= magnitude) return a - magnitude;
    notify();
    return 0;
  }
  if (b <= mask - (a ^ bias)) return a + b;
  notify();
  return mask ^ bias;
}

// A 128-bit register holds one or more independent 2x2 tiles. Each
// source element may itself represent a packed pair for widening dots.
template <unsigned Element, class Function, class Vector>
Vector MapMatrixTiles(Function apply, const Vector& left, const Vector& right,
                      const Vector& accumulator) {
  static_assert(Element == 16 || Element == 32);
  return detail::BuildLanes<128, Element, Vector>([&](unsigned i) {
    const unsigned tile = i & ~3u;
    const unsigned row = tile + (i & 2);
    const unsigned column = tile + 2 * (i & 1);
    return apply(detail::Lane<Element>(left, row), detail::Lane<Element>(left, row + 1),
                 detail::Lane<Element>(right, column), detail::Lane<Element>(right, column + 1),
                 detail::Lane<Element>(accumulator, i));
  });
}

// Each accumulator combines one row of the left input and one column
// of the right. A plain dot product uses corresponding four-byte groups.
template <unsigned Bits, bool Matrix, class Function, class Vector, class Right>
Vector AccumulateGroups(Function apply, const Vector& left, const Right& right,
                        const Vector& accumulator) {
  static_assert(!Matrix || Bits == 128);
  return detail::BuildLanes<Bits, 32, Vector>([&](unsigned i) {
    auto sum = detail::Lane<32>(accumulator, i);
    for (unsigned k = 0; k < (Matrix ? 2u : 1u); ++k) {
      const auto a = detail::Lane<32>(left, Matrix ? 2 * (i / 2) + k : i);
      const auto b = detail::Lane<32>(right, Matrix ? 2 * (i % 2) + k : i);
      sum = apply(a, b, sum);
    }
    return sum;
  });
}

// Unsigned arithmetic preserves the low 32 bits even for negative sums.
template <unsigned Bits, bool UnsignedLeft, bool UnsignedRight, bool Matrix,
          class Vector, class Right>
Vector AccumulateByteProducts(const Vector& left, const Right& right,
                              const Vector& accumulator) {
  return AccumulateGroups<Bits, Matrix>([](auto a, auto b, auto sum) {
    for (unsigned j = 0; j < 4; ++j) {
      sum += detail::ExtendLane<8, UnsignedLeft>(a & 255) *
             detail::ExtendLane<8, UnsignedRight>(b & 255);
      a >>= 8;
      b >>= 8;
    }
    return sum;
  }, left, right, accumulator);
}

// These operations consume at most 32-bit lanes. Preserve the extra bit
// before halving, including unsigned subtraction with a negative difference.
// Only the low Element bits survive, so a logical shift of the extended
// two's-complement result also implements floor division for negative values.
template <unsigned Element, bool Unsigned, bool Subtract, bool Round>
std::uint64_t HalveLane(std::uint64_t a, std::uint64_t b) {
  static_assert(Element == 8 || Element == 16 || Element == 32);
  a = detail::ExtendLane<Element, Unsigned>(a);
  b = detail::ExtendLane<Element, Unsigned>(b);
  const auto value = Subtract ? a - b : a + b;
  return ((value + Round) >> 1) & detail::lane_mask<Element>;
}

template <unsigned Element, bool Unsigned>
std::uint64_t AbsoluteDifference(std::uint64_t a, std::uint64_t b) {
  // Translate both inputs into unsigned order. Widening callers may have
  // already extended the sign, so normalize to the original width first.
  constexpr auto bias = Unsigned ? 0 : std::uint64_t{1} << (Element - 1);
  a = (a & detail::lane_mask<Element>)^bias;
  b = (b & detail::lane_mask<Element>)^bias;
  return a > b ? a - b : b - a;
}

template <unsigned Element, bool Unsigned = true, class Vector>
std::uint64_t ReadLane(const Vector& source, unsigned index) {
  return detail::ExtendLane<Element, Unsigned>(
      detail::Lane<Element>(source, index));
}
template <unsigned Bits, unsigned Element, class Vector>
void BroadcastLane(Vector& target, std::uint64_t value) {
  target = detail::BuildLanes<Bits, Element, Vector>(
      [&](unsigned) { return value; });
}
template <unsigned Element, class Vector>
void InsertLane(Vector& target, unsigned index, std::uint64_t value) {
  constexpr auto mask = detail::lane_mask<Element>;
  const unsigned offset = index * Element % 64;
  auto& word = target[index * Element / 64];
  word = (word & ~(mask << offset)) | ((value & mask) << offset);
}

// One callback per element, in memory order. The caller supplies the
// artifact byte order and access checks. All load results are staged until
// the final callback succeeds. Stores retain earlier successful writes.
template <unsigned Bits, unsigned Element, unsigned Count,
          StructureLayout Layout, bool Load, class Registers, class Access>
void TransferStructure(Registers& registers, unsigned first, unsigned lane,
                       Access access) {
  static_assert(Count >= 1 && Count <= 4);
  constexpr unsigned lanes = Bits / Element;
  static_assert(Layout != StructureLayout::kNone);
  constexpr bool single = SingleElement(Layout);
  constexpr auto sequence = StructureSequence(Layout, Bits, Element, Count);
  static_assert(sequence.Bytes() != 0);
  using Vector = std::remove_reference_t<decltype(registers[first])>;
  std::array<Vector, Load ? Count : 0> pending{};
  for (unsigned i = 0; i < sequence.count; ++i) {
    const unsigned reg =
        Layout == StructureLayout::kContiguous ? i / lanes : i % Count;
    const unsigned position = single ? lane
                              : Layout == StructureLayout::kContiguous
                                  ? i % lanes
                                  : i / Count;
    const unsigned offset = sequence.At(i)->offset;
    if constexpr (Load) {
      const auto value = access(offset);
      if constexpr (Layout == StructureLayout::kLane)
        pending[reg] = registers[(first + reg) % 32];
      if constexpr (Layout == StructureLayout::kReplicate)
        BroadcastLane<Bits, Element>(pending[reg], value);
      else
        InsertLane<Element>(pending[reg], position, value);
    } else
      access(offset,
             ReadLane<Element>(registers[(first + reg) % 32], position));
  }
  if constexpr (Load)
    for (unsigned i = 0; i < Count; ++i)
      registers[(first + i) % 32] = pending[i];
}

// Table and packed indices may alias the destination. Publish the whole
// result only after reading every lane, including a wrapped table register.
template <unsigned Bits, unsigned Count, bool Extend, unsigned Element,
          unsigned IndexBits, class Registers>
void LookupLanes(Registers& registers, unsigned destination, unsigned first,
                 unsigned indices, unsigned part) {
  static_assert(Count >= 1 && Count <= 4);
  static_assert(Element == 8 || Element == 16);
  static_assert(IndexBits == 2 || IndexBits == 4 || IndexBits == 8);
  constexpr unsigned lanes = 128 / Element;
  using Vector = std::remove_reference_t<decltype(registers[destination])>;
  registers[destination] =
      detail::BuildLanes<Bits, Element, Vector>([&](unsigned i) -> std::uint64_t {
        const auto index = detail::Lane<IndexBits>(registers[indices], part * lanes + i);
        if (index >= Count * lanes)
          return Extend ? detail::Lane<Element>(registers[destination], i) : 0;
        return detail::Lane<Element>(registers[(first + index / lanes) % 32],
                                     index % lanes);
      });
}

template <unsigned Bits, unsigned Count, bool Extend, class Registers>
void LookupBytes(Registers& registers, unsigned destination, unsigned first,
                 unsigned indices) {
  LookupLanes<Bits, Count, Extend, 8, 8>(registers, destination, first, indices, 0);
}

// Variable shifts interpret only the low byte of the shift operand.
inline int SignedShiftCount(std::uint64_t value) {
  return int(value & 127) - int(value & 128);
}

template <unsigned Element, bool Unsigned, bool Round>
std::uint64_t ShiftLane(std::uint64_t value, int count) {
  if (count >= 0) return unsigned(count) >= Element ? 0 : value << count;
  const unsigned shift = 0u - unsigned(count);
  const bool negative = !Unsigned && (value >> (Element - 1));
  const auto fill = negative ? ~std::uint64_t{0} : 0;
  if (shift > Element) return Round ? 0 : fill;
  const auto base =
      shift == Element ? fill : (value >> shift) | (fill << (Element - shift));
  // The discarded top bit performs rounding without overflowing a full word.
  return base + (Round ? ((value >> (shift - 1)) & 1) : 0);
}

template <unsigned Element, bool Unsigned, bool ToUnsigned, bool Round,
          class Notify>
std::uint64_t SaturatingShift(std::uint64_t value, int count, Notify notify) {
  constexpr auto mask = detail::lane_mask<Element>;
  constexpr auto sign = std::uint64_t{1} << (Element - 1);
  if (count < 0) return ShiftLane<Element, Unsigned, Round>(value, count);
  if (!value) return 0;
  const bool negative = !Unsigned && (value & sign);
  const auto limit = negative ? (ToUnsigned ? 0 : sign)
                              : (Unsigned || ToUnsigned ? mask : sign - 1);
  const auto magnitude = negative ? (-value & mask) : value;
  if (unsigned(count) >= Element || magnitude > (limit >> count)) {
    notify();
    return limit;
  }
  return value << count;
}

template <unsigned Element>
std::uint64_t ShiftInsert(std::uint64_t value, std::uint64_t old, int count) {
  const auto replaced =
      ShiftLane<Element, true, false>(detail::lane_mask<Element>, count);
  return (old & ~replaced) | ShiftLane<Element, true, false>(value, count);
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

// Preserve pair grouping and left-to-right exception order. A linear fold
// can choose a different NaN payload even for min/max operations.
template <unsigned Bits, unsigned Element, class Function, class Vector>
Vector TreeReduceLanes(Function apply, const Vector& source) {
  static_assert(Bits / Element == 2 || Bits / Element == 4 ||
                Bits / Element == 8);
  std::uint64_t values[Bits / Element];
  for (unsigned i = 0; i < Bits / Element; ++i)
    values[i] = detail::Lane<Element>(source, i);
  for (unsigned n = Bits / Element; n > 1; n /= 2)
    for (unsigned i = 0; i < n / 2; ++i)
      values[i] = apply(values[2 * i], values[2 * i + 1]);
  Vector result{};
  result[0] = values[0] & detail::lane_mask<Element>;
  return result;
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

template <unsigned Bits, unsigned Input, bool Unsigned, class Function,
          class Vector, class... Accumulator>
Vector WidenPairs(Function apply, const Vector& source,
                  const Accumulator&... accumulator) {
  return detail::BuildLanes<Bits, 2 * Input, Vector>([&](unsigned i) {
    return apply(ReadLane<Input, Unsigned>(source, 2 * i),
                 ReadLane<Input, Unsigned>(source, 2 * i + 1),
                 detail::Lane<2 * Input>(accumulator, i)...);
  });
}

// Unsigned wrap followed by the output mask also handles a carry out of
// the widest input lane. The caller commits only the selected register half.
template <unsigned Output, bool Round, class Function, class Vector>
std::uint64_t NarrowHigh(Function apply, const Vector& left,
                         const Vector& right) {
  constexpr auto bias = Round ? std::uint64_t{1} << (Output - 1) : 0;
  return detail::BuildLanes<64, Output, Vector>([&](unsigned i) {
    return (apply(detail::Lane<2 * Output>(left, i),
                  detail::Lane<2 * Output>(right, i)) +
            bias) >>
           Output;
  })[0];
}

template <unsigned Input, bool Unsigned, bool Upper, bool WideLeft = false,
          unsigned Bits = 128, bool Interleaved = false, class Function,
          class Vector, class Right, class... Accumulator>
Vector WidenLanes(Function apply, const Vector& left, const Right& right,
                  const Accumulator&... accumulator) {
  static_assert(Bits == 128 || Bits == 64 || (Bits == 2 * Input && !Upper));
  return detail::BuildLanes<Bits, 2 * Input, Vector>([&](unsigned i) {
    const unsigned source = Interleaved ? 2 * i + unsigned(Upper)
                                        : i + (Upper ? Bits / (2 * Input) : 0);
    const auto a = WideLeft ? detail::Lane<2 * Input>(left, i)
                            : ReadLane<Input, Unsigned>(left, source);
    return apply(a, ReadLane<Input, Unsigned>(right, source),
                 detail::Lane<2 * Input>(accumulator, i)...);
  });
}

template <unsigned Input, bool Unsigned, bool Upper, class Vector>
Vector WidenShift(const Vector& value, unsigned distance) {
  return detail::BuildLanes<128, 2 * Input, Vector>([&](unsigned i) {
    return ReadLane<Input, Unsigned>(value, i + (Upper ? 64 / Input : 0))
           << distance;
  });
}

enum class Narrowing { kTruncate, kSigned, kUnsigned, kSignedToUnsigned };

// The caller commits this word to the selected register half. Compare
// magnitudes in unsigned arithmetic even for the most negative input.
template <unsigned Output, Narrowing Mode, unsigned Shift = 0,
          bool Round = false, unsigned Bits = 64, class Vector,
          class OnSaturation>
std::uint64_t NarrowLanes(const Vector& source, OnSaturation notify) {
  static_assert(Output == 8 || Output == 16 || Output == 32);
  constexpr unsigned input = 2 * Output;
  constexpr auto mask = detail::lane_mask<Output>;
  constexpr auto negative_limit = std::uint64_t{1} << (Output - 1);
  constexpr auto positive_limit =
      Mode == Narrowing::kSigned ? negative_limit - 1 : mask;
  bool saturated = false;
  std::uint64_t result = 0;
  static_assert(Bits == 64 || Bits == Output);
  for (unsigned i = 0; i < Bits / Output; ++i) {
    auto value = detail::Lane<input>(source, i);
    if constexpr (Shift) {
      static_assert(Shift <= Output);
      constexpr bool logical =
          Mode == Narrowing::kUnsigned || Mode == Narrowing::kTruncate;
      value = ShiftLane<input, logical, Round>(value, -int(Shift)) &
              detail::lane_mask<input>;
    }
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

template <unsigned Element, bool Subtract, class Notify>
std::uint64_t SignedSaturatingSum(std::uint64_t a, std::uint64_t b,
                                  Notify notify) {
  constexpr auto sign = std::uint64_t{1} << (Element - 1);
  const auto value = Subtract ? a - b : a + b;
  if ((a ^ value) & (Subtract ? (a ^ b) : ~(a ^ b)) & sign) {
    notify();
    return (a & sign) ? sign : sign - 1;
  }
  return value;
}

// Cancel the factor of two against the shift before multiplying. A
// 32-bit signed product and its rounding bias then fit in int64_t.
// Subtraction negates the product BEFORE rounding. An integral accumulator
// can be added after shifting, but saturation must remain the final step.
template <unsigned Input, bool Round, bool Subtract = false, class Notify>
std::uint64_t DoubleMultiplyHigh(std::uint64_t a, std::uint64_t b,
                                 Notify notify, std::uint64_t accumulator = 0) {
  static_assert(Input == 16 || Input == 32);
  constexpr auto sign = std::int64_t{1} << (Input - 1);
  const auto as_signed = [](std::uint64_t lane) {
    return static_cast<std::int64_t>(detail::ExtendLane<Input, false>(lane));
  };
  const auto product = as_signed(a) * as_signed(b);
  const auto biased = (Subtract ? -product : product) + (Round ? sign / 2 : 0);
  const auto value = as_signed(accumulator) + (biased >> (Input - 1));
  if (value >= sign || value < -sign) {
    notify();
    return value < 0 ? sign : sign - 1;
  }
  return static_cast<std::uint64_t>(value) & detail::lane_mask<Input>;
}

// WidenLanes supplies sign-extended inputs. Saturate twice for an
// accumulating operation, preserving both contributions to the sticky flag.
template <unsigned Input, bool Subtract, class Notify, class... Accumulator>
std::uint64_t DoubleMultiplyLong(std::uint64_t a, std::uint64_t b,
                                 Notify notify, Accumulator... accumulator) {
  static_assert(Input == 16 || Input == 32);
  static_assert(sizeof...(accumulator) <= 1);
  const auto product = a * b;
  const auto doubled =
      SignedSaturatingSum<2 * Input, false>(product, product, notify);
  if constexpr (sizeof...(accumulator))
    return SignedSaturatingSum<2 * Input, Subtract>(accumulator..., doubled,
                                                    notify);
  return doubled;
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
        if constexpr (Unsigned) {
          if (Subtract ? a < b : a > mask - b) {
            saturated = true;
            return Subtract ? 0 : mask;
          }
          return Subtract ? a - b : a + b;
        } else {
          return SignedSaturatingSum<Element, Subtract>(
              a, b, [&] { saturated = true; });
        }
      },
      left, right);
  if (saturated) notify();
  return result;
}
}  // namespace abcd::native
