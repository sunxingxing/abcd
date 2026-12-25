// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <array>
#include <bit>
#include <cstdint>
#include <exception>
#include <type_traits>
#include <utility>

namespace abcd::arm64 {
// Invoke only after the conversion completes. The target supplies effective
// merging state including streaming-mode restrictions, not just raw FPCR.
template <unsigned Bits, class State>
void CommitScalarConversion(State& s, unsigned dst, std::uint64_t result) {
  static_assert(Bits == 16 || Bits == 32 || Bits == 64);
  constexpr auto mask = ~std::uint64_t{0} >> (64 - Bits);
  auto& v = s.vectors[dst];
  if (s.fp_merging())
    v[0] = (v[0] & ~mask) | (result & mask);
  else
    v = {result & mask, 0};
}

namespace detail {
// Both fixed-point and floating estimates select a nine-bit significand
// by the midpoint of an input interval. No host floating-point operations.
template <bool Root>
constexpr unsigned EstimateSignificand(unsigned index) {
  static_assert(sizeof(unsigned) >= 4);
  // Round 2^18 / (2*index + 1) to the nearest integer.
  if constexpr (!Root) return ((1u << 19) / (2 * index + 1) + 1) >> 1;
  // The upper half has twice the interval width. Round sqrt(2^26 / d)
  // by comparing squared half-integer thresholds, preserving exact ties.
  const unsigned d = index < 256 ? 2 * index + 1 : 2 * (index | 1);
  unsigned lo = 256, hi = 511;
  while (lo < hi) {
    const unsigned mid = (lo + hi) / 2;
    const unsigned threshold = 2 * mid + 1;
    if (d * threshold * threshold <= (1u << 28))
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo;
}

template <bool Root>
inline constexpr auto estimate_table = [] {
  std::array<std::uint16_t, 256> table{};
  for (unsigned i = 0; i < table.size(); ++i) {
    const unsigned index = !Root ? i + 256 : i < 128 ? i + 128 : i * 2;
    table[i] = static_cast<std::uint16_t>(EstimateSignificand<Root>(index));
  }
  return table;
}();

static_assert(estimate_table<false>.front() == 511 &&
              estimate_table<false>.back() == 256);
static_assert(estimate_table<true>.front() == 511 &&
              estimate_table<true>.back() == 256);

template <bool Root>
unsigned Estimate(unsigned index) {
  const unsigned slot = !Root         ? index - 256
                        : index < 256 ? index - 128
                                      : index / 2;
  return estimate_table<Root>[slot];
}

// BF16 dot products suppress traps and status updates in both modes.
struct QuietBFloatState;
struct BFloatDotState {
  unsigned fpcr;
  bool standard;
  unsigned fpsr = 0;
  void fp_trap(unsigned) { std::terminate(); }
};

// Floating values stay in their original encoding, including NaN payloads.
template <unsigned Bits, bool BFloat = false>
struct ScalarFloat {
  static_assert(!BFloat || Bits == 16);
  static_assert(Bits == 16 || Bits == 32 || Bits == 64);
  using Word = std::uint64_t;
  static constexpr unsigned fraction =
      BFloat ? 7 : Bits == 16 ? 10 : Bits == 32 ? 23 : 52;
  static constexpr unsigned flush = Bits == 16 && !BFloat ? 19 : 24;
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
    bool flush_input = s.fpcr & (1u << flush);
    if constexpr (std::is_same_v<State, BFloatDotState>)
      flush_input = s.standard || (s.fpcr & 1u) || (flush_input && !(s.fpcr & 2u));
    if (flush_input && (value & magnitude) &&
        !(value & infinity)) {
      if constexpr (Bits != 16) Raise(s, 1u << 7);
      return value & sign;
    }
    return value;
  }

  template <class State>
  static Word PropagateNan(State& s, Word a, Word b) {
    if (Signaling(a) || Signaling(b)) Raise(s, 1);
    if (s.fpcr & (1u << 25)) return infinity | quiet;
    // Signaling inputs take priority over quiet inputs, then operand order.
    return (Signaling(a) || (!Signaling(b) && Nan(a)) ? a : b) | quiet;
  }
  template <class State>
  static Word Extremum(State& s, Word a, Word b, bool minimum, bool number) {
    a = Unpack(s, a);
    b = Unpack(s, b);
    if (Nan(a) || Nan(b)) {
      if (number && !Signaling(a) && !Signaling(b) && Nan(a) != Nan(b))
        return Nan(a) ? b : a;
      return PropagateNan(s, a, b);
    }
    if (Equal(a, b)) return minimum ? a | b : a & b;
    return Less(a, b) == minimum ? a : b;
  }
  template <class State>
  static Word AbsoluteExtremum(State& s, Word a, Word b, bool minimum) {
    // Ignore alternative handling and flush controls. NaN processing sees
    // the original signs and payloads, before taking either magnitude.
    if (Nan(a) || Nan(b)) return PropagateNan(s, a, b) & (sign | magnitude);
    a &= magnitude;
    b &= magnitude;
    return (minimum ? a < b : a > b) ? a : b;
  }
  static constexpr Word unit = Word{1} << fraction;
  static constexpr int bias = (infinity >> fraction) / 2;
  static constexpr int minimum = 1 - bias;
  struct Finite {
    Word significand;
    int exponent;
  };
  // Nonzero finite operands have a leading one at bit fraction.
  static Finite Normalize(Word value) {
    const int exponent = static_cast<int>((value & infinity) >> fraction);
    const Word mantissa = value & (unit - 1);
    if (exponent) return {unit | mantissa, exponent - bias};
    const int shift = std::countl_zero(mantissa) - std::countl_zero(unit);
    return {mantissa << shift, minimum - shift};
  }
  static Word ShiftSticky(Word value, unsigned distance) {
    if (!distance) return value;
    if (distance >= 64) return value != 0;
    return (value >> distance) | ((value << (64 - distance)) != 0);
  }
  static bool RoundUp(unsigned mode, bool negative, Word tail, Word retained) {
    if (!tail) return false;
    if (mode == 0) return tail > 4 || (tail == 4 && (retained & 1));
    if (mode == 4) return tail >= 4;
    return (mode == 1 && !negative) || (mode == 2 && negative);
  }
  // The leading bit is at fraction+3. Keep guard, round and sticky until
  // after denormalization, so tiny results are rounded only once.
  template <class State>
  static Word Pack(State& s, Word polarity, int exponent, Word extended,
                   bool half_conversion = false, bool odd = false) {
    const bool alternative = half_conversion && (s.fpcr & (1u << 26));
    // Round-to-odd truncates first, including after gradual underflow.
    // Overflow saturates to the largest finite value, as for round-to-zero.
    if constexpr (std::is_same_v<State, BFloatDotState>) odd = s.standard;
    const unsigned mode = odd ? 3 : (s.fpcr >> 22) & 3;
    const bool away = (mode == 1 && !polarity) || (mode == 2 && polarity);
    if (exponent < minimum) {
      if (!half_conversion && (s.fpcr & (1u << flush))) {
        // AH tests tininess after rounding with an unbounded exponent.
        // Rounding a subnormal first would accept twice the correct gap.
        bool after_rounding = std::is_same_v<State, QuietBFloatState>;
        if constexpr (std::is_same_v<State, BFloatDotState>)
          after_rounding = !s.standard && (s.fpcr & 2u);
        if (after_rounding && exponent == minimum - 1 &&
            (extended >> 3) == 2 * unit - 1 &&
            RoundUp(mode, polarity, extended & 7, extended >> 3))
          return polarity | unit;
        s.fpsr |= 8;
        return polarity;
      }
      extended =
          ShiftSticky(extended, static_cast<unsigned>(minimum - exponent));
      if ((extended & 7) || (s.fpcr & (8u << 8))) Raise(s, 8);
      exponent = minimum;
    }
    const Word tail = extended & 7;
    Word rounded = extended >> 3;
    if (odd && tail) rounded |= 1;
    if (RoundUp(mode, polarity, tail, rounded)) ++rounded;
    if (rounded == 2 * unit) {
      rounded = unit;
      ++exponent;
    }
    if (exponent > bias + int(alternative)) {
      if (alternative) {
        Raise(s, 1);
        return polarity | magnitude;
      }
      Raise(s, 4);
      Raise(s, 16);
      // Standard BF16 dot products overflow to infinity even in odd mode.
      if constexpr (std::is_same_v<State, BFloatDotState>)
        if (s.standard) return polarity | infinity;
      return polarity | ((mode == 0 || away) ? infinity : infinity - 1);
    }
    if (tail) Raise(s, 16);
    return polarity | ((Word(exponent - minimum) << fraction) + rounded);
  }
  template <unsigned Range, class State>
  static Word RoundIntegral(State& s, Word value, unsigned mode, bool exact) {
    static_assert(Range == 0 || ((Range == 32 || Range == 64) && Bits >= 32));
    value = Unpack(s, value);
    if (!Range && Nan(value)) return PropagateNan(s, value, value);
    const Word rounded = IntegralBits(value, mode);
    if constexpr (Range) {
      // Test after rounding, before reporting inexact. NaNs and infinities
      // also sort above the signed limit in sign-magnitude encoding.
      constexpr Word limit = Word(bias + Range - 1) << fraction;
      if ((rounded & magnitude) >= limit && rounded != (sign | limit)) {
        Raise(s, 1);
        return sign | limit;
      }
    }
    if (exact && rounded != value) Raise(s, 16);
    return rounded;
  }
  static Word IntegralBits(Word value, unsigned mode) {
    const int exponent = int((value & infinity) >> fraction) - bias;
    if (!(value & magnitude) || exponent >= int(fraction)) return value;
    const Word polarity = value & sign;
    const Word one = Word(bias) << fraction;
    const Word step = exponent < 0 ? one : Word{1} << (fraction - exponent);
    const Word base = exponent < 0 ? polarity : value & ~(step - 1);
    const Word tail = value - base;
    if (!tail) return value;
    const Word halfway = exponent < 0 ? one - unit : step / 2;
    const bool odd = exponent >= 0 && (base & step);
    const bool increment =
        (mode == 0 && (tail > halfway || (tail == halfway && odd))) ||
        (mode == 4 && tail >= halfway) || (mode == 1 && !polarity) ||
        (mode == 2 && polarity);
    return increment ? base + step : base;
  }

  template <unsigned Width, bool Unsigned, class State>
  static Word FromInteger(State& s, Word value, unsigned scale) {
    static_assert(Width == 16 || Width == 32 || Width == 64);
    constexpr Word mask = ~Word{0} >> (64 - Width);
    value &= mask;
    if (!value) return 0;
    const bool negative = !Unsigned && (value >> (Width - 1));
    if (negative) value = (-value) & mask;
    const int leading = 63 - std::countl_zero(value);
    const int offset = leading - int(fraction + 3);
    const Word extended =
        offset > 0 ? ShiftSticky(value, offset) : value << -offset;
    return Pack(s, negative ? sign : 0, leading - int(scale), extended);
  }

  template <unsigned Width, bool Unsigned, class State>
  static Word ToInteger(State& s, Word value, unsigned scale, unsigned mode) {
    static_assert(Width == 16 || Width == 32 || Width == 64);
    constexpr Word mask = ~Word{0} >> (64 - Width);
    constexpr Word minimum_bits = Unsigned ? 0 : Word{1} << (Width - 1);
    constexpr Word maximum_bits = mask ^ minimum_bits;
    value = Unpack(s, value);
    if (!(value & magnitude)) return 0;
    const bool negative = value & sign;
    const Word limit = negative ? minimum_bits : maximum_bits;
    // Saturation reports invalid instead of inexact. A negative unsigned
    // input can still round to zero, so check the range after rounding.
    if ((value & infinity) == infinity) {
      Raise(s, 1);
      return Nan(value) ? 0 : limit;
    }
    const auto x = Normalize(value);
    const int exponent = x.exponent + int(scale);
    if (exponent >= int(Width)) {
      Raise(s, 1);
      return limit;
    }
    const int shift = exponent - int(fraction);
    Word rounded;
    Word tail = 0;
    if (shift >= 0)
      rounded = x.significand << shift;
    else {
      const Word extended = ShiftSticky(x.significand << 3, -shift);
      rounded = extended >> 3;
      tail = extended & 7;
      if (RoundUp(mode, negative, tail, rounded)) ++rounded;
    }
    if (rounded > limit) {
      Raise(s, 1);
      return limit;
    }
    if (tail) Raise(s, 16);
    return negative ? (-rounded & mask) : rounded;
  }

  template <unsigned From, class State>
  static Word Convert(State& s, Word value, bool odd) {
    using Source = ScalarFloat<From>;
    static_assert(From != Bits);
    // Half conversions ignore FZ16. AHP makes exponent 31 finite.
    if constexpr (From == 16)
      value &= Source::sign | Source::magnitude;
    else
      value = Source::Unpack(s, value);
    const Word polarity = (value & Source::sign) ? sign : 0;
    if (!(value & Source::magnitude)) return polarity;
    const bool alternative = s.fpcr & (1u << 26);
    if ((value & Source::infinity) == Source::infinity &&
        !(From == 16 && alternative)) {
      if (Bits == 16 && !BFloat && alternative) {
        Raise(s, 1);
        return polarity | (Source::Nan(value) ? 0 : magnitude);
      }
      if (!Source::Nan(value)) return polarity | infinity;
      if (Source::Signaling(value)) Raise(s, 1);
      if (s.fpcr & (1u << 25)) return infinity | quiet;
      Word payload = value & (Source::unit - 1);
      if constexpr (Bits > From)
        payload <<= fraction - Source::fraction;
      else
        payload >>= Source::fraction - fraction;
      return polarity | infinity | quiet | payload;
    }
    const auto x = Source::Normalize(value);
    Word extended = x.significand;
    if constexpr (Bits > From)
      extended <<= fraction + 3 - Source::fraction;
    else
      extended = ShiftSticky(extended, Source::fraction - fraction - 3);
    return Pack(s, polarity, x.exponent, extended, Bits == 16 && !BFloat, odd);
  }
  template <class State>
  static Word Invalid(State& s) {
    Raise(s, 1);
    return infinity | quiet;
  }
  template <class State>
  static Word Add(State& s, Word a, Word b, bool subtract) {
    a = Unpack(s, a);
    b = Unpack(s, b);
    if (Nan(a) || Nan(b)) return PropagateNan(s, a, b);
    if (subtract) b ^= sign;
    if ((a & magnitude) < (b & magnitude)) std::swap(a, b);
    const bool opposite = ((a ^ b) & sign) != 0;
    if ((a & magnitude) == infinity)
      return opposite && (b & magnitude) == infinity ? Invalid(s) : a;
    if (opposite && (a & magnitude) == (b & magnitude))
      return ((s.fpcr >> 22) & 3) == 2 ? sign : 0;
    if (!(b & magnitude)) return a;
    return AddFinite(s, Normalize(a), Normalize(b), a & sign, opposite);
  }

  // Magnitudes are ordered and exact cancellation was handled by the caller.
  template <class State>
  static Word AddFinite(State& s, Finite x, Finite y, Word polarity, bool opposite) {
    const Word smaller =
        ShiftSticky(y.significand << 3, x.exponent - y.exponent);
    Word result = x.significand << 3;
    if (opposite)
      result -= smaller;
    else
      result += smaller;
    const int shift = std::countl_zero(result) - std::countl_zero(unit << 3);
    result = shift < 0 ? ShiftSticky(result, 1) : result << shift;
    return Pack(s, polarity, x.exponent - shift, result);
  }

  // A double precision product can have 106 significant bits. Preserve
  // both limbs until after cancellation in a fused operation.
  struct Wide {
    Word high, low;
    Wide Left(unsigned count) const {
      if (!count) return *this;
      if (count >= 64) return {low << (count - 64), 0};
      return {(high << count) | (low >> (64 - count)), low << count};
    }
    Wide RightSticky(unsigned count) const {
      if (!count) return *this;
      if (count >= 64)
        return {0, ShiftSticky(high, count - 64) | Word(low != 0)};
      return {high >> count, (high << (64 - count)) | ShiftSticky(low, count)};
    }
    // Align the leading bit to bit 126, leaving one carry bit.
    int NormalizeWide() {
      const int shift =
          high ? std::countl_zero(high) - 1 : 63 + std::countl_zero(low);
      *this = shift < 0 ? RightSticky(1) : Left(shift);
      return shift;
    }
  };
  static Wide ExactProduct(Word a, Word b) {
    if constexpr (Bits < 64) return {0, a * b};
    const Word mask = 0xffffffffu;
    const Word lo = (a & mask) * (b & mask);
    const Word middle =
        (a >> 32) * (b & mask) + (b >> 32) * (a & mask) + (lo >> 32);
    const Word hi = (a >> 32) * (b >> 32) + (middle >> 32);
    return {hi, (middle << 32) | (lo & mask)};
  }
  static Word Product(Word a, Word b) {
    return ExactProduct(a, b).RightSticky(fraction - 3).low;
  }
  template <class State>
  static Word Fused(State& s, Word a, Word b, Word c) {
    c = Unpack(s, c);
    a = Unpack(s, a);
    b = Unpack(s, b);
    const bool infinite =
        (a & magnitude) == infinity || (b & magnitude) == infinity;
    const bool zero = !(a & magnitude) || !(b & magnitude);
    if (infinite && zero && !Signaling(c)) return Invalid(s);
    if (Nan(c) || Nan(a) || Nan(b)) {
      // The addend precedes both factors in NaN selection.
      const Word selected = Signaling(c)   ? c
                            : Signaling(a) ? a
                            : Signaling(b) ? b
                            : Nan(c)       ? c
                            : Nan(a)       ? a
                                           : b;
      return PropagateNan(s, selected, selected);
    }
    Word polarity = (a ^ b) & sign;
    const bool opposite = (c & sign) != polarity;
    if (infinite)
      return opposite && (c & magnitude) == infinity ? Invalid(s)
                                                     : polarity | infinity;
    if ((c & magnitude) == infinity) return c;
    const Word cancellation = ((s.fpcr >> 22) & 3) == 2 ? sign : 0;
    if (zero) return !(c & magnitude) && opposite ? cancellation : c;
    if (!(c & magnitude)) return Multiply(s, a, b);
    return FusedFinite(s, a, b, c, 0);
  }

  // All three inputs have been unpacked and are finite and nonzero.
  // Fold power-of-two scaling into the exponent before the sole rounding.
  template <class State>
  static Word FusedFinite(State& s, Word a, Word b, Word c, int scale) {
    const auto x = Normalize(a), y = Normalize(b);
    Wide product = ExactProduct(x.significand, y.significand);
    const int exponent = x.exponent + y.exponent + (126 - 2 * int(fraction)) -
                         product.NormalizeWide();
    return AccumulateFinite(s, product, exponent, (a ^ b) & sign, c, scale);
  }

  // Add a nonzero finite accumulator to an exact product or sum of
  // products normalized at bit 126. Only the final pack rounds.
  template <class State>
  static Word AccumulateFinite(State& s, Wide lhs, int exponent, Word polarity,
                               Word c, int scale) {
    const bool opposite = (c & sign) != polarity;
    const auto z = Normalize(c);
    Wide rhs{z.significand << (62 - fraction), 0};
    int other = z.exponent;
    if (exponent < other || (exponent == other && lhs.high < rhs.high)) {
      std::swap(lhs, rhs);
      std::swap(exponent, other);
      polarity = c & sign;
    }
    rhs = rhs.RightSticky(exponent - other);
    if (opposite) {
      lhs.high -= rhs.high + (lhs.low < rhs.low);
      lhs.low -= rhs.low;
      if (!(lhs.high | lhs.low)) return ((s.fpcr >> 22) & 3) == 2 ? sign : 0;
    } else {
      lhs.low += rhs.low;
      lhs.high += rhs.high + (lhs.low < rhs.low);
    }
    exponent -= lhs.NormalizeWide();
    return Pack(s, polarity, exponent + scale,
                ShiftSticky(lhs.high, 62 - fraction - 3) | Word(lhs.low != 0));
  }
  template <bool Root, class State>
  static Word ReciprocalEstimate(State& s, Word value) {
    value = Unpack(s, value);
    if (Nan(value)) return PropagateNan(s, value, value);
    const Word polarity = value & sign;
    if (!(value & magnitude)) {
      Raise(s, 2);
      return polarity | infinity;
    }
    if (Root && polarity) return Invalid(s);
    if ((value & magnitude) == infinity) return polarity;
    const auto x = Normalize(value);
    const unsigned shift = Root && !(x.exponent & 1) ? 7 : 8;
    const auto index =
        static_cast<unsigned>(x.significand >> (fraction - shift));
    const Word estimate = Estimate<Root>(index);
    const int exponent = -(Root ? (x.exponent >> 1) : x.exponent) - 1;
    return Pack(s, polarity, exponent, estimate << (fraction + 3 - 8));
  }
  template <bool SquareRoot, class State>
  static Word ReciprocalStep(State& s, Word a, Word b) {
    a = Unpack(s, a ^ sign);
    b = Unpack(s, b);
    if (Nan(a) || Nan(b)) return PropagateNan(s, a, b);
    constexpr Word two = sign >> 1;
    constexpr Word three = two | (unit >> 1);
    // A zero factor returns the constant, even if the other is infinite.
    if (!(a & magnitude) || !(b & magnitude))
      return SquareRoot ? three - unit : two;
    if ((a & magnitude) == infinity || (b & magnitude) == infinity)
      return ((a ^ b) & sign) | infinity;
    return FusedFinite(s, a, b, SquareRoot ? three : two, SquareRoot ? -1 : 0);
  }
  template <class State>
  static Word Multiply(State& s, Word a, Word b, bool extended = false) {
    a = Unpack(s, a);
    b = Unpack(s, b);
    if (Nan(a) || Nan(b)) return PropagateNan(s, a, b);
    const Word polarity = (a ^ b) & sign;
    const bool zero = !(a & magnitude) || !(b & magnitude);
    if ((a & magnitude) == infinity || (b & magnitude) == infinity) {
      // FMULX substitutes signed 2.0 for zero times infinity. Test after
      // unpacking so a flushed subnormal is treated as signed zero too.
      if (zero && extended) return polarity | (sign >> 1);
      return zero ? Invalid(s) : polarity | infinity;
    }
    if (zero) return polarity;
    auto x = Normalize(a), y = Normalize(b);
    auto product = Product(x.significand, y.significand);
    const bool carry = product >= (unit << 4);
    return Pack(s, polarity, x.exponent + y.exponent + carry,
                ShiftSticky(product, carry));
  }
  template <class State>
  static Word SquareRoot(State& s, Word a) {
    a = Unpack(s, a);
    if (Nan(a)) return PropagateNan(s, a, a);
    if (!(a & magnitude) || a == infinity) return a;
    if (a & sign) return Invalid(s);
    const auto x = Normalize(a);
    const bool odd = x.exponent % 2 != 0;
    // Consume two bits per root digit. Make the exponent even before
    // extracting the leading digit, then retain the remainder as sticky.
    Word digits = x.significand << (62 - fraction + unsigned(odd));
    Word remainder = 0, root = 0;
    for (unsigned i = 0; i < fraction + 3; ++i) {
      remainder = (remainder << 2) | (digits >> 62);
      digits <<= 2;
      const Word trial = (root << 2) | 1;
      root <<= 1;
      if (remainder >= trial) {
        remainder -= trial;
        ++root;
      }
    }
    return Pack(s, 0, (x.exponent - int(odd)) / 2,
                (root << 1) | (remainder != 0));
  }
  template <class State>
  static Word Divide(State& s, Word a, Word b) {
    a = Unpack(s, a);
    b = Unpack(s, b);
    if (Nan(a) || Nan(b)) return PropagateNan(s, a, b);
    const Word polarity = (a ^ b) & sign;
    a &= magnitude;
    b &= magnitude;
    if ((!a && !b) || (a == infinity && b == infinity)) return Invalid(s);
    if (a == infinity) return polarity | infinity;
    if (!b) {
      Raise(s, 2);
      return polarity | infinity;
    }
    if (!a || b == infinity) return polarity;
    auto x = Normalize(a), y = Normalize(b);
    int exponent = x.exponent - y.exponent;
    Word remainder = x.significand;
    if (remainder < y.significand) {
      remainder <<= 1;
      --exponent;
    }
    Word quotient = 0;
    // Generate through the round bit. Any nonzero remainder is sticky.
    for (unsigned i = 0; i < fraction + 3; ++i) {
      quotient <<= 1;
      if (remainder >= y.significand) {
        remainder -= y.significand;
        ++quotient;
      }
      remainder <<= 1;
    }
    return Pack(s, polarity, exponent, (quotient << 1) | (remainder != 0));
  }
};

enum class FloatOrder { kLess, kEqual, kGreater, kUnordered };
template <unsigned Bits, class State>
FloatOrder CompareValues(State& s, std::uint64_t a, std::uint64_t b,
                         bool signal_all_nans) {
  using Format = detail::ScalarFloat<Bits>;
  a = Format::Unpack(s, a);
  b = Format::Unpack(s, b);
  const bool unordered = Format::Nan(a) || Format::Nan(b);
  if (unordered &&
      (signal_all_nans || Format::Signaling(a) || Format::Signaling(b)))
    Format::Raise(s, 1);
  if (unordered) return FloatOrder::kUnordered;
  if (Format::Equal(a, b)) return FloatOrder::kEqual;
  return Format::Less(a, b) ? FloatOrder::kLess : FloatOrder::kGreater;
}
}  // namespace detail


// Effective floating-point mode register (FPMR) fields. The target checks
// access once per instruction and supplies the signed narrowing scale.
struct Float8Mode {
  std::uint8_t source1, source2, destination;
  std::uint8_t downscale1, downscale2;
  std::int8_t scale;
  bool saturate;
  bool saturate_product = false;  // OSM is independent of conversion OSC.
};

namespace detail {
// Every finite FP8 value is an integer multiple of 2^-16. Its unsigned
// magnitude in those units fits in 32 bits, including the largest E5M2.
struct Float8Operand {
  unsigned format, magnitude;
  bool negative;

