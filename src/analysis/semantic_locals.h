// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_SEMANTIC_LOCALS_H_
#define ABCD_ANALYSIS_SEMANTIC_LOCALS_H_

#include <algorithm>
#include <tuple>

#include "abcd/analysis/semantic_validation.h"
#include "abcd/analysis/module_initialization.h"

namespace abcd::analysis {
// One proof invocation over the immutable semantic method. Normal-flow
// consumers have the same entry; exception and value graphs never enter
// this cache. Storage dies with verification, including every failure path.
class SemanticMethodAnalysis {
 public:
  explicit SemanticMethodAnalysis(const SemanticMethod& input) : method(input) {}
  SemanticMethodAnalysis(const SemanticMethodAnalysis&) = delete;
  const DominatorResult& Dominators() {
    if (!dominators_) dominators_.emplace(BuildNormalDominators(method.flow, {}));
    return *dominators_;
  }
  std::variant<ModuleInitialization, ModuleInitializationError> Modules(const ModuleSlotSet&);
  std::variant<LocalAccessPlan, SemanticProofFailure> Locals(
      const EnvironmentFlow&, ClosureWrites, std::span<const CapturePreservation>);
  const SemanticMethod& method;
 private:
  std::optional<DominatorResult> dominators_;
};
// Dominator intervals nest or are disjoint. Keep each cell's outermost
// regions and the count of stores they cover. Equal intervals keep the
// earliest in-block store.
inline void CompactLocalInitializations(std::vector<LocalInitialization>& facts) {
  const auto key = [](const auto& fact) { return std::tuple(fact.cell.value, fact.begin, fact.store.value); };
  std::sort(facts.begin(), facts.end(), [&](const auto& left, const auto& right) {
    return key(left) < key(right);
  });
  std::size_t kept = 0;
  for (const auto fact : facts) {
    if (kept && facts[kept - 1].cell.value == fact.cell.value && fact.begin < facts[kept - 1].end)
      facts[kept - 1].covered_stores += fact.covered_stores;
    else
      facts[kept++] = fact;
  }
  facts.resize(kept);
}
// Conditional initialization proof: all stores must subsequently pass the
// register SSA Language check. An acyclic CFG requires allocation dominance
// of the initializing store, then store dominance of later reads/captures.
// Physical backward edges do not establish cycles. An unclosed cyclic read
// uses the same allocation/store/read dominance proof without DAG rank facts.
// Unknown closure writers still refuse; all writes remain Language obligations.
// Each cell may have disjoint initializing dominator regions. Original site
// numbers order instructions only inside one block, never across blocks.
// Function creation since allocation blocks reads unless the owner promises
// Language-only transitive closure stores. Initialization remains mandatory;
// this premise says nothing about value identity. No phi-cell promotion.
// Separately records fresh allocation-to-store prefixes containing only scalar
// moves, function creations and stores into that environment. These permit
// capture before initialization, never an early local read or external escape.
std::variant<LocalAccessPlan, SemanticProofFailure> ProveLocalAccesses(
    const SemanticMethod& method, const EnvironmentFlow& environments,
    ClosureWrites closure_writes,
    std::span<const CapturePreservation> preserved);
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_SEMANTIC_LOCALS_H_
