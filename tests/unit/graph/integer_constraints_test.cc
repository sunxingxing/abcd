// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>

#include "abcd/ir/integer_constraint.h"

namespace {
using abcd::ir::IntegerConstraint;
using abcd::ir::IntegerRelation;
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
}
