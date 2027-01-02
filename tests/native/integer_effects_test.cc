// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>
#include <utility>
#include <variant>

#include "abcd/arm64/decode.h"
#include "abcd/native/recover.h"
#include "abcd/native/register_access.h"

namespace {
using namespace abcd;
using ir::NormalPath;
using native::Op;

void Require(bool valid, unsigned word, int line) {
  if (!valid) {
    std::cerr << "integer effects at line " << line << ", word 0x" << std::hex << word << '\n';
    std::exit(1);
  }
}
#define CHECK(expr) Require((expr), word, __LINE__)

enum class Effect { kValue, kFlags, kStack, kBranch, kJump, kReturn, kCall };

void Verify(unsigned word, Effect expected, std::string_view gate = {}, unsigned invalid = 0) {
  static const auto decode = arm64::SelectDecoder("arm64+cssc+crc+flagm2+mte+cmpbr+hbc").value();
  const auto decoded = decode(word, 0);
  CHECK(std::holds_alternative<native::Operation>(decoded));
  const auto& op = std::get<native::Operation>(decoded);
  const auto effects = native::ProjectEffects(op);
  const bool call = expected == Effect::kCall;
  const auto path = expected == Effect::kBranch ? NormalPath::kBranch
                  : expected == Effect::kJump ? NormalPath::kJump
                  : expected == Effect::kReturn ? NormalPath::kTerminal
                  : NormalPath::kFallthrough;
  CHECK(native::LocalPath(op.op) == path);
  CHECK(op.flags == (expected == Effect::kFlags));
  CHECK(op.AdjustsStack() == (expected == Effect::kStack));
  if (expected != Effect::kValue)
    CHECK(!native::PureScalarWriter(op, arm64::kRegisters));
  CHECK(effects.abrupt == (call ? ir::Completion::kUnknown : ir::Completion::kImpossible));
  CHECK(!effects.FaultAt(0) && !op.AccessesMemory());
  CHECK(effects.Normal().other == (!call && expected != Effect::kValue));
  CHECK(!effects.BeforeAbrupt().other);
  CHECK(effects.Observable() == (expected != Effect::kValue));
  for (const auto& phase : {effects.Normal(), effects.BeforeAbrupt()}) {
    CHECK(!phase.barrier && !phase.prefetch && phase.calls == call);
    const auto storage = call ? ir::Storage::kAny : ir::Storage::kNone;
    CHECK(phase.memory.reads == storage && phase.memory.writes == storage);
  }
  if (!gate.empty()) {
    const auto disabled = arm64::Baseline(word, 0);
    CHECK(std::holds_alternative<native::Failure>(disabled));
    CHECK(std::get<native::Failure>(disabled).reason == gate);
  } else {
    CHECK(std::holds_alternative<native::Operation>(arm64::Baseline(word, 0)));
  }
  if (invalid) CHECK(std::holds_alternative<native::Failure>(decode(invalid, 0)));
  if (const auto* dir = std::getenv("ABCD_ARM64_EVIDENCE")) {
    static std::ofstream out(std::filesystem::path(dir) / "integer_effects.txt");
    out << word << ' ' << (gate.empty() ? "-" : gate) << ' ' << invalid << '\n';
    out.flush();
    CHECK(out.good());
  }
}

void Arithmetic(unsigned sf) {
  using enum Effect;
  for (unsigned opc = 0; opc < 4; ++opc) {
    const auto prefix = sf | (opc << 29);
    const auto arithmetic = opc & 1 ? kFlags : kValue;
    const auto logical = opc == 3 ? kFlags : kValue;
    Verify(prefix | 0x1a010000, arithmetic, {}, prefix | 0x1a010800);
    Verify(prefix | 0x0b210000, arithmetic, {}, prefix | 0x0b211400);
    Verify(prefix | 0x0b010400, arithmetic, {}, prefix | 0x0bc10400);
    Verify(prefix | 0x11000420, arithmetic);
    if (!(opc & 1)) {
      // Rd=31 names the stack only on non-flag-setting forms. A WSP
      // write cannot preserve the full frame address.
      for (auto code : {0x1100041fu, 0x110007ffu, 0x0b21601fu, 0x0b2163ffu})
        Verify(prefix | code, kStack, {},
               (code & 0x10000000u) ? 0 : (prefix | code | (5u << 10)));
    }
    for (auto code : {0x0a010400u, 0x0a210400u})
      Verify(prefix | code, logical, {}, (prefix & 0x7fffffffu) | code | 0x8000);
    Verify(prefix | 0x12001c20, logical, {}, prefix | 0x1200fc20);
    if (opc != 1) Verify(prefix | 0x12800020u, kValue, {}, sf | 0x32800020);
    const auto width = sf | (sf >> 9);
    if (opc != 3)
      Verify(width | (opc << 29) | 0x13001020, kValue, {},
             (width | (opc << 29) | 0x13001020) ^ (1u << 22));
    const auto select = sf | 0x1a810000 | ((opc & 2) << 29) | ((opc & 1) << 10);
    Verify(select, kValue, {}, select | 0x800);
    Verify(sf | 0x1ac16000 | (opc << 10), kValue, "requires_cssc");
    Verify(sf | 0x11c20020 | (opc << 18), kValue, "requires_cssc");
  }
  for (auto op : {0x3a41000fu, 0x7a41000fu, 0x3a40080fu, 0x7a40080fu})
    Verify(sf | op, kFlags, {}, sf | op | 16);
  const auto extract = sf | (sf >> 9) | 0x13810000;
  Verify(extract, kValue, {}, extract ^ (1u << 22));
  for (auto opcode : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u}) {
    if (opcode == 3 && !sf) continue;
    Verify(sf | 0x5ac00020 | (opcode << 10), kValue,
           opcode >= 6 ? "requires_cssc" : "", sf | 0x5ac0fc20);
  }
  for (auto opcode : {2u, 3u, 8u, 9u, 10u, 11u})
    Verify(sf | 0x1ac10000 | (opcode << 10), kValue, {}, sf | 0x1ac1fc00);
  for (auto code : {0x1b010000u, 0x1b018000u})
    Verify(sf | code, kValue, {}, sf | code | 0x00e00000);
}

