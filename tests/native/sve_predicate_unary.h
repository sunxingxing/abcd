// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "sve_predicate_write_fixture.h"
#include "sve_coverage.h"
#include "abcd/arm64/decode.h"

namespace sve_predicate_unary {
using namespace sve_predicate_write;
using Case = Probe<2, unsigned>;

inline Json Profiles(abcd::native::Op kind, unsigned base, unsigned sizes,
                     std::initializer_list<unsigned> adjacent) {
  using namespace abcd;
  const bool unpack = kind == native::Op::kScalablePredicateUnpack;
  const bool upper = unpack && (base & (1u << 16));
  Json profiles = Json::array();
  for (const string profile : {"arm64", "arm64+sve",
       "arm64+cmpbr+cpa+crc+cssc+d128+flagm2+gcs+hbc+lor+ls64-accdata+lscp+lse128+lsui+mops+mte2+pauth-lr+pcdphint+rcpc3+rprfm+the+sve"}) {
    const auto decoder = arm64::SelectDecoder(profile);
    Require(decoder.has_value(), profile);
    const bool enabled = profile != "arm64";
    for (unsigned size = 0; size < sizes; ++size) {
      for (unsigned pair = 0; pair < 256; ++pair) {
        const auto pd = pair & 15, pn = pair >> 4;
        const auto word = base | (size << 22) | (pn << 5) | pd;
        auto decoded = (*decoder)(word, 0);
        if (enabled) {
          const auto& op = std::get<native::Operation>(decoded);
          const auto effect = native::ProjectEffects(op);
          Require(op.op == kind && op.left == pn && op.dst == pd &&
                      op.element_bits == (unpack ? 16u : 8u << size) && op.upper_half == upper &&
                      !op.flags && !op.HasFixedDataResult() && op.ReadsScalablePredicates() &&
                      op.data_view == native::RegisterView::kScalablePredicate &&
                      op.left_view == native::RegisterView::kScalablePredicate &&
                      effect.Observable() && effect.abrupt == ir::Completion::kMayFault &&
                      effect.Normal().reads_execution_state && !effect.Normal().memory.Accesses() &&
                      effect.BeforeAbrupt().reads_execution_state && !effect.BeforeAbrupt().memory.Accesses(),
                  "incorrect unary predicate operation or effect");
        } else {
          Require(std::get<native::Failure>(decoded).reason == "requires_sve", "SVE gate");
        }
        profiles.push_back({{"word", word}, {"profile", profile},
                            {"outcome", enabled ? "accepted" : "requires_sve"}});
      }
    }
    for (auto word : adjacent) {
      auto decoded = (*decoder)(word, 0);
      const auto* op = std::get_if<native::Operation>(&decoded);
      Require(!op || op->op != kind, "adjacent opcode accepted");
    }
  }
  return profiles;
}

template<class Reference>
Json Execute(const Target& target, const string& stem, const std::vector<Case>& probes,
             Reference reference, void (*proofs)(const Target&)) {
  Mask pattern{}, edge{};
  for (unsigned i = 0; i < pattern.size(); ++i)
    pattern[i] = static_cast<std::uint8_t>(i * 53 + 37);
  edge[0] = 0x81;
  edge.back() = 0x42;
  const Inputs<2> inputs{{{Fill(0), Fill(255)}, {Fill(255), Fill(0)}, {edge, Fill(0xa5)},
                           {pattern, Fill(0x68)}, {Fill(0x96), Fill(0xff)}}};
  auto tools = target.tools;
  if (tools.evidence.empty()) tools.evidence = std::filesystem::current_path();
  CheckWrites(Target{tools, target.big}, stem, probes, inputs, reference, proofs);
  if (!target.big) return {};
  string bytes;
  for (const auto& group : inputs)
    for (const auto& mask : group) bytes.append(reinterpret_cast<const char*>(mask.data()), mask.size());
  return sve_coverage::Observations(tools.evidence, stem, probes, bytes, inputs.size());
}

template<class Check>
int Run(int argc, char** argv, Check check) {
  cli_fixture::Require(argc == 4 || argc == 6,
      "usage: predicate_test abcd host_cxx include_dir [base.json output.json]");
  namespace fs = std::filesystem;
  const auto base = argc == 6 ? fs::absolute(argv[4]) : fs::path{};
  const auto output = argc == 6 ? fs::absolute(argv[5]) : fs::path{};
  return sve_predicate_guest::RunSuite(argv[1], argv[2], argv[3],
      [&](const auto& target) { check(target, base, output); });
}
}  // namespace sve_predicate_unary
