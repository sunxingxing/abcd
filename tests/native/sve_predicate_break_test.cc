// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_write_fixture.h"
#include "abcd/arm64/decode.h"

namespace {
using namespace sve_predicate_write;
using sve_predicate_guest::Function;

struct Break {
  bool before, merge, flags;
  auto operator<=>(const Break&) const = default;
};

constexpr auto inputs = [] {
  Mask late{}, sparse{};
  late[1] = 0x80;
  sparse[0] = 1;
  sparse[15] = 0x40;
  return Inputs<4>{{{Fill(0), Fill(255), Fill(0xa5), {}},
                    {Fill(255), Fill(0), Fill(0x45), {}},
                    {Fill(0x55), Fill(0xf2), Fill(0xab), {}},
                    {Fill(0xac), late, Fill(0x52), {}},
                    {Fill(0x62), sparse, Fill(0xff), {}}}};
}();

std::vector<Probe<4, Break>> Probes() {
  std::vector<Probe<4, Break>> probes;
  for (bool before : {false, true}) {
    for (unsigned mode : {0u, 1u, 2u}) {
      const bool merge = mode == 1, flags = mode == 2;
      const string mnemonic = string(before ? "brkb" : "brka") + (flags ? "s" : "");
      Assignments<3>([&](const Registers<3>& regs) {
        const auto [g, n, d] = regs;
        const auto word = 0x25104000u | (before << 23) | (flags << 22) |
                          (g << 10) | (n << 5) | (merge << 4) | d;
        const auto code = mnemonic + " p" + to_string(d) + ".b,p" + to_string(g) +
                          (merge ? "/m,p" : "/z,p") + to_string(n) + ".b";
        // A zeroing operation has only two input registers.
        probes.push_back({"probe_" + to_string(word), code, word, {before, merge, flags},
                          {g, n, merge ? d : g, d}});
      });
    }
  }
  Require(probes.size() == 6 * 5 * 16, "predicate break inventory");
  return probes;
}

string Reference(unsigned bits, Break op, const Registers<4>& shape, const Input<4>& input) {
  const auto& mask = input[shape[0]];
  const auto& source = input[shape[1]];
  Mask result = op.merge ? input[shape[2]] : Mask{};
  std::vector<unsigned> active;
  for (unsigned bit = 0; bit < bits / 8; ++bit)
    if (mask[bit / 8] & (1u << (bit % 8))) active.push_back(bit);
  auto stop = std::ranges::find_if(active, [&](unsigned bit) {
    return source[bit / 8] & (1u << (bit % 8));
  });
  if (!op.before && stop != active.end()) ++stop;
  for (auto it = active.begin(); it != active.end(); ++it) {
    const auto flag = 1u << (*it % 8);
    if (it < stop) result[*it / 8] |= flag;
    else result[*it / 8] &= ~flag;
  }
  unsigned flags = 9;
  if (op.flags) {
    flags = stop == active.begin() ? 4 : 8;
    if (active.empty() || stop != active.end()) flags |= 2;
  }
  string bytes(reinterpret_cast<const char*>(result.data()), bits / 64);
  bytes += static_cast<char>(flags);
  bytes += '\0';
  return bytes;
}

void DecodeForms() {
  using namespace abcd;
  const auto enabled = arm64::SelectDecoder("arm64+sve").value();
  const auto baseline = arm64::SelectDecoder("arm64").value();
  for (unsigned form = 0; form < 8; ++form) {
    const bool before = form & 4, flags = form & 2, merge = form & 1;
    for (unsigned regs = 0; regs < 4096; ++regs) {
      const unsigned g = regs >> 8, n = (regs >> 4) & 15, d = regs & 15;
      const auto word = 0x25104000u | ((form >> 1) << 22) | (g << 10) | (n << 5) | (merge << 4) | d;
      const auto decoded = enabled(word, 0);
      if (flags && merge) {
        Require(std::get<native::Failure>(decoded).reason == "unknown_encoding", "reserved merge");
        continue;
      }
      Require(std::get<native::Failure>(baseline(word, 0)).reason == "requires_sve", "feature gate");
      const auto& op = std::get<native::Operation>(decoded);
      const auto effect = native::ProjectEffects(op);
      Require(op.op == (before ? native::Op::kScalableBreakBefore : native::Op::kScalableBreakAfter) &&
              op.dst == d && op.left == g && op.right == n && op.flags == flags &&
              op.merge_inactive == merge && op.element_bits == 8 && !op.HasFixedDataResult() &&
              op.left_view == native::RegisterView::kScalablePredicate &&
              op.data_view == native::RegisterView::kScalablePredicate &&
              effect.Normal().other == flags && !effect.BeforeAbrupt().other &&
              op.ReadsScalablePredicates() && effect.Observable() && effect.abrupt == ir::Completion::kMayFault &&
              effect.Normal().reads_execution_state && !effect.Normal().memory.Accesses() &&
              effect.BeforeAbrupt().reads_execution_state && !effect.BeforeAbrupt().memory.Accesses(),
              "predicate break operands or effects");
    }
  }
}

void Proofs(const Target& target) {
  const auto program = Function("leaf", ".Lleaf: ret") +
      Function("vector_target", "str x30,[sp,#-16]!\nadr x8,.Lleaf\nfmov d0,x8\nbrka p0.b,p8/m,p0.b\n"
                                "fmov x9,d0\nblr x9\nldr x30,[sp],#16\nret") +
      Function("gpr_target", "adr x8,1f\nbrkbs p8.b,p8/z,p4.b\nbr x8\n1: ret");
  Proof(target, "breaks", program, 0, {{"leaf", ""}, {"vector_target", ""}, {"gpr_target", ""}});
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4, "usage: native_sve_predicate_break_test abcd host_cxx include_dir");
  DecodeForms();
  return sve_predicate_guest::RunSuite(argv[1], argv[2], argv[3], [](const Target& target) {
    CheckWrites(target, "sve_predicate_break", Probes(), inputs, Reference, Proofs);
  });
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