void Control(unsigned sf) {
  using enum Effect;
  for (auto base : {0x34000060u, 0x35000060u}) Verify(sf | base, kBranch);
  for (unsigned relation : {0u, 1u, 2u, 3u, 6u, 7u}) {
    const auto reg = sf | 0x74010060 | (relation << 21);
    const auto imm = sf | 0x75000060 | (relation << 21);
    Verify(reg, kBranch, "requires_cmpbr", reg | 0x4000);
    Verify(imm, kBranch, "requires_cmpbr", imm | 0x4000);
    if (!sf) {
      Verify(reg | 0x8000, kBranch, "requires_cmpbr", reg | 0x80008000);
      Verify(reg | 0xc000, kBranch, "requires_cmpbr", reg | 0x8000c000);
    }
  }
}
void CheckRegisterLogic(unsigned word) {
  native::Flow flow;
  flow.leaders = 1;
  flow.calls = {1};
  auto& points = flow.graph;
  points.resize(3);
  points[0].operation = std::get<native::Operation>(arm64::Baseline(word, 0));
  auto& op = *points[0].operation;
  points[1].operation.emplace(Op::kCall, 64, 0, 0).register_target = true;
  points[2].operation.emplace(Op::kReturn, 64);
  auto target = [&] {
    return native::ProveRegisterReads(flow, arm64::kRegisters, native::CallDomain{0, true})
        .At(1, native::RegisterFacts::Purpose::kCallTarget);
  };
  const auto expected = op.op == Op::kXor ? 0 : op.bits == 32 ? UINT32_MAX : UINT64_MAX;
  CHECK(target() == expected);
  // A following 64-bit add distinguishes a zero-extended W result
  // from an all-ones X result, including wraparound.
  auto chain = points;
  auto& add = chain[1].operation.emplace(Op::kAdd, 64, 0, 0);
  add.immediate = true;
  add.value = 1;
  CHECK(native::PlanScalarLocals(chain, arm64::kRegisters, {6, 0}).constant_result ==
        expected + 1);
  auto linear = points;
  linear.erase(linear.begin() + 1);
  auto plan = [&] {
    linear.front().operation = op;
    return native::PlanScalarLocals(linear, arm64::kRegisters, {6, 0});
  };
  const auto direct = plan();
  CHECK(direct.constant_result == expected && !direct.interface_facts.inputs);
  op.right = 2;
  CHECK(!target() && !plan().constant_result);
  op.right = op.left;
  op.distance = 1;
  CHECK(!target() && !plan().constant_result);
  op.distance = 0;
  op.right_extension.width = 8;
  CHECK(!target() && !plan().constant_result);
  op.right_extension.width = 0;
  op.immediate = true;
  op.value = 3;
  CHECK(!target() && !plan().constant_result);
}