  Float8Operand(unsigned type, unsigned byte)
      : format(type), magnitude(byte & 127), negative(byte & 128) {}
  bool Nan() const { return format > 1 || magnitude > (format ? 126u : 124u); }
  bool Infinity() const { return !format && magnitude == 124; }
  unsigned Units() const {
    const unsigned fraction = format ? 3 : 2;
    const unsigned exp = magnitude >> fraction;
    const unsigned unit = 1u << fraction;
    const unsigned significand = (magnitude & (unit - 1)) | (exp ? unit : 0);
    return significand << ((exp ? exp - 1 : 0) + (format ? 7 : 0));
  }
};
}  // namespace detail

// FP8 multiply-add, dot and matrix instructions share one rounding point.
// Accumulate up to eight exact products in signed 2^-32 units. Two unsigned
// limbs cover the 67 magnitude bits without a compiler-specific integer.
template <unsigned Bits, unsigned Count>
std::uint64_t Float8DotAdd(std::uint64_t fpcr, Float8Mode mode, std::uint64_t a,
                           std::uint64_t b, std::uint64_t sum) {
  static_assert(Bits == 16 || Bits == 32);
  static_assert(Count == 1 || Count == 2 || Count == 4 || Count == 8);
  using Format = detail::ScalarFloat<Bits>;
  const auto nan = Format::infinity | Format::quiet | (fpcr & 2 ? Format::sign : 0);
  if (Format::Nan(sum)) return nan;
  const auto magnitude = sum & Format::magnitude;
  bool infinite = magnitude == Format::infinity;
  bool negative = sum & Format::sign;
  bool negative_zero = !magnitude && negative;
  typename Format::Wide total{};
  for (unsigned i = 0; i < Count; ++i, a >>= 8, b >>= 8) {
    const detail::Float8Operand x(mode.source1, unsigned(a)), y(mode.source2, unsigned(b));
    if (x.Nan() || y.Nan()) return nan;
    const bool sign = x.negative != y.negative;
    const bool zero = !x.magnitude || !y.magnitude;
    negative_zero &= zero && sign;
    if (x.Infinity() || y.Infinity()) {
      if (zero || (infinite && sign != negative)) return nan;
      infinite = true;
      negative = sign;
    } else if (!zero) {
      const auto product = std::uint64_t(x.Units()) * y.Units();
      if (sign) {
        total.high -= total.low < product;
        total.low -= product;
      } else {
        total.low += product;
        total.high += total.low < product;
      }
    }
  }
  if (infinite) return Format::infinity | (negative ? Format::sign : 0);
  if (!(total.high | total.low)) return magnitude || negative_zero ? sum : 0;
  const bool subtract = total.high >> 63;
  if (subtract) {
    total.low = 0 - total.low;
    total.high = ~total.high + (total.low == 0);
  }
  const auto polarity = subtract ? Format::sign : 0;
  const int scale = Bits == 16 ? mode.downscale1 & 15 : mode.downscale1;
  const int exponent = 126 - 32 - scale - total.NormalizeWide();
  // Exceptions are suppressed, including traps. Pack using nearest-even
  // and gradual underflow regardless of the caller's floating controls.
  struct Quiet {
    unsigned fpcr = 0, fpsr = 0;
    void fp_trap(unsigned) { std::terminate(); }
  } state;
  auto result = magnitude
      ? Format::AccumulateFinite(state, total, exponent, polarity, sum, 0)
      : Format::Pack(state, polarity, exponent,
                     Format::ShiftSticky(total.high, 59 - Format::fraction) |
                         std::uint64_t(total.low != 0));
  if (mode.saturate_product && (state.fpsr & 4)) --result;
  return result;
}

template <bool BFloat, class State>
std::uint64_t WidenFloat8(State& s, unsigned input, Float8Mode mode, bool second) {
  using Out = detail::ScalarFloat<16, BFloat>;
  const unsigned format = second ? mode.source2 : mode.source1;
  const detail::Float8Operand operand(format, input);
  const auto sign = operand.negative ? Out::sign : 0;
  if (operand.Nan()) {
    if (format || operand.magnitude == 125) Out::Raise(s, 1);
    return Out::infinity | Out::quiet | ((s.fpcr & 2) ? Out::sign : 0);
  }
  if (!operand.magnitude) return sign;
  if (operand.Infinity()) return sign | Out::infinity;
  const unsigned units = operand.Units();
  const unsigned top = std::bit_width(units) - 1;
  const unsigned scale = (second ? mode.downscale2 : mode.downscale1) & (BFloat ? 63 : 15);
  const int exponent = int(top) - 16 - int(scale);
  // Force nearest-even with gradual underflow, preserving traps and flags.
  struct Conversion {
    unsigned fpcr;
    decltype(s.fpsr)& fpsr;
    State& target;
    void fp_trap(unsigned bit) { target.fp_trap(bit); }
  } control{unsigned(s.fpcr) & ~((3u << 22) | (1u << Out::flush)), s.fpsr, s};
  return Out::Pack(control, sign, exponent,
                   (std::uint64_t(units) << (Out::fraction + 3)) >> top);
}

template <unsigned Bits, class State>
unsigned NarrowFloat8(State& s, std::uint64_t input, Float8Mode mode) {
  static_assert(Bits == 16 || Bits == 32);
  using In = detail::ScalarFloat<Bits>;
  if (mode.destination > 1) {
    In::Raise(s, 1);
    return 255;
  }
  const bool finite_only = mode.destination == 1;
  const unsigned sign = input & In::sign ? 128 : 0;
  const unsigned limit = finite_only ? 127 : 124;
  const unsigned overflow = sign | (limit - unsigned(mode.saturate));
  if (In::Nan(input)) {
    if (In::Signaling(input)) In::Raise(s, 1);
    return (finite_only ? 127 : 126) | ((s.fpcr & 2) ? 128 : 0);
  }
  if ((input & In::magnitude) == In::infinity) return overflow;
  if (!(input & In::magnitude)) return sign;
  const auto x = In::Normalize(input);
  const int scale = Bits == 16 ? ((int(mode.scale) & 31) ^ 16) - 16 : mode.scale;
  const int exponent = x.exponent + scale;
  const int minimum = finite_only ? -6 : -14;
  const unsigned fraction = finite_only ? 3 : 2;
  const unsigned unit = 1u << fraction;
  const auto full = In::ShiftSticky(x.significand, In::fraction - fraction - 3);
  auto rounded = [](std::uint64_t value) {
    return unsigned(value >> 3) + unsigned(In::RoundUp(0, false, value & 7, value >> 3));
  };
  const bool tiny = exponent < minimum;
  const auto value = tiny ? In::ShiftSticky(full, unsigned(minimum - exponent)) : full;
  // AH tests tininess with an unbounded exponent after rounding.
  const bool promoted = (s.fpcr & 2) && exponent == minimum - 1 && rounded(full) == 2 * unit;
  if (tiny && !promoted && ((value & 7) || (s.fpcr & (8u << 8)))) In::Raise(s, 8);
  const unsigned result = (tiny ? 0u : unsigned(exponent - minimum) * unit) + rounded(value);
  if (result >= limit) {
    In::Raise(s, 4);
    In::Raise(s, 16);
    return overflow;
  }
  if (value & 7) In::Raise(s, 16);
  return sign | result;
}

template <unsigned Bits, class State>
std::uint64_t FloatScale(State& s, std::uint64_t input, std::uint64_t amount) {
  using Format = detail::ScalarFloat<Bits>;
  const bool alternative = s.fpcr & 2;
  const bool denormal = (input & Format::magnitude) && !(input & Format::infinity);
  if (Bits != 16 && denormal && (s.fpcr & 1) &&
      (alternative || !(s.fpcr & (1u << 24))))
    return input & Format::sign;
  const auto value = Bits != 16 && alternative ? input : Format::Unpack(s, input);
  if (Format::Nan(value)) {
    const auto result = Format::PropagateNan(s, value, value);
    return alternative && (s.fpcr & (1u << 25)) ? result | Format::sign : result;
  }
  if (!(value & Format::magnitude) || (value & Format::magnitude) == Format::infinity)
    return value;
  const auto x = Format::Normalize(value);
  const auto scale = std::bit_cast<std::int64_t>((amount ^ Format::sign) - Format::sign);
  const int exp = int((value & Format::infinity) >> Format::fraction);
  const int precision = Format::fraction + 1;
  const int low = -precision - exp;
  const int high = int(Format::infinity >> Format::fraction) + precision - exp;
  const int shift = scale < low ? low : scale > high ? high : int(scale);
  const int exponent = x.exponent + shift;
  // Scaling by a power of two changes no significand bits before
  // subnormal rounding. AH with output flush additionally signals inexact.
  const auto result = Format::Pack(s, value & Format::sign, exponent, x.significand << 3);
  if (alternative && exponent < Format::minimum && (s.fpcr & (1u << Format::flush)))
    Format::Raise(s, 16);
  if (Bits != 16 && alternative && denormal) Format::Raise(s, 128);
  return result;
}

// The memory implementation invokes this pure transform inside the atomic
// transaction. An exclusive retry must never publish floating exceptions.
enum class FloatUpdate { Add, Max, Min, MaxNumber, MinNumber };

template <unsigned Bits, bool BFloat>
struct AtomicFloatUpdate {
  FloatUpdate action;
  std::uint64_t fpcr;

