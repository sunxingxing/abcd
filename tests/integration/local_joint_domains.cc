// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../src/source/evaluation_plan.h"
#include "../../src/source/function_file.h"
#include "../support/analysis/ssa_fixture.h"
#include "abcd/corpus/abc_file.h"
#include "abcd/source/source_route.h"
#include <algorithm>
#include <iostream>
#include <memory>

// Compiler fixtures exercise local-domain reuse by a later reference proof.
// The independent prefix is evidence, not a placement hint: mutate each part
// and require the verifier to reconstruct the original coverage obligations.
int main(int argc, char** argv) {
  using namespace abcd;
  using namespace abcd::source;
  test::Check(argc == 2);
  const auto opened = corpus::AbcFile::Open(argv[1]);
  const auto& file = *std::get<std::unique_ptr<corpus::AbcFile>>(opened);
  const auto fingerprint = std::get<corpus::FileFingerprint>(file.Fingerprint());
  const auto header = std::get<abc::Header>(abc::ParseHeader(
      std::span(fingerprint.prefix).first(fingerprint.prefix_size), fingerprint.size));
  auto identity = MakeRouteInputIdentity(fingerprint, header);
  identity.contract = SourceContract::kLanguageSourceV1;
  const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(file, header));
  std::size_t reused = 0;
  for (std::size_t method = 0; method < index.methods.size(); ++method) {
    auto loaded = ReadFunctionValues(file, header, index, abc::MethodPosition{static_cast<std::uint32_t>(method)}, identity, InputCaptureMode::kClosed);
    if (!std::holds_alternative<FileFunction>(loaded)) continue;
    const auto& graph = std::get<FileFunction>(loaded).values.graph;
    const auto built = BuildEvaluationPlan(graph);
    if (!std::holds_alternative<EvaluationPlan>(built)) continue;
    const auto& plan = std::get<EvaluationPlan>(built);
    test::Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, plan)));
    const auto reject = [&](const EvaluationPlan& wrong) {
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, wrong)));
    };
    for (std::size_t i = 0; i < plan.logical_reference_routes.size(); ++i) {
      const auto& route = plan.logical_reference_routes[i];
      if (route.independent_prefixes.empty()) continue;
      ++reused;
      auto wrong = plan; wrong.logical_reference_routes[i].independent_prefixes.clear(); reject(wrong);
      wrong = plan; wrong.logical_reference_routes[i].independent_prefixes.push_back(route.independent_prefixes.front()); reject(wrong);
      wrong = plan; wrong.logical_reference_routes[i].independent_prefixes.front() = {UINT32_MAX}; reject(wrong);
      wrong = plan; wrong.logical_reference_routes[i].prefixes.push_back(route.independent_prefixes.front()); reject(wrong);
      wrong = plan; wrong.operations[route.independent_prefixes.front().value] = {EvaluationKind::kRoot, {}, {}}; reject(wrong);
      wrong = plan;
      const auto local = std::ranges::find_if(wrong.joint_selection_uses, [](const auto& proof) {
        return std::holds_alternative<JointLocalOwner>(proof.owner);
      });
      if (local != wrong.joint_selection_uses.end()) {
        local->owner = JointReferenceOwner{route.call};
        reject(wrong);
      }
    }
  }
  test::Check(reused != 0);
  std::cout << "independent reference domains=" << reused << '\n';
}
