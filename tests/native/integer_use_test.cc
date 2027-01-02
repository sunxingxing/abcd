// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <source_location>

#include "abcd/ir/integer_use.h"
#include "condition_values.h"
#include "frame_origins.h"
#include "parameter_origin.h"
#include "scalar_transfer.h"

namespace {
using abcd::ir::IntegerInterpretation;
using abcd::ir::IntegerRelation;
using abcd::ir::IntegerUses;
using abcd::native::Op;
using abcd::native::Operation;
using abcd::native::detail::ParameterOrigin;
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
static_assert(Single(64, kSigned).LowWord().Empty());
static_assert(Single(16, kUnsigned).LowBits(32) == Single(16, kUnsigned));
static_assert(sizeof(ParameterOrigin) <= 2);
static_assert(!ParameterOrigin{}.Known());
static_assert(ParameterOrigin::Zero().LowBits(8) == ParameterOrigin::Zero());
static_assert(!ParameterOrigin::Entry(0).LowBits(24).Known());

static_assert([] {
  auto uses = Single(8, kSigned);
  const auto other = Single(8, kUnsigned);
  if (!uses.Include(other) || uses.Include(other)) return false;
  const auto both = uses;
  uses.Observe(16, kSigned);
  return uses.LowBits(8) == both && uses.LowBits(16) == uses;
}());

constexpr bool Converges() {
  const auto entry = ParameterOrigin::Entry(0);
  auto header = entry;
  for (unsigned bits : {32, 16, 8}) {
    const auto backedge = header.LowBits(bits);
    if (!header.Merge(backedge) || header.Bits() != bits ||
        header.Merge(entry) || header.Merge(backedge)) return false;
  }
  return header.Merge(ParameterOrigin::Entry(1)) && !header.Known() &&
         !header.Merge(entry) && !header.Merge(ParameterOrigin::Zero());
}
static_assert(Converges());

constexpr std::array<unsigned, 4> widths{8, 16, 32, 64};

void CheckLowBits() {
  // Enumerate all subsets without assuming the production bit layout.
  for (unsigned subset = 0; subset < 256; ++subset) {
    IntegerUses uses;
    unsigned flag = 1;
    for (auto interpretation : {kSigned, kUnsigned}) {
      for (auto bits : widths) {
        if (subset & flag) uses.Observe(bits, interpretation);
        flag <<= 1;
      }
    }
    Check(uses.LowWord() == uses.LowBits(32));
    for (auto limit : widths) {
      const auto low = uses.LowBits(limit);
      Check(low.LowBits(limit) == low);
      for (auto bits : widths)
        for (auto interpretation : {kSigned, kUnsigned})
          Check(low.Has(bits, interpretation) ==
                (bits <= limit && uses.Has(bits, interpretation)));
    }
    for (unsigned invalid : {0, 1, 24, 63, 128, 264})
      Check(uses.LowBits(invalid).Empty());
  }
}

void CheckOrigins() {
  constexpr auto zero = ParameterOrigin::Zero();
  constexpr auto slots = abcd::artifact::ScalarInterface::detailed_slots;
  Check(zero.Known() && zero.IsZero() && zero.Bits() == 64);
  Check(!ParameterOrigin{}.IsZero() && ParameterOrigin{}.Bits() == 0);
  Check(!ParameterOrigin::Entry(slots).Known());
  Check(!ParameterOrigin::Entry(256).Known());
  for (unsigned invalid : {0, 1, 24, 63, 128, 264}) {
    Check(!zero.LowBits(invalid).Known());
    Check(!ParameterOrigin::Entry(0).LowBits(invalid).Known());
  }

  std::array<ParameterOrigin, 2 + slots * widths.size()> states{};
  states[1] = zero;
  unsigned next = 2;
  for (unsigned slot = 0; slot < slots; ++slot) {
    const auto entry = ParameterOrigin::Entry(slot);
    Check(entry.Known() && !entry.IsZero() && entry.Slot() == slot && entry.Bits() == 64);
    for (auto bits : widths) {
      const auto low = entry.LowBits(bits);
      Check(low.Known() && !low.IsZero() && low.Slot() == slot && low.Bits() == bits);
      Check(low.LowBits(64) == low && zero.LowBits(bits) == zero);
      states[next++] = low;
    }
  }
  for (auto a : states) {
    for (auto b : states) {
      auto common = a;
      const bool changed = common.Merge(b);
      Check(changed == (common != a));
      Check(!common.Merge(b) && !common.Merge(a));
      auto reverse = b;
      reverse.Merge(a);
      Check(common == reverse);
      if (a == b) Check(common == a);
      if (a.Known() && b.Known() && !a.IsZero() && !b.IsZero() && a.Slot() == b.Slot())
        Check(common == (a.Bits() < b.Bits() ? a : b));
      else if (a != b)
        Check(!common.Known());
      for (auto bits : widths) {
        auto narrowed = a.LowBits(bits);
        narrowed.Merge(b.LowBits(bits));
        Check(narrowed == common.LowBits(bits));
      }
      for (auto c : states) {
        auto left = common, right = a, tail = b;
        left.Merge(c);
        tail.Merge(c);
        right.Merge(tail);
        Check(left == right);
      }
    }
  }
  Check(Converges());
}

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

void CheckFrameOrigins() {
  using abcd::native::FrameAccess;
  using abcd::native::detail::FrameOrigins;
  const FrameAccess first{0, {-32, -24}}, second{1, {-16, -8}}, third{2, {-8, 0}};
  const auto parameter = ParameterOrigin::Entry(0);
  const auto word = parameter.LowBits(32);
  const auto zero = ParameterOrigin::Zero();
  FrameOrigins entry;
  entry.Store(first, {});
  entry.Store(first, parameter);
  entry.Store(second, parameter);
  entry.Store(third, zero);
  Check(entry.Load({3, {-32, -28}}) == ParameterOrigin{});
  Check(entry.Load({4, {-32, -24}}) == parameter);

  auto header = entry;
  auto backedge = entry;
  backedge.Store(second, word);
  backedge.Store(third, ParameterOrigin::Entry(1));
  Check(header.Merge(backedge));
  Check(header.Load(first) == parameter && header.Load(second) == word);
  Check(!header.Load(third).Known() && entry.Load(third).IsZero());
  Check(entry.Load(second) == parameter && backedge.Load(third).Slot() == 1);
  Check(!header.Merge(entry) && !header.Merge(backedge));

  FrameOrigins same;
  same.Store(second, word);
  same.Store(first, parameter);
  Check(!header.Merge(same));  // Independently allocated, same facts.
  auto bypass = same;
  bypass.Store(first, {});
  Check(header.Merge(bypass));
  Check(!header.Load(first).Known() && header.Load(second) == word);
  Check(!header.Merge(same) && same.Load(first) == parameter);
  bypass.Forget();
  Check(header.Merge(bypass) && !header.Merge(entry));
  Check(!header.Load(second).Known() && same.Load(second) == word);

  auto owned = second;
  owned.active_frame_store = true;
  FrameOrigins live;
  live.Store(owned, parameter);
  live.Store(first, word);
  auto caller = live;
  caller.AfterCall(true);
  Check(caller.Load(second) == parameter && !caller.Load(first).Known());
  Check(live.Load(first) == word);
  auto derived = first;
  derived.active_frame_store = true;
  FrameOrigins traced;
  traced.Store(derived, word);
  auto unknown = traced;
  unknown.AfterCall(false);
  Check(unknown.Empty());
  traced.AfterCall(true);
  Check(traced.Load(first) == word);
  FrameOrigins unproved;
  unproved.Store(first, word);
  Check(traced.Merge(unproved));
  traced.AfterCall(true);
  Check(traced.Empty());
  // Equal origins do not imply equal lifetime evidence on both edges.
  auto alternate = caller;
  alternate.Store(second, parameter);
  Check(caller.Merge(alternate) && !caller.Merge(alternate));
  Check(caller.Load(second) == parameter);
  caller.AfterCall(true);
  Check(caller.Empty());
  live.AfterCall(false);
  Check(live.Empty());
}

// Probe every bit of each input independently. Field transfers only
// route, replicate or clear bits, so this covers all input combinations.
void CheckFieldPrefixes() {
  Operation op{};
  op.left = 1;
  for (unsigned bits : {32, 64}) {
    unsigned verified = 0;
    op.bits = bits;
    for (Op kind : {Op::kSignedField, Op::kUnsignedField, Op::kMergeField}) {
      op.op = kind;
      for (unsigned dst : {1, 2}) {
        op.dst = dst;
        for (unsigned rotate = 0; rotate < bits; ++rotate) {
          for (unsigned end = 0; end < bits; ++end) {
            const bool wrap = rotate > end;
            op.field.source = wrap ? 0 : rotate;
            op.field.destination = wrap ? bits - rotate : 0;
            op.field.width = end + 1 - op.field.source;
            if (op.field.source) {
              const auto expected = kind == Op::kSignedField && end == bits - 1 &&
                                    op.field.source < bits - 1 ? Single(bits, kSigned) : IntegerUses{};
              Check(ScalarTransfer::IntegerUsesFor(op, 0) == expected);
              Check(ScalarTransfer::IntegerUsesFor(op, 1).Empty());
            }
            const auto copy = ScalarTransfer::PreservedPrefix(op);
            if (!copy.bits) continue;
            ++verified;
            Check(copy.reg == op.left || copy.reg == dst);
            Check(copy.bits <= bits && (copy.bits == 8 || copy.bits == 16 ||
                                        copy.bits == 32 || copy.bits == 64));
            const auto mask = UINT64_MAX >> (64 - copy.bits);
            for (unsigned reg = 1; reg <= dst; ++reg) {
              for (unsigned bit = 0; bit < bits; ++bit) {
                const auto value = std::uint64_t{1} << bit;
                const auto result = ScalarTransfer::Evaluate(op, reg == op.left ? value : 0,
                                                              reg == dst ? value : 0);
                const auto expected = reg == copy.reg ? value : 0;
                Check(((result ^ expected) & mask) == 0);
                if (copy.preserves_zero && !expected) Check(!result);
              }
            }
          }
        }
      }
    }
    // Six low extractions per width >= 8 and seven shorter self-merges.
    // At destination d >= 8 there are bits - d possible lengths, for
    // both aliased and distinct merge inputs.
    const auto positions = bits - 8;
    Check(verified == 6 * (bits - 7) + 7 + positions * (positions + 1));
  }
}

void CheckRotateDemand() {
  Operation op{};
  op.op = Op::kRor;
  op.immediate = true;
  for (unsigned width : {32u, 64u}) {
    op.bits = width;
    for (unsigned count = 0; count < width; ++count) {
      op.value = count;
      for (unsigned bit = 0; bit < width; ++bit) {
        const auto demand = std::uint64_t{1} << bit;
        const auto expected = std::uint64_t{1} << ((bit + count) % width);
        Check(ScalarTransfer::RequiredBits(op, 0, demand) == expected);
        Check(ScalarTransfer::RequiredBits(op, 1, demand) == 0);
        Check(ScalarTransfer::Evaluate(op, expected, UINT64_MAX) == demand);
      }
    }
  }
}

void CheckCountDemand() {
  using abcd::native::Shift;
  Operation op{};
  op.left = 1;
  op.right = 2;
  for (unsigned width : {32u, 64u}) {
    op.bits = width;
    for (Op kind : {Op::kLsl, Op::kLsr, Op::kAsr, Op::kRor}) {
      op.op = kind;
      for (Shift shift : {Shift::kLeft, Shift::kRight, Shift::kArithmetic, Shift::kRotate}) {
        op.shift = shift;
        for (unsigned distance : {0u, 1u, width - 1}) {
          op.distance = distance;
          const auto required = ScalarTransfer::RequiredBits(op, 1, UINT64_MAX);
          // Any nonzero effective count changes a word containing only bit zero.
          for (unsigned bit = 0; bit < width; ++bit) {
            const auto value = std::uint64_t{1} << bit;
            Check(bool(required & value) == (ScalarTransfer::Evaluate(op, 1, value) != 1));
          }
        }
      }
    }
  }
}

void CheckShiftedPrefixes() {
  using abcd::native::Shift;
  Operation op{};
  op.left = 1;
  for (unsigned bits : {32u, 64u}) {
    op.bits = bits;
    for (Op kind : {Op::kAdd, Op::kSub, Op::kOr, Op::kXor, Op::kAndNot,
                    Op::kAnd, Op::kOrNot, Op::kXorNot, Op::kAddCarry}) {
      op.op = kind;
      const bool copies = kind == Op::kAdd || kind == Op::kSub || kind == Op::kOr ||
                          kind == Op::kXor || kind == Op::kAndNot;
      for (auto shift : {Shift::kLeft, Shift::kRight, Shift::kArithmetic, Shift::kRotate}) {
        op.shift = shift;
        for (unsigned distance = 0; distance <= bits; ++distance) {
          op.distance = distance;
          for (unsigned rhs : {1u, 2u}) {
            op.right = rhs;
            const bool arithmetic = kind != Op::kAddCarry && shift == Shift::kArithmetic &&
                                    distance && distance < bits - 1;
            Check(ScalarTransfer::IntegerUsesFor(op, 0).Empty());
            Check(ScalarTransfer::IntegerUsesFor(op, 1) ==
                  (arithmetic ? Single(bits, kSigned) : IntegerUses{}));
            const auto copy = ScalarTransfer::PreservedPrefix(op);
            const unsigned width = distance >= 32 ? 32 : distance >= 16 ? 16 : distance >= 8 ? 8 : 0;
            Check(copy.bits == (copies && shift == Shift::kLeft && distance < bits ? width : 0));
            if (!copy.bits) continue;
            Check(copy.reg == op.left);
            const auto mask = UINT64_MAX >> (64 - copy.bits);
            const auto data = std::array<std::uint64_t, 5>{0, 1, mask, ~mask, UINT64_MAX};
            for (auto left : data) {
              for (auto right : data) {
                if (rhs == op.left && left != right) continue;
                const auto result = ScalarTransfer::Evaluate(op, left, right);
                Check(!((result ^ left) & mask));
                if (!left && copy.preserves_zero) Check(!result);
              }
            }
            Check(copy.preserves_zero == (kind == Op::kAndNot || rhs == op.left));
          }
        }
      }
    }
  }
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

void CheckNeutralOperands() {
  using enum ScalarTransfer::Translation;
  using Word = std::uint64_t;
  constexpr Word high = Word{1} << 63;
  struct Identity {
    Op kind;
    Word constant;
    bool symmetric;
  };
  constexpr Identity cases[]{
      {Op::kAnd, UINT64_MAX, true}, {Op::kOr, 0, true}, {Op::kXor, 0, true},
      {Op::kAndNot, 0, false}, {Op::kOrNot, UINT64_MAX, false}, {Op::kXorNot, UINT64_MAX, false},
      {Op::kMaxSigned, high, true}, {Op::kMinSigned, high - 1, true},
      {Op::kMaxUnsigned, 0, true}, {Op::kMinUnsigned, UINT64_MAX, true},
      {Op::kUDiv, 1, false}, {Op::kSDiv, 1, false}, {Op::kLsl, 64, false},
      {Op::kLsr, 128, false}, {Op::kAsr, high, false}, {Op::kRor, UINT64_MAX - 63, false}};
  for (auto [kind, constant, symmetric] : cases) {
    Operation op{kind, 64};
    for (unsigned index : {0u, 1u}) {
      const bool preserved = !index || symmetric;
      Check(ScalarTransfer::PreservesOperand(op, index, constant) == preserved);
      Check(!ScalarTransfer::PreservesOperand(op, index, constant ^ 1));
      for (Word value : std::array<Word, 6>{0, 1, high - 1, high, high + 1, UINT64_MAX}) {
        const std::array<Word, 3> inputs{index ? constant : value, index ? value : constant, 0};
        Check(ScalarTransfer::RegisterArithmetic(op, 1u << index, 0, inputs) ==
              (preserved ? kRelative : kUnknown));
        Check(ScalarTransfer::RegisterArithmetic(op, 1u << index, 2u >> index, inputs) == kUnknown);
        if (preserved) Check(ScalarTransfer::Evaluate(op, inputs[0], inputs[1]) == value);
      }
    }
    op.bits = 32;
    Check(!ScalarTransfer::PreservesOperand(op, 0, constant));
  }
}

void CheckProductTranslation() {
  using enum ScalarTransfer::Translation;
  using Word = std::uint64_t;
  constexpr std::array<Word, 5> factors{0, 1, UINT64_MAX, 2, Word{1} << 32};
  for (Op kind : {Op::kMultiplyAdd, Op::kMultiplySub}) {
    Operation op{kind, 64};
    for (unsigned mode : {0u, 1u, 2u}) {
      op.left_extension = op.right_extension = {static_cast<std::uint8_t>(mode ? 32 : 0), mode == 2};
      const auto extend = [mode](Word value) -> Word {
        if (mode == 0) return value;
        const Word low = value & UINT32_MAX;
        return mode == 2 && (low >> 31) ? low | (UINT64_MAX << 32) : low;
      };
      for (Word left : factors) for (Word right : factors) {
        const std::array<Word, 3> input{left, right, UINT64_MAX - 7};
        for (unsigned bases = 1; bases < 8; ++bases) for (unsigned missing = 0; missing < 8; ++missing) {
          if (bases & missing) continue;
          const auto translation = ScalarTransfer::RegisterArithmetic(op, bases, missing, input);
          if (translation == kUnknown) continue;
          const auto evaluate = [&](Word bias, Word replacement) {
            const auto read = [&](unsigned i) {
              if (missing & (1u << i)) return replacement + i;
              return input[i] + ((bases & (1u << i)) ? bias : 0);
            };
            const Word product = extend(read(0)) * extend(read(1));
            return kind == Op::kMultiplyAdd ? read(2) + product : read(2) - product;
          };
          for (Word bias : std::array<Word, 4>{4, 0x180000000, UINT64_MAX - 3, 0x7ffffffc})
            Check(evaluate(bias, 37) == evaluate(0, 0) + (translation == kRelative ? bias : 0));
        }
      }
      Check(ScalarTransfer::RegisterArithmetic(op, 4, 1, {0, 0, 8}) == kRelative);
      Check(ScalarTransfer::RegisterArithmetic(op, 4, 1, {0, 1, 8}) == kUnknown);
      Check(ScalarTransfer::RegisterArithmetic(op, 3, 0, {0, 0, 8}) == kUnknown);
      Check(ScalarTransfer::RegisterArithmetic(op, 1, 4, {0, 0, 0}) == kUnknown);
    }
  }
}

void CheckTransformedFlags() {
  using namespace abcd::native::detail;
  using abcd::native::Shift;
  using Word = std::uint64_t;
  for (unsigned width : {32u, 64u}) {
    const Word sign = Word{1} << (width - 1);
    const Word mask = sign + (sign - 1);
    for (bool subtract : {false, true}) {
      Operation op{};
      op.bits = width;
      op.op = subtract ? Op::kSub : Op::kAdd;
      auto compare = [&](Word known, unsigned count, auto transform) {
        auto reference = [&](bool swap) {
          FlagSet expected = 0;
          for (unsigned i = 0; i < count; ++i) {
            const Word other = transform(i) & mask;
            const Word a = swap ? other : known, b = swap ? known : other;
            const Word result = (subtract ? a - b : a + b) & mask;
            const bool carry = subtract ? a >= b : result < a;
            const bool overflow = (a ^ result) & (subtract ? a ^ b : ~(a ^ b)) & sign;
            expected |= Tuple((result & sign ? 8 : 0) | (!result ? 4 : 0) | (carry ? 2 : 0) | overflow);
          }
          return expected;
        };
        Check(ArithmeticFlagSet(op, known, {}, true, false) == reference(false));
        if (op.right_extension.width && !op.distance && subtract) {
          Operation reversed = op;
          reversed.left_extension = op.right_extension;
          reversed.right_extension = {};
          Check(ArithmeticFlagSet(reversed, {}, known, true, false) == reference(true));
        }
      };
      for (Word base : {Word{0}, sign, mask, Word{127}, Word{255}, Word{1020}}) {
        for (Word known : {(base - 1) & mask, base, (base + 1) & mask}) {
          for (bool extend_sign : {false, true}) {
            op.right_extension = {8, extend_sign};
            for (unsigned shift = 0; shift <= 4; ++shift) {
              op.distance = shift;
              compare(known, 256, [&](Word n) {
                return (extend_sign && n >= 128 ? n - 256 : n) << shift;
              });
            }
          }
          op.right_extension = {};
          for (auto shift : {Shift::kLeft, Shift::kRight, Shift::kArithmetic}) {
            op.shift = shift;
            for (unsigned bits = 1; bits <= 8; ++bits) {
              op.distance = width - bits;
              const unsigned count = 1u << bits;
              compare(known, count, [&](Word n) {
                if (shift == Shift::kLeft) return n << (width - bits);
                return shift == Shift::kArithmetic && n >= count / 2 ? n - count : n;
              });
            }
          }
        }
      }
    }
  }
}

void CheckTranslatedFlags() {
  // Sweep all high bytes. For differences on this grid or one unit
  // either side, the low part can stay in range, wrap, or borrow.
  using namespace abcd::native::detail;
  for (unsigned width : {32u, 64u}) {
    const auto sign = std::uint64_t{1} << (width - 1);
    const auto mask = sign + (sign - 1);
    const auto step = sign >> 7;
    for (unsigned high = 0; high < 256; ++high) {
      const auto base = high * step;
      for (auto delta : {base - 1, base, base + 1}) {
        for (bool carry : {false, true}) {
          FlagSet expected = 0;
          for (unsigned byte = 0; byte < 256; ++byte) {
            const auto start = byte * step;
            for (auto y : {start, start + 1, start + step - 1}) {
              const auto x = (y + delta) & mask;
              const auto result = (x - y - !carry) & mask;
              const bool overflow = (x ^ y) & (x ^ result) & sign;
              const bool no_borrow = carry ? x >= y : x > y;
              expected |= Tuple((result & sign ? 8 : 0) | (result ? 0 : 4) |
                                (no_borrow ? 2 : 0) | overflow);
            }
          }
          Check(DifferenceFlags(width, delta, carry) == expected);
        }
      }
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
void CheckExtendedPredicates() {
  using abcd::native::detail::HasPredicateOperands;
  constexpr unsigned zero = 31;
  Operation op{Op::kSub, 32, zero, 2, 3};
  op.flags = true;
  op.right_extension = {16, true};
  for (unsigned distance : {0u, 4u}) {
    op.distance = distance;
    Check(HasPredicateOperands(op, true));
    Check(!HasPredicateOperands(op, false));
    op.immediate = true;
    Check(!HasPredicateOperands(op, true));
    op.immediate = false;
  }
  op.left_stack = true;
  Check(!HasPredicateOperands(op, true));
  op.left_stack = false;
  op.right_extension.width = 64;
  Check(!HasPredicateOperands(op, true));
  op.right_extension.width = 16;
  op.op = Op::kAnd;
  Check(!HasPredicateOperands(op, true));
  op.right_extension = {};
  for (auto code : {Op::kAnd, Op::kAndNot}) {
    op.op = code;
    for (auto destination : {zero, 1u, 2u}) {
      op.dst = destination;
      // Physical overlap is checked later against actual input bindings.
      Check(HasPredicateOperands(op, true));
      Check(!HasPredicateOperands(op, false));
    }
  }
}
}  // namespace

int main() {
  CheckSets();
  CheckLowBits();
  CheckOrigins();
  CheckFrameOrigins();
  CheckFieldPrefixes();
  CheckRotateDemand();
  CheckCountDemand();
  CheckShiftedPrefixes();
  CheckArithmetic();
  CheckNeutralOperands();
  CheckProductTranslation();
  CheckTransformedFlags();
  CheckTranslatedFlags();
  CheckPredicates();
  CheckExtendedPredicates();
}