// Two paths independently compute the second address. The branch does
// not set flags, so both alternatives of the later select remain feasible.
void CheckFrameSelect(unsigned word) {
  using Purpose = native::RegisterFacts::Purpose;
  native::Flow flow;
  flow.leaders = 4;
  flow.derives_stack = true;
  flow.address_bases = flow.address_definitions = 1u << 3;
  flow.calls = {8};
  auto& p = flow.graph;
  p.resize(10);
  auto address = [](unsigned code) {
    return std::get<native::Operation>(arm64::Baseline(code, 0));
  };
  p[0].operation = address(0x910083e1u);  // ADD X1, SP, #32
  p[1].operation.emplace(Op::kZero, 64, 0, 0);
  p[1].target = 4;
  p[2].leader = 1;
  p[2].operation = address(word);
  p[3].operation.emplace(Op::kBranch, 64);
  p[3].target = 5;
  p[4].leader = 2;
  p[4].operation = address(word);
  p[5].leader = 3;
  auto& select = p[5].operation.emplace(Op::kSelectIncrement, 64, 3, 1, 2);
  select.condition = 0;
  p[6].operation.emplace(Op::kNop, 64);
  p[7].operation = address(0xf9400064u);  // LDR X4, [X3]
  p[8].operation.emplace(Op::kCall, 64, 0, 3).register_target = true;
  p[9].operation.emplace(Op::kReturn, 64);
  auto reads = [&] {
    return native::ProveRegisterReads(flow, arm64::kRegisters, native::CallDomain{0, true});
  };
  auto base = [&] { return reads().At(7, Purpose::kFrameBase); };
  auto target = [&] { return reads().At(8, Purpose::kCallTarget); };
  CHECK(base() == 32);
  CHECK(!target());
  p[4].operation = address(0x910083e2u);  // Only one path now adds 32.
  CHECK(!base());
  p[2].operation = p[4].operation;
  CHECK(!base());  // The false arm would select SP + 33.
  select.op = Op::kSelect;
  CHECK(base() == 32);
  select.bits = 32;
  CHECK(!base());
  select.bits = 64;
  select.op = Op::kSelectNegate;
  CHECK(!base());
  select.op = Op::kSelect;
  p[2].operation.emplace(Op::kConstant, 64, 2).value = 32;
  p[4].operation = p[2].operation;
  CHECK(!base() && !target());

  // SBCS of equal addresses gives either zero or -1. V is clear for
  // both carry inputs, but neither Z nor the numeric result is fixed.
  p[2].operation = p[4].operation = address(0x910083e2u);
  auto& subtract = p[5].operation.emplace(Op::kSubCarry, 64, 3, 1, 2);
  subtract.flags = true;
  CHECK(!target());
  p[6].operation.emplace(Op::kSelectIncrement, 64, 3, 31, 31).condition = 6;
  CHECK(target() == 1);
  p[6].operation->condition = 0;
  CHECK(!target());
  p[6].operation->condition = 6;
  subtract.bits = 32;
  CHECK(target() == 1);
  subtract.bits = 64;
  p[4].operation = address(word);
  CHECK(!target());
  // Equal offsets on distinct entry inputs do not establish equality.
  p[0].operation.emplace(Op::kNop, 64);
  p[2].operation.emplace(Op::kNop, 64);
  p[4].operation.emplace(Op::kNop, 64);
  CHECK(!target());
}

