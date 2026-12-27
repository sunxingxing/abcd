// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_write_fixture.h"

namespace {
using namespace sve_predicate_write;
using Case = Probe<2, unsigned>;

// Check each bit independently, including non-governing bits within a group.
string Reference(unsigned bits, unsigned width, const Registers<2>&, const Input<2>& input) {
  string result(bits / 64, '\0');
  const auto group = width / 8;
  for (unsigned bit = 0; bit < bits / 8; ++bit) {
    if (!(input[0][bit / 8] & (1u << (bit % 8)))) continue;
    const auto to = bits / 8 - group - (bit / group) * group + bit % group;
    result[to / 8] = static_cast<char>(static_cast<unsigned char>(result[to / 8]) | (1u << (to % 8)));
  }
  result += '\x09';
  result += '\0';
  return result;
}

void Proofs(const Target& target) {
  using sve_predicate_guest::Function;
  const auto program = Function("leaf", ".Lleaf: ret") +
      Function("vector_target", "str x30,[sp,#-16]!\nadr x8,.Lleaf\nfmov d0,x8\n"
                                "rev p0.h,p8.h\nfmov x9,d0\nblr x9\nldr x30,[sp],#16\nret") +
      Function("gpr_target", "adr x8,1f\nrev p8.d,p8.d\nbr x8\n1: ret");
  Proof(target, "proof_reverse", program, 0, {{"leaf", ""}, {"vector_target", ""}, {"gpr_target", ""}});
}

void Check(const Target& target) {
  Mask pattern{}, edge{};
  for (unsigned i = 0; i < pattern.size(); ++i)
    pattern[i] = static_cast<std::uint8_t>(i * 53 + 37);
  edge[0] = 0x81;
  edge.back() = 0x42;
  const Inputs<2> inputs{{{Fill(0), Fill(255)}, {Fill(255), Fill(0)}, {edge, Fill(0xa5)},
                           {pattern, Fill(0x68)}, {Fill(0x96), Fill(0xff)}}};
  std::vector<Case> probes;
  for (unsigned size = 0; size < 4; ++size) {
    const char suffix = "bhsd"[size];
    Assignments<2>([&](const Registers<2>& regs) {
      const auto [pn, pd] = regs;
      const auto word = 0x05344000u | (size << 22) | (pn << 5) | pd;
      const auto name = string("rev_") + suffix + "_" + to_string(pn) + "_" + to_string(pd);
      const auto instruction = "rev p" + to_string(pd) + "." + suffix + ",p" + to_string(pn) + "." + suffix;
      probes.push_back({name, instruction, word, 8u << size, regs});
    });
  }
  Require(probes.size() == 128, "predicate reverse inventory");
  CheckWrites(target, "sve_predicate_reverse", probes, inputs, Reference, Proofs);
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4, "usage: native_sve_predicate_reverse_test abcd host_cxx include_dir");
  return sve_predicate_guest::RunSuite(argv[1], argv[2], argv[3], Check);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