  std::uint64_t operator()(std::uint64_t old, std::uint64_t input) const {
    using Format = detail::ScalarFloat<Bits, BFloat>;
    // MemAtomicFP forces default NaNs, disables alternative handling and
    // treats input flush as flush-to-zero. Retain rounding and FZ16.
    struct Local {
      std::uint64_t fpcr;
      unsigned fpsr = 0;
      void fp_trap(unsigned) { std::terminate(); }
    } state{(fpcr & ((3u << 22) | (1u << 24) | (1u << 19))) |
            (1u << 25) | ((fpcr & 1u) << 24)};
    if (action == FloatUpdate::Add)
      return Format::Add(state, old, input, false);
    const bool minimum = action == FloatUpdate::Min || action == FloatUpdate::MinNumber;
    const bool number = action == FloatUpdate::MaxNumber || action == FloatUpdate::MinNumber;
    return Format::Extremum(state, old, input, minimum, number);
  }
};

template <unsigned Bits, class State>
void CompareFloat(State& s, std::uint64_t a, std::uint64_t b,
                  bool signal_all_nans) {
  using Order = detail::FloatOrder;
  const auto order = detail::CompareValues<Bits>(s, a, b, signal_all_nans);
  s.n = order == Order::kLess;
  s.z = order == Order::kEqual;
  s.c = order != Order::kLess;
  s.v = order == Order::kUnordered;
}

enum class FloatRelation { kEqual, kGreater, kGreaterEqual, kLess, kLessEqual };

// SIMD comparisons return a lane mask and never publish NZCV. Equality
// signals only signaling NaNs. All ordered comparisons signal any NaN.
template <unsigned Bits, FloatRelation Relation, bool Magnitude = false,
          class State>
std::uint64_t FloatMask(State& s, std::uint64_t a, std::uint64_t b) {
  if constexpr (Magnitude) {
    a &= detail::ScalarFloat<Bits>::magnitude;
    b &= detail::ScalarFloat<Bits>::magnitude;
  }
  using Order = detail::FloatOrder;
  using enum FloatRelation;
  const auto order = detail::CompareValues<Bits>(s, a, b, Relation != kEqual);
  const bool match = order == Order::kEqual
                         ? Relation == kEqual || Relation == kGreaterEqual ||
                               Relation == kLessEqual
                     : order == Order::kGreater
                         ? Relation == kGreater || Relation == kGreaterEqual
                         : order == Order::kLess &&
                               (Relation == kLess || Relation == kLessEqual);
  return match ? UINT64_MAX >> (64 - Bits) : 0;
}

template <unsigned Bits, class State>
std::uint64_t FloatAbsoluteMin(State& s, std::uint64_t a, std::uint64_t b) {
  return detail::ScalarFloat<Bits>::AbsoluteExtremum(s, a, b, true);
}

template <unsigned Bits, class State>
std::uint64_t FloatAbsoluteMax(State& s, std::uint64_t a, std::uint64_t b) {
  return detail::ScalarFloat<Bits>::AbsoluteExtremum(s, a, b, false);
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
template <unsigned Bits, class State>
std::uint64_t FloatAdd(State& s, std::uint64_t a, std::uint64_t b) {
  return detail::ScalarFloat<Bits>::Add(s, a, b, false);
}
template <unsigned Bits, class State>
std::uint64_t FloatSubtract(State& s, std::uint64_t a, std::uint64_t b) {
  return detail::ScalarFloat<Bits>::Add(s, a, b, true);
}
template <unsigned Bits, unsigned From, bool Unsigned, class State>
std::uint64_t IntegerToFloat(State& s, std::uint64_t value, unsigned scale) {
  return detail::ScalarFloat<Bits>::template FromInteger<From, Unsigned>(
      s, value, scale);
}
template <unsigned Bits, unsigned From, bool Unsigned, class State>
std::uint64_t FloatToInteger(State& s, std::uint64_t value, unsigned scale,
                             unsigned mode) {
  return detail::ScalarFloat<From>::template ToInteger<Bits, Unsigned>(
      s, value, scale, mode);
}
// Truncate a binary64 value toward zero and retain its low 32 bits.
// Unlike saturating conversions, invalid range and a nonzero result can
// coincide. A trap must leave both the destination and NZCV untouched.
template <class State>
std::uint32_t FloatToInt32Modulo(State& s, std::uint64_t raw) {
  using Float = detail::ScalarFloat<64>;
  const auto value = Float::Unpack(s, raw);
  std::uint64_t integer = 0;
  unsigned exception = 0;
  if ((value & Float::infinity) == Float::infinity) {
    exception = 1;
  } else if (value & Float::magnitude) {
    const auto x = Float::Normalize(value);
    const int shift = x.exponent - int(Float::fraction);
    if (shift >= 0) {
      // Beyond this point the integer is a multiple of 2^32.
      if (shift < 32) integer = x.significand << shift;
      exception = 1;
    } else {
      const auto extended = Float::ShiftSticky(x.significand << 1, -shift);
      integer = extended >> 1;
      const auto limit = value & Float::sign ? 0x80000000u : 0x7fffffffu;
      if (integer > limit)
        exception = 1;
      else if (extended & 1)
        exception = 16;
    }
  }
  if (exception) Float::Raise(s, exception);
  s.n = s.c = s.v = false;
  s.z = !exception && (!raw || (value & Float::magnitude));
  return static_cast<std::uint32_t>(value & Float::sign ? -integer : integer);
}

template <unsigned Bits, unsigned Range, class State>
std::uint64_t FloatRound(State& s, std::uint64_t value, unsigned mode,
                         bool exact) {
  return detail::ScalarFloat<Bits>::template RoundIntegral<Range>(s, value,
                                                                  mode, exact);
}
namespace detail {
// BF16 alternative handling has no sticky flags or trap delivery.
struct QuietBFloatState {
  unsigned fpcr = 1u << 24;
  unsigned fpsr = 0;
  void fp_trap(unsigned) { std::terminate(); }
};
inline std::uint32_t FlushSingle(std::uint32_t value) {
  return value & 0x7f800000u ? value : value & 0x80000000u;
}
// Two eight-bit significands multiply exactly in a 24-bit significand.
// Keep the exponent unbounded until the two products have been summed.
inline ScalarFloat<32>::Finite BFloatProductExact(std::uint32_t a, std::uint32_t b) {
  using Float = ScalarFloat<32>;
  const auto x = Float::Normalize(a), y = Float::Normalize(b);
  const auto product = x.significand * y.significand;
  const int shift = int(std::bit_width(product)) - 1 - int(Float::fraction);
  return {product >> shift, x.exponent + y.exponent + shift - int(Float::fraction)};
}

inline std::uint32_t ExtendedDot(BFloatDotState& state, std::uint32_t a,
                                 std::uint32_t b, std::uint32_t c, std::uint32_t d) {
  using Float = ScalarFloat<32>;
  a = Float::Unpack(state, a);
  b = Float::Unpack(state, b);
  c = Float::Unpack(state, c);
  d = Float::Unpack(state, d);
  const auto special = [](auto value) { return (value & Float::magnitude) >= Float::infinity; };
  if (special(a) || special(b) || special(c) || special(d)) {
    // A finite product must not overflow to a spurious opposite infinity.
    const auto product = [&](auto x, auto y) {
      return special(x) || special(y) ? Float::Multiply(state, x, y) : 0;
    };
    return Float::Add(state, product(a, b), product(c, d), false);
  }
  const bool first_zero = !(a & Float::magnitude) || !(b & Float::magnitude);
  const bool second_zero = !(c & Float::magnitude) || !(d & Float::magnitude);
  if (first_zero && second_zero)
    return Float::Add(state, (a ^ b) & Float::sign, (c ^ d) & Float::sign, false);
  if (first_zero) return Float::Multiply(state, c, d);
  if (second_zero) return Float::Multiply(state, a, b);
  auto x = BFloatProductExact(a, b), y = BFloatProductExact(c, d);
  auto polarity = (a ^ b) & Float::sign;
  const bool opposite = polarity != ((c ^ d) & Float::sign);
  if (opposite && x.exponent == y.exponent && x.significand == y.significand)
    return ((state.fpcr >> 22) & 3) == 2 ? Float::sign : 0;
  if (x.exponent < y.exponent ||
      (x.exponent == y.exponent && x.significand < y.significand)) {
    std::swap(x, y);
    polarity = (c ^ d) & Float::sign;
  }
  return Float::AddFinite(state, x, y, polarity, opposite);
}
}  // namespace detail

inline std::uint32_t BFloatDotAdd(unsigned fpcr, std::uint32_t left,
                                  std::uint32_t right, std::uint32_t sum) {
  using Float = detail::ScalarFloat<32>;
  const bool standard = !(fpcr & (1u << 13));
  // Standard dots flush and round each operation to odd. Extended dots
  // round the fused pair once, then perform a separate FP32 accumulation.
  const auto control = standard ? 1u << 24 : fpcr & ((7u << 22) | 3u);
  detail::BFloatDotState local{control | (1u << 25), standard};
  const auto a = left << 16, b = right << 16;
  const auto c = left & 0xffff0000u, d = right & 0xffff0000u;
  const auto pair = standard
      ? Float::Add(local, Float::Multiply(local, a, b), Float::Multiply(local, c, d), false)
      : detail::ExtendedDot(local, a, b, c, d);
  const auto result = Float::Add(local, sum, pair, false);
  if (Float::Nan(result)) return fpcr & 2u ? 0xffc00000u : 0x7fc00000u;
  return control & (1u << 24) ? detail::FlushSingle(result) : result;
}

template <class State>
std::uint64_t BFloatMultiplyAdd(State& s, std::uint16_t left, std::uint16_t right,
                                std::uint32_t addend) {
  using Float = detail::ScalarFloat<32>;
  auto a = std::uint32_t{left} << 16;
  auto b = std::uint32_t{right} << 16;
  const bool alternate = s.fpcr & 2u;
  if (alternate || ((s.fpcr & 1u) && !(s.fpcr & (1u << 24)))) {
    a = detail::FlushSingle(a);
    b = detail::FlushSingle(b);
    addend = detail::FlushSingle(addend);
  }
  if (!alternate) return Float::Fused(s, a, b, addend);

  // AH prioritizes the two factors over the accumulator even for mixed
  // quiet/signaling NaNs. Invalid arithmetic uses the negative default NaN.
  if (Float::Nan(a) || Float::Nan(b) || Float::Nan(addend)) {
    if (s.fpcr & (1u << 25)) return 0xffc00000u;
    return (Float::Nan(a) ? a : Float::Nan(b) ? b : addend) | Float::quiet;
  }
  detail::QuietBFloatState local;
  const auto result = Float::Fused(local, a, b, addend);
  return Float::Nan(result) ? 0xffc00000u : result;
}

template <class State>
std::uint64_t FloatToBFloat(State& s, std::uint32_t value) {
  using Format = detail::ScalarFloat<16, true>;
  if (s.fpcr & 2u) {
    // Alternative handling forces nearest-even and flush, suppresses
    // exceptions and uses a negative default NaN.
    detail::QuietBFloatState local;
    if ((s.fpcr & (1u << 25)) && detail::ScalarFloat<32>::Nan(value))
      return 0xffc0;
    return Format::Convert<32>(local, value, false);
  }
  // Input-only flush does not signal IDC. FZ takes precedence.
  if ((s.fpcr & 1u) && !(s.fpcr & (1u << 24)) && !(value & 0x7f800000u))
    return value >> 16 & 0x8000u;
  return Format::Convert<32>(s, value, false);
}

template <class State>
void WriteBFloat(State& s, unsigned dst, std::uint32_t value) {
  CommitScalarConversion<16>(s, dst, FloatToBFloat(s, value));
}

template <unsigned Bits, unsigned From, bool Odd = false, class State>
std::uint64_t FloatConvert(State& s, std::uint64_t value) {
  static_assert(!Odd || (Bits == 32 && From == 64));
  return detail::ScalarFloat<Bits>::template Convert<From>(s, value, Odd);
}
template <unsigned Bits, class State>
std::uint64_t FloatSquareRoot(State& s, std::uint64_t a) {
  return detail::ScalarFloat<Bits>::SquareRoot(s, a);
}
template <unsigned Bits, bool NegateLeft, bool NegateAddend, class State>
std::uint64_t FloatFusedMultiplyAdd(State& s, std::uint64_t a, std::uint64_t b,
                                    std::uint64_t c) {
  using Float = detail::ScalarFloat<Bits>;
  return Float::Fused(s, a ^ (NegateLeft ? Float::sign : 0), b,
                      c ^ (NegateAddend ? Float::sign : 0));
}
// Widen the factors exactly, retaining signaling NaNs for the fused
// operation. An ordinary FCVT would quiet them before addend selection.
template <class State>
std::uint64_t WidenHalfOperand(State& s, std::uint64_t raw) {
  using Half = detail::ScalarFloat<16>;
  using Single = detail::ScalarFloat<32>;
  const auto value = Half::Unpack(s, raw);
  const auto sign = (value & Half::sign) ? Single::sign : 0;
  if (!(value & Half::magnitude)) return sign;
  constexpr auto shift = Single::fraction - Half::fraction;
  if ((value & Half::infinity) == Half::infinity)
    return sign | Single::infinity | ((value & (Half::unit - 1)) << shift);
  const auto x = Half::Normalize(value);
  return sign |
         (std::uint64_t(x.exponent + Single::bias) << Single::fraction) |
         ((x.significand - Half::unit) << shift);
}

template <class State>
std::uint32_t HalfDot(State& s, std::uint32_t left, std::uint32_t right) {
  using Single = detail::ScalarFloat<32>;
  const auto a = WidenHalfOperand(s, left), b = WidenHalfOperand(s, left >> 16);
  const auto c = WidenHalfOperand(s, right), d = WidenHalfOperand(s, right >> 16);
  // Select across all four operands before invalid products such as 0 * inf.
  // A finite binary16 product has at most 22 significant bits and lies
  // within the normal binary32 range. Round the sum once before accumulation.
  if (Single::Nan(a) || Single::Nan(b) || Single::Nan(c) || Single::Nan(d)) {
    for (auto v : {a, b, c, d})
      if (Single::Signaling(v)) return Single::PropagateNan(s, v, v);
    return Single::Nan(a) || Single::Nan(b) ? Single::PropagateNan(s, a, b)
                                             : Single::PropagateNan(s, c, d);
  }
  const auto first = Single::Multiply(s, a, c);
  const auto second = Single::Multiply(s, b, d);
  return Single::Add(s, first, second, false);
}

template <class State>
std::uint32_t HalfDotAdd(State& s, std::uint32_t left, std::uint32_t right,
                         std::uint32_t sum) {
  return detail::ScalarFloat<32>::Add(s, sum, HalfDot(s, left, right), false);
}

// Each partial product is rounded before combining the two terms.
// The original accumulator is added last, including in the widening form.
template <unsigned Element, class State>
std::uint64_t HalfMatrixElement(State& s, std::uint64_t a, std::uint64_t b,
                                std::uint64_t c, std::uint64_t d, std::uint64_t sum) {
  static_assert(Element == 16 || Element == 32);
  using Float = detail::ScalarFloat<Element>;
  const auto product = [&](auto x, auto y) {
    if constexpr (Element == 32)
      return HalfDot(s, x, y);
    else
      return Float::Multiply(s, x, y);
  };
  const auto first = product(a, c);
  const auto second = product(b, d);
  return Float::Add(s, sum, Float::Add(s, first, second, false), false);
}

template <bool Subtract, class State>
std::uint64_t FloatWidenMultiplyAdd(State& s, std::uint64_t a, std::uint64_t b,
                                    std::uint64_t c) {
  return FloatFusedMultiplyAdd<32, Subtract, false>(
      s, WidenHalfOperand(s, a), WidenHalfOperand(s, b), c);
}

template <unsigned Bits, class State>
std::uint64_t FloatMultiply(State& s, std::uint64_t a, std::uint64_t b) {
  return detail::ScalarFloat<Bits>::Multiply(s, a, b);
}
template <bool Root>
std::uint32_t UnsignedEstimate(std::uint32_t value) {
  const unsigned index = value >> 23;
  if (index < (Root ? 128u : 256u)) return UINT32_MAX;
  return detail::Estimate<Root>(index) << 23;
}
template <unsigned Bits, bool Root, class State>
std::uint64_t FloatEstimate(State& s, std::uint64_t value) {
  return detail::ScalarFloat<Bits>::template ReciprocalEstimate<Root>(s, value);
}
template <unsigned Bits, class State>
std::uint64_t FloatReciprocalExponent(State& s, std::uint64_t value) {
  using Format = detail::ScalarFloat<Bits>;
  value = Format::Unpack(s, value);
  if (Format::Nan(value)) return Format::PropagateNan(s, value, value);
  const auto exponent = value & Format::infinity;
  return (value & Format::sign) |
         (Format::infinity - (exponent ? exponent : Format::unit));
}
template <unsigned Bits, class State>
std::uint64_t FloatReciprocalStep(State& s, std::uint64_t a, std::uint64_t b) {
  return detail::ScalarFloat<Bits>::template ReciprocalStep<false>(s, a, b);
}
template <unsigned Bits, class State>
std::uint64_t FloatReciprocalSquareRootStep(State& s, std::uint64_t a,
                                            std::uint64_t b) {
  return detail::ScalarFloat<Bits>::template ReciprocalStep<true>(s, a, b);
}
template <unsigned Bits, class State>
std::uint64_t FloatMultiplyExtended(State& s, std::uint64_t a,
                                    std::uint64_t b) {
  return detail::ScalarFloat<Bits>::Multiply(s, a, b, true);
}
template <unsigned Bits, class State>
std::uint64_t FloatAbsoluteDifference(State& s, std::uint64_t a,
                                      std::uint64_t b) {
  return FloatSubtract<Bits>(s, a, b) & detail::ScalarFloat<Bits>::magnitude;
}
template <unsigned Bits, class State>
std::uint64_t FloatNegatedMultiply(State& s, std::uint64_t a, std::uint64_t b) {
  return detail::ScalarFloat<Bits>::Multiply(s, a, b) ^
         detail::ScalarFloat<Bits>::sign;
}
template <unsigned Bits, class State>
std::uint64_t FloatDivide(State& s, std::uint64_t a, std::uint64_t b) {
  return detail::ScalarFloat<Bits>::Divide(s, a, b);
}
}  // namespace abcd::arm64
