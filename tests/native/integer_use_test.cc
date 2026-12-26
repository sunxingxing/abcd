// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <source_location>

#include "abcd/ir/integer_use.h"
#include "scalar_transfer.h"

namespace {
using abcd::ir::IntegerInterpretation;
using abcd::ir::IntegerRelation;
using abcd::ir::IntegerUses;
using abcd::native::Op;
using abcd::native::Operation;
using abcd::native::detail::ScalarTransfer;
using enum IntegerInterpretation;

void Check(bool value, std::source_location where = std::source_location::current()) {
  if (!value) {
    std::cerr << where.file_name() << ':' << where.line() << '\n';
    std::abort();
  }
}

constexpr IntegerUses Single(unsigned bits, IntegerInterpretation interpretation) {
  IntegerUses uses;
  uses.Observe(bits, interpretation);
  return uses;
}

static_assert(sizeof(IntegerUses) == 1);
static_assert(IntegerUses{}.Empty());
static_assert(Single(32, kNeutral).Empty());
static_assert(Single(24, kSigned).Empty());

void CheckSets() {
  IntegerUses all;
  for (unsigned bits : {8, 16, 32, 64}) {
    IntegerUses both = Single(bits, kSigned);
    const auto other = Single(bits, kUnsigned);
    Check(both.Has(bits, kSigned) && other.Has(bits, kUnsigned));
    Check(!both.Has(bits, kUnsigned) && !other.Has(bits, kSigned));
    Check(both.Include(other));
    Check(!both.Include(other) && !both.Include(both));
    IntegerUses reversed = other;
    reversed.Observe(bits, kSigned);
    reversed.Observe(bits, kSigned);
    Check(reversed == both);
    Check(!all.Has(bits, kSigned) && !all.Has(bits, kUnsigned));
    auto separate = all;
    separate.Include(Single(bits, kSigned));
    separate.Include(other);
    Check(all.Include(both) && all == separate);
    Check(!all.Include(reversed));
  }
  for (unsigned bits : {8, 16, 32, 64}) {
    Check(all.Has(bits, kSigned) && all.Has(bits, kUnsigned));
    Check(!all.Has(bits, kNeutral));
    Check(all.LowWord().Has(bits, kSigned) == (bits <= 32));
    Check(all.LowWord().Has(bits, kUnsigned) == (bits <= 32));
  }
  Check(!all.Has(0, kUnsigned) && !all.Has(128, kSigned));
}

void CheckInputs(const Operation& op, IntegerUses expected) {
  Check(ScalarTransfer::IntegerUsesFor(op, 0) == expected);
  Check(ScalarTransfer::IntegerUsesFor(op, 1) ==
        (op.immediate ? IntegerUses{} : expected));
  Check(ScalarTransfer::IntegerUsesFor(op, 2).Empty());
}

void CheckArithmetic() {
  Operation op{};
  op.left = op.extra = 1;
  op.right = 2;
  for (unsigned bits : {32, 64}) {
    op.bits = bits;
    for (Op kind : {Op::kSDiv, Op::kUDiv, Op::kMinSigned, Op::kMinUnsigned,
                    Op::kMaxSigned, Op::kMaxUnsigned}) {
      op.op = kind;
      const bool sign = kind == Op::kSDiv || kind == Op::kMinSigned ||
                        kind == Op::kMaxSigned;
      const auto expected = Single(bits, sign ? kSigned : kUnsigned);
      CheckInputs(op, expected);
      if (kind != Op::kSDiv && kind != Op::kUDiv) {
        op.immediate = true;
        CheckInputs(op, expected);
        op.immediate = false;
      }
    }
    for (Op kind : {Op::kAdd, Op::kSub, Op::kMultiplyAdd, Op::kMultiplySub,
                    Op::kXor, Op::kAsr, Op::kSignedField, Op::kLoad}) {
      op.op = kind;
      CheckInputs(op, {});
    }
  }
  op.bits = 64;
  op.op = Op::kSignedMultiplyHigh;
  CheckInputs(op, Single(64, kSigned));
  op.op = Op::kUnsignedMultiplyHigh;
  CheckInputs(op, Single(64, kUnsigned));
  for (Op kind : {Op::kMultiplyAdd, Op::kMultiplySub}) {
    op.op = kind;
    for (bool sign : {false, true}) {
      op.left_extension = op.right_extension = {32, sign};
      CheckInputs(op, Single(32, sign ? kSigned : kUnsigned));
      op.right_extension.sign = !sign;
      CheckInputs(op, {});
    }
  }
}

void CheckPredicates() {
  Operation op{};
  op.left = 1;
  op.right = 2;
  op.op = Op::kCompareBranch;
  for (unsigned bits : {8, 16, 32, 64}) {
    op.bits = bits;
    for (bool sign : {false, true}) {
      op.unsigned_integer = !sign;
      const auto expected = Single(bits, sign ? kSigned : kUnsigned);
      op.relation = IntegerRelation::kGreater;
      CheckInputs(op, expected);
      op.relation = IntegerRelation::kGreaterEqual;
      CheckInputs(op, expected);
      if (bits >= 32) {
        op.immediate = true;
        op.relation = IntegerRelation::kLess;
        CheckInputs(op, expected);
        op.immediate = false;
      }
    }
    op.unsigned_integer = true;
    op.relation = IntegerRelation::kEqual;
    CheckInputs(op, {});
    op.relation = IntegerRelation::kNotEqual;
    CheckInputs(op, {});
  }
  op.relation = IntegerRelation::kGreater;
  for (Op kind : {Op::kZero, Op::kNonzero, Op::kBitSet, Op::kBitClear, Op::kConditional}) {
    op.op = kind;
    CheckInputs(op, {});
  }
}
}  // namespace

int main() {
  CheckSets();
  CheckArithmetic();
  CheckPredicates();
}
