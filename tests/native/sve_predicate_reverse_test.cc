// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_unary.h"

namespace {
using namespace sve_predicate_unary;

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

void CheckAggregation(const Json& profiles, const Json& observations) {
  Json report{{"release", "2026-03"}, {"sha256", sve_coverage::inventory}};
  auto& row = report["forms"]["rev_p_p_"];
  row = {{"group", "sve"}, {"features", "FEAT_SVE || FEAT_SME"}, {"revision", "example"},
         {"status", "unverified"}, {"evidence", Json::object()},
         {"gaps", {"decode", "lift", "effects", "output", "negative", "execution",
                   "feature_gate", "runtime_state"}}};
  for (const string axis : {"group", "revision", "features"})
    report["groups"][axis + "=" + row.at(axis).get<string>()] =
        {{"forms", 3}, {"partial", 1}, {"unverified", 2}, {"execution", 1}};
  auto apply = [&] {
    sve_coverage::Extend(report, "rev_p_p_", "native_sve_predicate_reverse_test", profiles, observations);
  };
  auto reject = [&] {
    const auto before = report;
    try { apply(); } catch (const std::runtime_error&) {
      Require(before == report, "rejected input changed coverage");
      return;
    }
    throw std::runtime_error("invalid matrix accepted");
  };
  report["sha256"] = "other";
  reject();
  report["sha256"] = sve_coverage::inventory;
  apply();
  Require(row.at("status") == "partial" && row.at("gaps") == Json::array({"runtime_state"}),
          "sampled execution must not certify all runtime states");
  for (const auto& bucket : report.at("groups"))
    Require(bucket.at("forms") == 3 && bucket.at("partial") == 2 && bucket.at("unverified") == 1 &&
                bucket.at("execution") == 2 && bucket.at("profile_checks") == profiles.size() &&
                bucket.at("observed/linux-user/max/le") == 1 && bucket.at("observed/linux-user/max/be") == 1,
            "one form must contribute only once per runtime and axis");
  reject();
}

void Check(const Target& target, const std::filesystem::path& base, const std::filesystem::path& output) {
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
  auto observations = Execute(target, "sve_predicate_reverse", probes, Reference, Proofs);
  if (!target.big) return;
  auto profiles = Profiles(abcd::native::Op::kScalablePredicateReverse, 0x05344000u, 4,
                           {0x05344010u, 0x05344200u, 0x05344400u, 0x05354000u});
  Require(observations.size() == 1024 && profiles.size() == 3072, "REV P coverage");
  CheckAggregation(profiles, observations);
  if (!base.empty()) {
    std::ifstream input(base);
    auto report = Json::parse(input);
    sve_coverage::Extend(report, "rev_p_p_", "native_sve_predicate_reverse_test",
                         std::move(profiles), std::move(observations));
    cli_fixture::WriteEvidenceFile(output, report.dump());
  }
}
}  // namespace

int main(int argc, char** argv) try {
  return sve_predicate_unary::Run(argc, argv, Check);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
