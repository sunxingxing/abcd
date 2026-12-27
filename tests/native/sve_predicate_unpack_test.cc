// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_unary.h"

namespace {
using namespace sve_predicate_unary;

string Reference(unsigned bits, unsigned high, const Registers<2>&, const Input<2>& input) {
  string result(bits / 64, '\0');
  const unsigned count = bits / 16;
  for (unsigned i = 0; i < count; ++i) {
    const auto from = high * count + i;
    if (input[0][from / 8] & (1u << (from % 8)))
      result[i / 4] |= static_cast<char>(1u << (2 * (i % 4)));
  }
  result += '\x09';
  result += '\0';
  return result;
}

void Proofs(const Target& target) {
  using sve_predicate_guest::Function;
  const auto program = Function("leaf", ".Lleaf: ret") +
      Function("vector_target", "str x30,[sp,#-16]!\nadr x8,.Lleaf\nfmov d0,x8\n"
                                "punpkhi p0.h,p8.b\nfmov x9,d0\nblr x9\nldr x30,[sp],#16\nret") +
      Function("gpr_target", "adr x8,1f\npunpklo p8.h,p8.b\nbr x8\n1: ret");
  Proof(target, "proof_unpack", program, 0, {{"leaf", ""}, {"vector_target", ""}, {"gpr_target", ""}});
}

void Check(const Target& target, const std::filesystem::path& base, const std::filesystem::path& output) {
  std::vector<Case> probes;
  for (unsigned high : {0u, 1u}) {
    const string mnemonic = high ? "punpkhi" : "punpklo";
    Assignments<2>([&](const Registers<2>& regs) {
      const auto [pn, pd] = regs;
      const auto word = 0x05304000u | (high << 16) | (pn << 5) | pd;
      const auto name = mnemonic + "_" + to_string(pn) + "_" + to_string(pd);
      const auto instruction = mnemonic + " p" + to_string(pd) + ".h,p" + to_string(pn) + ".b";
      probes.push_back({name, instruction, word, high, regs});
    });
  }
  Require(probes.size() == 64, "predicate unpack inventory");
  auto observations = Execute(target, "sve_predicate_unpack", probes, Reference, Proofs);
  if (!target.big) return;
  Json report;
  if (!base.empty()) {
    std::ifstream input(base);
    report = Json::parse(input);
  }
  for (unsigned high : {0u, 1u}) {
    const auto form = 0x05304000u | (high << 16);
    auto profiles = Profiles(abcd::native::Op::kScalablePredicateUnpack, form, 1,
                             {form | 16, form | 512, form | 1024, form | (1u << 22)});
    Json sites = Json::array();
    for (const auto& row : observations)
      if ((row.at("word").get<unsigned>() & 0xfffffe10u) == form) sites.push_back(row);
    Require(sites.size() == 256 && profiles.size() == 768, "PUNPK coverage");
    if (!base.empty())
      sve_coverage::Extend(report, high ? "punpkhi_p_p_" : "punpklo_p_p_",
                           "native_sve_predicate_unpack_test", std::move(profiles), std::move(sites));
  }
  if (!base.empty()) cli_fixture::WriteEvidenceFile(output, report.dump());
}
}  // namespace

int main(int argc, char** argv) try {
  return sve_predicate_unary::Run(argc, argv, Check);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
