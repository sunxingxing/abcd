// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_OPERAND_CORRESPONDENCE_H_
#define ABCD_ANALYSIS_VALUE_OPERAND_CORRESPONDENCE_H_

#include "value_phi.h"
#include "abcd/analysis/environment_frame_routes.h"

namespace abcd::analysis {

struct ValueOperandPair {
  ValueOperand original, lowered;
};
struct ValueSourcePair {
  ValueId original, lowered;
};
struct ValueArrivalCase {
  std::optional<EdgeId> edge;  // Absent for method entry.
  std::uint32_t index;
  // Implicit exceptions need an independent payload identity premise for
  // this dynamic case. Explicit throws always resolve their operand.
  bool paired_pending_exception = false;
};
struct ValueJoinPair {
  WorkBlockId original, lowered;
  std::span<const ValueArrivalCase> original_cases, lowered_cases;
  std::uint32_t case_count;
};
struct ValueOperandLayout {
  const ValueProgram& graph;
  std::span<const ValueId> identities;
};
enum class ValueOperandCorrespondenceError : std::uint8_t {
  kInput, kValue, kUnpairedSource, kWorkLimit, kResourceLimit
};
struct ValueOperandCorrespondenceFailure {
  ValueOperandCorrespondenceError kind;
  std::optional<ValueOperandPair> at;
};

// The input graphs and their read-only identities must have been verified by
// the value owner. Source pairs attest equality/identity at corresponding
// dynamic executions. This proof follows effect-free scalar equations and
// exact literals from those sources. The caller still owns execution order,
// effectful results and lexical cells. Join pairs attest matching dynamic
// arrivals, including across repeated executions. Every incoming edge must
// be covered, and each replicated case must select the same operand locally.
// Catch inputs resolve explicit throws through the same value equations.
// Unanimous explicit forwarding can collapse extra catch payload aliases;
// the caller still verifies dispatch and the order of the throwing events.
// A paired exception case attests identity of the implicit pending payload,
// even if multiple physical arrivals represent that case. An unpaired
// source or arrival fails closed.
[[nodiscard]] std::variant<std::uint64_t, ValueOperandCorrespondenceFailure>
VerifyValueOperandCorrespondence(const ValueOperandLayout& original, const ValueOperandLayout& lowered,
    std::span<const ValueOperandPair>, std::span<const ValueSourcePair>, SemanticBudget = {},
    std::span<const ValueJoinPair> = {});

// Consume an already paired route. Compare all operand roles at executed
// observable events, including branch predicates at their Commit cuts. Pure
// transport is checked through its consumers. The route owner still checks
// non-branch operation/effect descriptors and resolves layout-dependent pool
// references. Branch predicates also prove the polarity of the paired exits.
// A folded Boolean phi must account for each physical incoming edge from
// its controlling decision. Its original observable events still belong to
// the route proof.
[[nodiscard]] std::variant<std::uint64_t, ValueOperandCorrespondenceFailure>
VerifyFrameRouteOperands(const ValueOperandLayout& original, const ValueOperandLayout& lowered,
    std::span<const EnvironmentFrameRouteAnchor>, std::span<const ValueSourcePair>, SemanticBudget = {},
    std::span<const ValueJoinPair> = {});

}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_VALUE_OPERAND_CORRESPONDENCE_H_
