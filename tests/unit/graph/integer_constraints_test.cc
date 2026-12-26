// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>

#include "abcd/ir/integer_constraint.h"

namespace {
using abcd::ir::IntegerConstraint;
using abcd::ir::IntegerRelation;
using abcd::ir::KnownBits;
using Word = std::uint64_t;

struct Expected {
  bool feasible;
  Word known, value, demand;
};

void Check(unsigned bits, bool is_unsigned, IntegerRelation relation, Word bound,
           bool variable_left, bool taken, Expected expected) {
  const auto actual = IntegerConstraint::Compare(bits, is_unsigned, relation, bound,
                                                 variable_left, taken);
  if (actual.feasible == expected.feasible && actual.demand == expected.demand &&
      (!expected.feasible ||
       (actual.known == expected.known && actual.value == expected.value)))
    return;

  std::cerr << "IntegerConstraint::Compare bits=" << bits << " unsigned=" << is_unsigned
            << " relation=" << static_cast<unsigned>(relation)
            << " variable_left=" << variable_left << " taken=" << taken
            << " bound=0x" << std::hex << bound
            << "\nexpected feasible=" << expected.feasible << " demand=0x" << expected.demand
            << "\nactual   feasible=" << actual.feasible << " demand=0x" << actual.demand;
  if (expected.feasible && actual.feasible)
    std::cerr << "\nexpected known=0x" << expected.known << " value=0x" << expected.value
              << "\nactual   known=0x" << actual.known << " value=0x" << actual.value;
  std::cerr << '\n';
  std::exit(EXIT_FAILURE);
}

bool CompareBytes(unsigned left, unsigned right, bool is_unsigned, IntegerRelation relation) {
  // Interpret the byte in int so signed endpoints need no narrowing casts.
  const auto interpret = [is_unsigned](unsigned byte) {
    return static_cast<int>(byte) - (!is_unsigned && byte >= 128 ? 256 : 0);
  };
  const int a = interpret(left), b = interpret(right);
  switch (relation) {
    case IntegerRelation::kEqual: return a == b;
    case IntegerRelation::kNotEqual: return a != b;
    case IntegerRelation::kGreater: return a > b;
    case IntegerRelation::kGreaterEqual: return a >= b;
    case IntegerRelation::kLess: return a < b;
  }
  std::abort();
}

void CheckByteEdges(bool is_unsigned, IntegerRelation relation, unsigned bound,
                    bool variable_left) {
  std::array<bool, 256> truth{};
  for (unsigned x = 0; x < truth.size(); ++x)
    truth[x] = variable_left ? CompareBytes(x, bound, is_unsigned, relation)
                             : CompareBytes(bound, x, is_unsigned, relation);

  // A bit matters exactly when two inputs differing only there disagree.
  // Complementing the predicate leaves these witnesses unchanged.
  unsigned demand = 0;
  for (unsigned bit = 1; bit < 256; bit <<= 1) {
    for (unsigned x = 0; x < truth.size(); ++x) {
      if (truth[x] != truth[x ^ bit]) {
        demand |= bit;
        break;
      }
    }
  }
  for (bool taken : {false, true}) {
    unsigned always_one = 255, always_zero = 255;
    bool feasible = false;
    for (unsigned x = 0; x < truth.size(); ++x) {
      if (truth[x] != taken) continue;
      feasible = true;
      always_one &= x;
      always_zero &= ~x;
    }
    Check(8, is_unsigned, relation, bound, variable_left, taken,
          {feasible, always_one | always_zero, always_one, demand});
  }
}

void Require(bool ok, int line, Word left = 0, Word right = 0) {
  if (ok) return;
  std::cerr << "KnownBits failure at line " << line << " left=0x" << std::hex
            << left << " right=0x" << right << '\n';
  std::exit(EXIT_FAILURE);
}

// Represent a set of four-bit integers by one membership bit per integer.
// The other 60 bits remain unconstrained throughout this enumeration.
unsigned Members(unsigned mask, unsigned value) {
  unsigned members = 0;
  for (unsigned x = 0; x < 16; ++x)
    if ((x & mask) == value) members |= 1u << x;
  return members;
}

void CheckMembers(KnownBits actual, unsigned members, unsigned left, unsigned right) {
  unsigned ones = 15, zeros = 15;
  for (unsigned x = 0; x < 16; ++x) {
    if (!(members & (1u << x))) continue;
    ones &= x;
    zeros &= ~x;
  }
  Require(actual.known == (ones | zeros) && actual.value == ones, __LINE__, left, right);
}

void CheckSmallSets() {
  // Enumerate all 3^4 states (unknown, zero or one at each position).
  // An assumption intersects sets. A join abstracts their union, which
  // need not itself be exactly representable by independent bits.
  for (unsigned mask = 0; mask < 16; ++mask) {
    for (unsigned value = 0; value < 16; ++value) {
      const auto left = Members(mask, value);
      if (!left) continue;
      KnownBits initial{};
      Require(initial.Assume({true, mask, value, 15}), __LINE__, left);
      CheckMembers(initial, left, left, 0);
      unsigned inverted = 0;
      for (unsigned x = 0; x < 16; ++x)
        if (left & (1u << x)) inverted |= 1u << (~x & 15u);
      CheckMembers(initial.Invert(), inverted, left, 0);
      for (unsigned other = 0; other < 16; ++other) {
        // A covered projection has only one possible value.
        unsigned projections = 0;
        for (unsigned x = 0; x < 16; ++x)
          if (left & (1u << x)) projections |= 1u << (x & other);
        Require(initial.Covers(other) == std::has_single_bit(projections),
                __LINE__, left, other);
        for (unsigned bits = 0; bits < 16; ++bits) {
          const auto right = Members(other, bits);
          if (!right) continue;
          const IntegerConstraint edge{true, other, bits, 15};
          const auto intersection = left & right;
          auto assumed = initial;
          Require(assumed.Assume(edge) == (intersection != 0), __LINE__, left, right);
          CheckMembers(assumed, intersection ? intersection : left, left, right);

          KnownBits alternate{};
          Require(alternate.Assume(edge), __LINE__, left, right);
          auto joined = initial;
          joined.Join(alternate);
          CheckMembers(joined, left | right, left, right);

          // Equal constraints do not imply equal operands. Even when the
          // sets coincide, XOR must allow distinct choices of x and y.
          unsigned and_results = 0, or_results = 0, xor_results = 0;
          for (unsigned x = 0; x < 16; ++x) {
            if (!(left & (1u << x))) continue;
            for (unsigned y = 0; y < 16; ++y) {
              if (!(right & (1u << y))) continue;
              and_results |= 1u << (x & y);
              or_results |= 1u << (x | y);
              xor_results |= 1u << (x ^ y);
            }
          }
          CheckMembers(initial.And(alternate), and_results, left, right);
          CheckMembers(initial.Or(alternate), or_results, left, right);
          CheckMembers(initial.Xor(alternate), xor_results, left, right);
        }
      }
    }
  }
}

void CheckSuccessiveEdges() {
  using enum IntegerRelation;
  constexpr Word sign = Word{1} << 63;
  KnownBits state{};
  Require(!state.known && !state.value && state.Covers(0) && !state.Covers(sign), __LINE__);
  Require(state.Assume(IntegerConstraint::Compare(64, false, kLess, 0, true, true)), __LINE__);
  Require(state.Assume(IntegerConstraint::Compare(8, true, kEqual, 5, true, true)), __LINE__);
  constexpr Word mask = sign | 255;
  constexpr Word value = sign | 5;
  Require(state.known == mask && state.value == value, __LINE__);
  Require(state.Covers(mask) && !state.Covers(mask | 256), __LINE__);

  // A conflicting edge also offers new information. None may survive.
  Require(!state.Assume({true, sign | 256, 256, sign | 256}), __LINE__);
  Require(state.known == mask && state.value == value, __LINE__);
  Require(!state.Assume(IntegerConstraint::Compare(64, true, kLess, 0, true, true)), __LINE__);
  Require(state.known == mask && state.value == value, __LINE__);

  auto joined = KnownBits::Exact(value);
  Require(joined.Covers(UINT64_MAX) && joined.value == value, __LINE__);
  joined.Join(KnownBits::Exact(5));
  Require(joined.known == sign - 1 && joined.value == 5, __LINE__);
  Require(joined.Assume(IntegerConstraint::Compare(64, false, kLess, 0, true, true)), __LINE__);
  Require(joined.Covers(UINT64_MAX) && joined.value == value, __LINE__);
}

void CheckWordEdges() {
  using enum IntegerRelation;
  constexpr Word all = UINT64_MAX;
  constexpr Word sign = Word{1} << 63;
  constexpr Word signed_max = sign - 1;
  constexpr Expected empty{false, 0, 0, 0};
  constexpr Expected full{true, 0, 0, 0};

  // Impossible and unconditional comparisons at both orderings' limits.
  Check(64, true, kGreater, all, true, true, empty);
  Check(64, true, kGreater, all, true, false, full);
  Check(64, true, kGreaterEqual, 0, true, true, full);
  Check(64, true, kLess, all, false, true, empty);
  Check(64, false, kGreater, sign, false, true, empty);
  Check(64, false, kGreaterEqual, signed_max, false, true, full);
  Check(64, false, kLess, sign, true, false, full);

  // Singletons and their complements, including both signed extrema.
  Check(64, true, kEqual, 0, false, true, {true, all, 0, all});
  Check(64, true, kNotEqual, all, true, false, {true, all, all, all});
  Check(64, true, kNotEqual, all, true, true, {true, 0, 0, all});
  Check(64, false, kGreaterEqual, sign, false, true, {true, all, sign, all});
  Check(64, false, kGreater, signed_max, false, false, {true, all, signed_max, all});

  // The sign bit alone separates the two halves in either ordering.
  Check(64, false, kLess, 0, true, true, {true, sign, sign, sign});
  Check(64, false, kLess, 0, true, false, {true, sign, 0, sign});
  Check(64, true, kLess, signed_max, false, true, {true, sign, sign, sign});

  // The first and last eight signed values each vary in just three bits.
  Check(64, false, kLess, sign + 8, true, true, {true, all - 7, sign, all - 7});
  Check(64, false, kGreaterEqual, signed_max - 8, false, false,
        {true, all - 7, signed_max - 7, all - 7});
  // x < 10 fixes the high 60 bits, but only bit zero cannot affect the test.
  Check(64, true, kLess, 10, true, true, {true, all - 15, 0, all - 1});
  Check(64, true, kLess, 10, true, false, {true, 0, 0, all - 1});
}
}  // namespace

int main() {
  using enum IntegerRelation;
  for (auto relation : {kEqual, kNotEqual, kGreater, kGreaterEqual, kLess})
    for (bool is_unsigned : {false, true})
      for (bool variable_left : {false, true})
        for (unsigned bound = 0; bound < 256; ++bound)
          CheckByteEdges(is_unsigned, relation, bound, variable_left);
  CheckWordEdges();
  CheckSmallSets();
  CheckSuccessiveEdges();
}
