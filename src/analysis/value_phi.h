// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_PHI_H_
#define ABCD_ANALYSIS_VALUE_PHI_H_

#include "abcd/analysis/value_simplify.h"
#include <span>

namespace abcd::analysis {
struct PhiSimplifyStats {
  std::size_t replaced_uses = 0;
  std::size_t collapsed_values = 0;
  std::uint64_t work = 0;
};
// Read-only SSA identity facts. Iterative SCC collapse follows actual copy/phi
// equations; one external identity anchors a component, never a layout/name.
// Caller must first verify availability/uses. Source binding/scope and effect
// ownership remain separate; these facts do not authorize replaying producers.
struct ValueIdentities {
  std::vector<ValueId> canonical;
  std::size_t collapsed_values = 0;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
// The finer query also collapses unanimous local equations inside a component
// whose other equations carry genuinely different values.
enum class ValueIdentityMode : std::uint8_t { kComponents, kTrivialEquations };
[[nodiscard]] std::variant<ValueIdentities, ValueSimplifyError> AnalyzeValueIdentities(
    const ValueProgram& graph, SemanticBudget budget = {},
    ValueIdentityMode mode = ValueIdentityMode::kComponents);
// Refine the verified copy/Phi component map for the same immutable graph.
// Reuses those components and the IR's use owners without rebuilding SCCs.
[[nodiscard]] std::variant<ValueIdentities, ValueSimplifyError> RefineValueIdentities(
    const ValueProgram&, std::span<const ValueId> components, SemanticBudget budget = {});
// Add exact, edge-aligned equations between phis in the same block to an
// already checked flat identity map, then close the resulting unanimous copy
// and phi equations in place. Availability and source placement are separate.
[[nodiscard]] std::variant<std::uint64_t, ValueSimplifyError> CoalesceValuePhis(
    const ValueProgram&, std::span<ValueId> identities, std::span<std::uint8_t> joined,
    SemanticBudget budget = {});
// Candidate-only operation after copy canonicalization and input flow checking.
// Failure requires discarding the candidate. Caller checks resulting flow before
// committing. Budget covers additional scratch, not the already admitted graph.
[[nodiscard]] std::variant<PhiSimplifyStats, ValueSimplifyError> SimplifyPhis(
    ValueProgram& candidate, SemanticBudget budget,
    std::span<ValueId> representatives = {});
}  // namespace abcd::analysis
#endif
