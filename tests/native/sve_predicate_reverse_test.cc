// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_write_fixture.h"
#include "sve_coverage.h"
#include "abcd/arm64/decode.h"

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

Json Profiles() {
  using namespace abcd;
  Json profiles = Json::array();
  for (const string profile : {"arm64", "arm64+sve",
       "arm64+cmpbr+cpa+crc+cssc+d128+flagm2+gcs+hbc+lor+ls64-accdata+lscp+lse128+lsui+mops+mte2+pauth-lr+pcdphint+rcpc3+rprfm+the+sve"}) {
    const auto decoder = arm64::SelectDecoder(profile);
    Require(decoder.has_value(), profile);
    const bool enabled = profile != "arm64";
    for (unsigned size = 0; size < 4; ++size) {
      for (unsigned pair = 0; pair < 256; ++pair) {
        const auto pd = pair & 15, pn = pair >> 4;
        const auto word = 0x05344000u | (size << 22) | (pn << 5) | pd;
        auto decoded = (*decoder)(word, 0);
        if (enabled) {
          const auto& op = std::get<native::Operation>(decoded);
          const auto effect = native::ProjectEffects(op);
          Require(op.op == native::Op::kScalablePredicateReverse && op.left == pn && op.dst == pd &&
                      op.element_bits == (8u << size) && !op.flags && !op.HasFixedDataResult() &&
                      effect.Observable() && effect.abrupt == ir::Completion::kMayFault &&
                      effect.Normal().reads_execution_state && !effect.Normal().memory.Accesses() &&
                      effect.BeforeAbrupt().reads_execution_state && !effect.BeforeAbrupt().memory.Accesses(),
                  "incorrect REV P operation or effect");
        } else {
          Require(std::get<native::Failure>(decoded).reason == "requires_sve", "SVE gate");
        }
        profiles.push_back({{"word", word}, {"profile", profile},
                            {"outcome", enabled ? "accepted" : "requires_sve"}});
      }
    }
    for (auto word : {0x05344010u, 0x05344200u, 0x05344400u, 0x05354000u}) {
      auto decoded = (*decoder)(word, 0);
      const auto* op = std::get_if<native::Operation>(&decoded);
      Require(!op || op->op != native::Op::kScalablePredicateReverse, "adjacent opcode accepted");
    }
  }
  return profiles;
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
  auto tools = target.tools;
  if (tools.evidence.empty()) tools.evidence = std::filesystem::current_path();
  const string stem = "sve_predicate_reverse";
  CheckWrites(Target{tools, target.big}, stem, probes, inputs, Reference, Proofs);
  if (!target.big) return;
  string bytes;
  for (const auto& group : inputs)
    for (const auto& mask : group) bytes.append(reinterpret_cast<const char*>(mask.data()), mask.size());
  auto observations = sve_coverage::Observations(tools.evidence, stem, probes, bytes, inputs.size());
  auto profiles = Profiles();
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
  cli_fixture::Require(argc == 4 || argc == 6,
      "usage: native_sve_predicate_reverse_test abcd host_cxx include_dir [base.json output.json]");
  namespace fs = std::filesystem;
  const auto base = argc == 6 ? fs::absolute(argv[4]) : fs::path{};
  const auto output = argc == 6 ? fs::absolute(argv[5]) : fs::path{};
  return sve_predicate_guest::RunSuite(argv[1], argv[2], argv[3],
      [&](const auto& target) { Check(target, base, output); });
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