// Reach the indirect call only through the indicated flag condition.
// A negative low field is never zero and a zero field is never negative.
// Carry survives SETF, while overflow can vary on either path.
void CheckFieldConditions(unsigned word) {
  const auto decoder = arm64::SelectDecoder("arm64+flagm").value();
  native::Flow flow;
  flow.leaders = 3;
  flow.calls = {7};
  auto& p = flow.graph;
  p.resize(9);
  p[0].operation.emplace(Op::kConstant, 64, 4).value = 64;
  p[1].operation.emplace(Op::kConstant, 64, 5).value = 128;
  auto& prior = p[2].operation.emplace(Op::kWriteFlags, 64, 31, 2);
  prior.flags = true;
  p[3].operation = std::get<native::Operation>(decoder(word, 0));
  auto& branch = p[4].operation.emplace(Op::kConditional, 64);
  p[4].target = 6;
  p[5].leader = 1;
  p[5].operation.emplace(Op::kReturn, 64);
  p[6].leader = 2;
  auto& select = p[6].operation.emplace(Op::kSelect, 64, 3, 4, 5);
  p[7].operation.emplace(Op::kCall, 64, 0, 3).register_target = true;
  p[8].operation.emplace(Op::kReturn, 64);
  auto target = [&](unsigned edge, unsigned test) {
    branch.condition = edge;
    select.condition = test;
    return native::ProveRegisterReads(flow, arm64::kRegisters, native::CallDomain{0, true})
        .At(7, native::RegisterFacts::Purpose::kCallTarget);
  };
  CHECK(target(4, 0) == 128);  // MI implies NE.
  CHECK(target(0, 5) == 64);   // EQ implies PL.
  CHECK(!target(5, 0) && !target(1, 4));
  CHECK(!target(4, 6) && !target(0, 6));
  CHECK(!target(4, 2));
  prior.left = 31;
  CHECK(target(4, 2) == 128);
  // RMIF can write N and Z independently, including setting both.
  p[3].operation = std::get<native::Operation>(decoder(0xba00042fu, 0));
  CHECK(!target(4, 0) && !target(0, 5));
  // Two unconstrained operands retain arithmetic correlations on the
  // taken edge. Subtraction is addition of the complement with carry in.
  prior.left = 2;
  for (unsigned bits : {32u, 64u}) {
    for (auto kind : {Op::kAdd, Op::kSub, Op::kAddCarry, Op::kSubCarry}) {
      p[3].operation.emplace(kind, bits, 3, 0, 1).flags = true;
      CHECK(target(4, 0) == 128);
      CHECK(target(0, 5) == 64);
      CHECK(!target(4, 2));
      if (kind == Op::kSub) {
        CHECK(target(0, 2) == 64 && target(0, 6) == 128);
      } else {
        CHECK(!target(0, 2) && !target(0, 6));
      }
    }
    // Doubling correlates unsigned carry with signed comparison even
    // when the incoming carry is unknown. Neither sign alone is fixed.
    for (auto kind : {Op::kAdd, Op::kAddCarry}) {
      auto& sum = p[3].operation.emplace(kind, bits, 3, 0, 0);
      sum.flags = true;
      CHECK(target(2, 11) == 64 && target(3, 10) == 64);
      CHECK(!target(2, 4) && !target(3, 4));
      sum.right = 1;
      CHECK(!target(3, 10));
    }
    auto& shifted = p[3].operation.emplace(Op::kAdd, bits, 3, 0, 0);
    shifted.flags = true;
    shifted.distance = 1;
    CHECK(!target(3, 10));
    shifted.distance = 0;
    shifted.right_extension.width = 8;
    CHECK(!target(3, 10));

    auto& conditional = p[3].operation.emplace(Op::kCompareAdd, bits, 31, 0, 0);
    conditional.flags = true;
    conditional.condition = 0;
    conditional.fallback_flags = 0;
    CHECK(target(3, 10) == 64);
    conditional.fallback_flags = 8;  // A skipped compare can set N with C and V clear.
    CHECK(!target(3, 10));

    for (auto kind : {Op::kCompareSub, Op::kCompareAdd}) {
      auto& compare = p[3].operation.emplace(kind, bits, 31, 0, 1);
      compare.flags = true;
      compare.condition = 0;
      compare.fallback_flags = 12;  // N and Z may both hold on a skipped compare.
      CHECK(!target(4, 0) && !target(0, 5));
      compare.fallback_flags = 0;
      CHECK(target(4, 0) == 128 && target(0, 5) == 64);
    }
  }
}
// Enumerate concrete addresses independently of the two range projections.
// Include unknown sign bits and high bits discarded by scaling or W reads.
void CheckIndexOffsets() {
  using native::AddressProjection;
  using U = std::uint64_t;
  using S = std::int64_t;
  for (unsigned width : {32u, 64u}) for (bool sign : {false, true}) {
    for (unsigned shift = 0; shift <= 4; ++shift) {
      const unsigned word = width * 16 + sign * 8 + shift;
      for (U unknown : {U{0}, U{5}, U{0x80000007}, U{0x100000000}, U{0xf000000000000005},
                        U{0xe000000000000000}}) {
        for (U seed : {U{0}, U{0x89abcdef01234567}, U{UINT64_MAX}}) {
          std::array<std::pair<S, S>, 2> bounds{};
          unsigned count = 0;
          bool exact = false;
          const ir::KnownBits bits{~unknown, seed & ~unknown};
          CHECK(AddressProjection::CheckIndexOffsets(bits, width, sign, shift, [&](S low, S high, bool single) {
            CHECK(count < bounds.size() && low <= high);
            bounds[count++] = std::make_pair(low, high);
            exact = single;
            return true;
          }));
          S minimum = INT64_MAX, maximum = INT64_MIN;
          for (U choice = unknown;; choice = (choice - 1) & unknown) {
            U value = bits.value | choice;
            if (width == 32) {
              const auto narrow = static_cast<std::uint32_t>(value);
              value = sign ? static_cast<U>(std::bit_cast<std::int32_t>(narrow)) : narrow;
            }
            const auto offset = std::bit_cast<S>(value * (U{1} << shift));
            minimum = std::min(minimum, offset);
            maximum = std::max(maximum, offset);
            bool covered = false;
            for (unsigned i = 0; i < count; ++i)
              covered |= bounds[i].first <= offset && offset <= bounds[i].second;
            CHECK(covered);
            if (!choice) break;
          }
          CHECK(exact == (minimum == maximum));
          CHECK(count == (exact ? 1u : 2u));
          for (unsigned i = 0; i < count; ++i)
            CHECK(bounds[i].first >= minimum && bounds[i].second <= maximum);
        }
      }
    }
  }
}
}  // namespace

