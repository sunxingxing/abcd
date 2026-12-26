// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_write_fixture.h"

namespace {
using namespace sve_predicate_write;

enum class Kind { And, Bic, Eor, Select, Orr, Orn, Nor, Nand };

struct Logic {
  Kind kind;
  bool flags;
  auto operator<=>(const Logic&) const = default;
};
using Case = Probe<4, Logic>;

constexpr auto inputs = [] {
  Mask first{}, mask{}, left{}, right{};
  first[0] = 1;
  for (unsigned i = 0; i < mask.size(); ++i) {
    mask[i] = static_cast<std::uint8_t>(37 * i + 73);
    left[i] = static_cast<std::uint8_t>(17 * i + 17);
    right[i] = static_cast<std::uint8_t>(63 * i + 239);
  }
  return Inputs<4>{{{Fill(0), Fill(0xcc), Fill(0xaa), Fill(0x5a)},
                    {Fill(255), Fill(255), Fill(0), Fill(0xa5)},
                    {Fill(0xf0), Fill(0xcc), Fill(0xaa), Fill(0x23)},
                    {Fill(0x91), first, Fill(0x80), Fill(0xcb)},
                    {mask, left, right, Fill(0xfc)}}};
}();

std::vector<Case> Probes() {
  struct Form {
    std::uint32_t base;
    string_view mnemonic;
    Kind kind;
  };
  constexpr Form forms[]{
      {0x25004000, "and", Kind::And}, {0x25004010, "bic", Kind::Bic},
      {0x25004200, "eor", Kind::Eor}, {0x25004210, "sel", Kind::Select},
      {0x25804000, "orr", Kind::Orr}, {0x25804010, "orn", Kind::Orn},
      {0x25804200, "nor", Kind::Nor}, {0x25804210, "nand", Kind::Nand}};
  std::vector<Case> probes;
  for (const auto& form : forms) {
    for (bool flags : {false, true}) {
      if (form.kind == Kind::Select && flags) continue;
      const auto mnemonic = string(form.mnemonic) + (flags ? "s" : "");
      Assignments<4>([&](const Registers<4>& regs) {
        const auto [pg, pn, pm, pd] = regs;
        const auto mask = "p" + to_string(pg) + (form.kind == Kind::Select ? "" : "/z");
        const auto word = form.base | (unsigned(flags) << 22) | (pm << 16) | (pg << 10) | (pn << 5) | pd;
        const auto name = mnemonic + "_" + to_string(pg) + "_" + to_string(pn) + "_" + to_string(pm) + "_" + to_string(pd);
        const auto instruction = mnemonic + " p" + to_string(pd) + ".b," + mask + ",p" +
                                 to_string(pn) + ".b,p" + to_string(pm) + ".b";
        probes.push_back({name, instruction, word, {form.kind, flags}, regs});
      });
    }
  }
  Require(probes.size() == 15 * 15 * 16, "predicate logic inventory");
  return probes;
}

bool Apply(Kind kind, bool left, bool right) {
  switch (kind) {
    case Kind::And: return left && right;
    case Kind::Bic: return left && !right;
    case Kind::Eor: return left != right;
    case Kind::Select: return left;
    case Kind::Orr: return left || right;
    case Kind::Orn: return left || !right;
    case Kind::Nor: return !(left || right);
    case Kind::Nand: return !(left && right);
  }
  throw std::logic_error("unknown predicate operation");
}

string Reference(unsigned bits, Logic op, const Registers<4>& shape, const Input<4>& input) {
  string result(bits / 64, '\0');
  bool seen = false, negative = false, zero = true, carry = true;
  for (unsigned i = 0; i < bits / 8; ++i) {
    const unsigned bit = 1u << (i % 8);
    auto active = [&](unsigned role) { return (input[shape[role]][i / 8] & bit) != 0; };
    const bool governed = active(0);
    const bool value = governed ? Apply(op.kind, active(1), active(2)) : op.kind == Kind::Select && active(2);
    if (governed) {
      if (!seen) negative = value;
      seen = true;
      zero &= !value;
      carry = !value;
    }
    if (value) result[i / 8] = static_cast<char>(static_cast<unsigned char>(result[i / 8]) | bit);
  }
  result += static_cast<char>(op.flags ? 8 * negative + 4 * zero + 2 * carry : 9);
  result += '\0';
  return result;
}

void Proofs(const Target& target) {
  using sve_predicate_guest::Function;
  auto guarded = [](const string& op) {
    return "str x30,[sp,#-16]!\nadr x8,.Lcallee\ncmp xzr,xzr\n" + op +
           " p8.b,p8/z,p9.b,p10.b\ncsel x8,x8,x0,eq\nblr x8\nldr x30,[sp],#16\nret";
  };
  const auto program = Function("leaf", ".Lcallee: ret") + Function("flags_kept", guarded("and")) +
                       Function("flags_killed", guarded("ands"));
  Proof(target, "proof_logic", program, 3,
        {{"leaf", ""}, {"flags_kept", ""}, {"flags_killed", "unproven_register_target"}});
}

void Check(const Target& target) {
  CheckWrites(target, "sve_predicate_logic", Probes(), inputs, Reference, Proofs);
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4, "usage: native_sve_predicate_logic_test abcd host_cxx include_dir");
  return sve_predicate_guest::RunSuite(argv[1], argv[2], argv[3], Check);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
