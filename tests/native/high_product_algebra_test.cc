// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <source_location>

#include "abcd/ir/high_product.h"

namespace {
using Expression = abcd::ir::HighProductExpression;
using Word = std::uint64_t;
constexpr auto a = Expression::Input(255);
constexpr auto b = Expression::Input(0);
constexpr auto zero = Expression::Zero();
constexpr auto high = a.High(b, false);
constexpr auto corrected = a.High(b, true);
constexpr auto left = a.SignBit().Multiply(b);
constexpr auto right = b.SignMask().And(a);

void Check(bool value, std::source_location where = std::source_location::current()) {
  if (!value) {
    std::cerr << where.file_name() << ':' << where.line() << '\n';
    std::abort();
  }
}

static_assert(sizeof(Expression) <= 8);
static_assert(!Expression{}.Known() && !Expression::Input(256).Known());
static_assert(a != b && b != zero && zero.Known());
static_assert(high.Result() == Expression::Product{0, 255, false});
static_assert(corrected.Result() == Expression::Product{0, 255, true});
static_assert(high == b.High(a, false) && corrected == b.High(a, true));
static_assert(high.Subtract(left.Add(right)) == corrected);
static_assert(corrected.Add(right).Add(left) == high);
static_assert(zero.Subtract(left) == b.Multiply(a.SignMask()));
static_assert(zero.Subtract(a.SignMask()) == a.SignBit());
static_assert(a.SignBit().SignBit() == zero && a.SignBit().SignMask() == zero);
static_assert(a.SignMask().SignBit() == a.SignBit());
static_assert(a.SignMask().SignMask() == a.SignMask());
static_assert(left.Subtract(left) == zero && high.Add(zero) == high);
static_assert(a.High(zero, true) == zero && a.Multiply(zero) == zero);
static_assert(!zero.Result() && !a.Result() && !left.Result());
static_assert(!a.SignBit().And(b).Known());
static_assert(!a.Multiply(b).Known() && !left.High(b, true).Known());
static_assert(!high.Subtract(left).Result());
static_assert(!high.Subtract(left).Subtract(left).Result());
static_assert(!corrected.Subtract(right).Result());
static_assert(!high.Add(high).Result() && !zero.Subtract(high).Result());
static_assert(high.Subtract(corrected) == left.Add(right));
static_assert(!high.Add(Expression{}).Known() && !Expression{}.Subtract({}).Known());
static_assert(!high.Add(a.High(Expression::Input(1), true)).Known());
static_assert(!high.Subtract(a.SignBit().Multiply(a)).Known());

void CheckBounds(Expression term) {
  // Both +128 and -129 must lose the proof before any narrowing conversion.
  auto positive = zero;
  for (unsigned i = 0; i < 127; ++i) positive = positive.Add(term);
  Check(positive.Known());
  Check(!positive.Add(term).Known());
  auto negative = zero.Subtract(positive).Subtract(term);
  Check(negative.Known() && negative.Add(positive).Add(term) == zero);
  Check(!negative.Subtract(term).Known());
  Check(!zero.Subtract(negative).Known());
  auto doubled = term;
  for (unsigned i = 0; i < 8; ++i) doubled = doubled.Add(doubled);
  Check(!doubled.Known() && !high.Add(doubled).Result());
}

// Independent base-2^16 long multiplication of magnitudes. Negate the
// entire 128-bit product for a negative result, including the low carry.
Word ReferenceHigh(Word x, Word y, bool is_signed) {
  const bool negative_x = is_signed && (x >> 63);
  const bool negative_y = is_signed && (y >> 63);
  if (negative_x) x = Word{0} - x;
  if (negative_y) y = Word{0} - y;
  std::array<Word, 8> digits{};
  for (unsigned i = 0; i < 4; ++i)
    for (unsigned j = 0; j < 4; ++j)
      digits[i + j] += ((x >> (16 * i)) & 65535) * ((y >> (16 * j)) & 65535);
  Word upper = 0;
  bool carry = negative_x != negative_y;
  for (unsigned i = 0; i < digits.size(); ++i) {
    if (i + 1 < digits.size()) digits[i + 1] += digits[i] >> 16;
    Word digit = digits[i] & 65535;
    if (negative_x != negative_y) {
      digit = (65535 - digit) + carry;
      carry = digit > 65535;
      digit &= 65535;
    }
    if (i >= 4) upper |= digit << (16 * (i - 4));
  }
  return upper;
}

void CheckPair(Word x, Word y, bool square) {
  const auto second = square ? a : b;
  const auto unsigned_high = second.High(a, false);
  const auto signed_high = a.High(second, true);
  const auto first_term = a.SignMask().Multiply(second);
  const auto second_term = a.Multiply(second.SignMask());
  const auto subtract_first = second.And(a.SignMask());
  const auto subtract_second = second.SignBit().Multiply(a);
  Check(unsigned_high.Add(first_term.Add(second_term)) == signed_high);
  Check(unsigned_high.Subtract(subtract_second).Subtract(subtract_first) == signed_high);
  Check(signed_high.Add(subtract_first.Add(subtract_second)) == unsigned_high);
  Check(!unsigned_high.Subtract(subtract_first).Result());
  Check(subtract_first == zero.Subtract(first_term));
  if (square) {
    Check(subtract_first == subtract_second);
    Check(signed_high.Result() == Expression::Product{255, 255, true});
    Check(unsigned_high.Result() == Expression::Product{255, 255, false});
  }
  const Word ux = x >> 63, uy = y >> 63;
  const Word mask_x = Word{0} - ux, mask_y = Word{0} - uy;
  const auto u = ReferenceHigh(x, y, false), s = ReferenceHigh(x, y, true);
  // Compare the symbolic decision with concrete values for all partial,
  // excessive and reversed combinations of the two correction terms.
  for (int i = -2; i <= 2; ++i) {
    for (int j = -2; j <= 2; ++j) {
      auto expression = unsigned_high;
      Word value = u;
      for (int k = 0; k < std::abs(i); ++k) {
        expression = i < 0 ? expression.Add(first_term) : expression.Add(subtract_first);
        value += i < 0 ? mask_x * y : (mask_x & y);
      }
      for (int k = 0; k < std::abs(j); ++k) {
        expression = j < 0 ? expression.Add(second_term) : expression.Add(subtract_second);
        value += j < 0 ? x * mask_y : x * uy;
      }
      const bool expect_signed = square ? i + j == -2 : i == -1 && j == -1;
      const bool expect_unsigned = square ? i + j == 0 : i == 0 && j == 0;
      const auto result = expression.Result();
      Check(result.has_value() == (expect_signed || expect_unsigned));
      if (result) {
        Check(result->is_signed == expect_signed);
        Check(value == (result->is_signed ? s : u));
      }
    }
  }
}
}  // namespace

int main() {
  CheckBounds(high);
  CheckBounds(left);
  CheckBounds(right);
  CheckBounds(a.SignBit().Multiply(a));
  constexpr Word top = Word{1} << 63;
  Check(ReferenceHigh(UINT64_MAX, UINT64_MAX, false) == UINT64_MAX - 1);
  Check(ReferenceHigh(UINT64_MAX, UINT64_MAX, true) == 0);
  Check(ReferenceHigh(top, 2, true) == UINT64_MAX);
  Check(ReferenceHigh(top, top, true) == (Word{1} << 62));
  constexpr Word values[]{0, 1, 2, UINT32_MAX, Word{1} << 32, top - 1, top,
                          top + 1, UINT64_MAX - 1, UINT64_MAX, 0xabcdef0198765432ULL};
  for (Word x : values) {
    CheckPair(x, x, true);
    for (Word y : values) CheckPair(x, y, false);
  }
}