int main() {
  CheckIndexOffsets();
  // Shifted add, signed extraction and insertion read only integer
  // operands. ADC, CSEL and MRS NZCV also need a specific flag version.
  const auto check_writer = [](unsigned word, bool pure, bool writes_flags = false) {
    const auto decoded = arm64::Baseline(word, 0);
    CHECK(std::holds_alternative<native::Operation>(decoded));
    const auto& op = std::get<native::Operation>(decoded);
    CHECK(native::PureScalarWriter(op, arm64::kRegisters) == pure);
    CHECK(native::ScalarIntegerResult(op, arm64::kRegisters) == (pure || writes_flags));
  };
  for (auto word : {0x8b0a0d24u, 0x93455505u, 0xf2a00022u}) check_writer(word, true);
  for (auto word : {0x9a090102u, 0x9a890102u, 0xd53b4202u}) check_writer(word, false);
  check_writer(0xab0a0d24u, false, true);  // ADDS with a shifted input.
  check_writer(0xab0a0d3fu, false);       // CMN has no register result.
  for (unsigned word : {0x72a00022u, 0xf2e00022u}) {
    auto insert = std::get<native::Operation>(arm64::Baseline(word, 0));
    CHECK(insert.op == Op::kInsert && native::PureScalarWriter(insert, arm64::kRegisters));
    insert.value |= 1;
    CHECK(!native::PureScalarWriter(insert, arm64::kRegisters));
    insert.value = 0;
    ++insert.distance;
    CHECK(!native::PureScalarWriter(insert, arm64::kRegisters));
  }
  CheckFrameSelect(0x91007fe2u);  // ADD X2, SP, #31
  CheckFieldConditions(0x3a00082du);
  CheckFieldConditions(0x3a00482du);
  using enum Effect;
  for (auto sf : {0u, 0x80000000u}) {
    // EOR, ORN and EON with both inputs reading register 1.
    for (auto code : {0x4a010020u, 0x2a210020u, 0x4a210020u})
      CheckRegisterLogic(sf | code);
    Arithmetic(sf);
    Control(sf);
  }
  for (auto base : {0x10000000u, 0x90000000u}) Verify(base, kValue);
  for (auto code : {0x9b210000u, 0x9b218000u, 0x9ba10000u, 0x9ba18000u,
                    0x9b417c00u, 0x9bc17c00u})
    Verify(code, kValue, {}, code ^ 0x80000000);
  for (unsigned i = 0; i < 8; ++i) {
    const auto crc = 0x1ac14000 | (i << 10) | ((i % 4 == 3) ? 0x80000000u : 0u);
    Verify(crc, kValue, "requires_crc", crc ^ 0x80000000);
  }
  Verify(0x9ac01400, kValue, "requires_mte");
  Verify(0x9ac10000, kValue, "requires_mte");
  Verify(0xbac10000, kFlags, "requires_mte");
  for (auto code : {0xba1f87efu, 0x3a00080du, 0x3a00482du, 0xd500401fu})
    Verify(code, kFlags, "requires_flagm");
  for (auto code : {0xd500403fu, 0xd500405fu}) Verify(code, kFlags, "requires_flagm2");
  for (auto code : {0x36000060u, 0x37000060u}) Verify(code, kBranch);
  Verify(0x54000060, kBranch);
  Verify(0x54000070, kBranch, "requires_hbc");
  for (auto cond : {14u, 15u}) {
    Verify(0x54000060 | cond, kJump);
    Verify(0x54000070 | cond, kJump, "requires_hbc");
  }
  Verify(0xd61f0100, kJump, {}, 0xd61f0101);
  Verify(0xd63f0120, kCall, {}, 0xd63f0121);
  Verify(0xd65f03c0, kReturn, {}, 0xd65f03c1);
  Verify(0x14000003, kJump);
  Verify(0x9400000c, kCall);
}
