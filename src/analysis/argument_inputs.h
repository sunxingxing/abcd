// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_ARGUMENT_INPUTS_H_
#define ABCD_ANALYSIS_ARGUMENT_INPUTS_H_

#include "abcd/analysis/semantic_validation.h"

namespace abcd::analysis {
struct ArgumentInputCheck {
  std::optional<ArgumentFrameFact> fact;
  std::uint64_t work = 0;
};
// Shared normal/phased typed contract. Does not establish frame provenance,
// original encoding, SSA occurrence correspondence or Language input domains.
[[nodiscard]] bool MatchesArgumentSnapshot(
    const SemanticInstruction& instruction, const ArgumentWindow& window);
// Immutable same-body SSA required. Rechecks original opcode, frame, effects and live read/write
// correspondence; value domains remain the verifier's job. before is the unchanged same-body
// EnvironmentFlow reachability domain. Dead snapshots still match their encoding/frame/effects but have
// no SSA events. No allocation. One monotone cursor visits R dense reads or K compressed runs.
// Dense reads cost O(R), indexed runs cost O(K log K + K log V), and S snapshots use O(S log V)
// indexed SSA write lookup.
[[nodiscard]] std::variant<ArgumentInputCheck, SemanticProofFailure>
VerifyArgumentInputs(const abc::MethodBody& body, const SemanticMethod& method,
    std::uint64_t frame_size, std::uint32_t first_abi_register,
    const ArgumentFrameFact* arguments,
    std::span<const std::optional<EnvironmentRef>> before);
}  // namespace abcd::analysis
#endif
