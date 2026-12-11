// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASE_SNAPSHOT_READS_H_
#define ABCD_SOURCE_PHASE_SNAPSHOT_READS_H_
#include "evaluation_plan.h"
#include "tree_checks.h"
#include "abcd/analysis/dominators.h"

namespace abcd::source {
// A later external observation must follow the original successful Commit
// on the full verified flow, including exceptions. The caller lends that
// graph's existing dominator tree.
[[nodiscard]] bool PhaseCompletionPrecedes(const analysis::ValueProgram&,
    const analysis::DominatorTree&, analysis::OpId enclosure, analysis::UseId read);
// Original-CFG availability of a proposed first eager save. This is only a
// candidate proof: composition must separately preserve execution count,
// operand/effect order, Reference identity and every exceptional checkpoint.
// Rebuild after changing the graph or aliases. Final source-flow verification
// must check the actual projected save/read sites, including nested operands.
// The object is local to the active availability scope when it borrows its tree.
class PhaseSnapshotReads {
 public:
  PhaseSnapshotReads(const analysis::ValueProgram&, const EvaluationPlan&,
      analysis::WorkBlockId entry, TreeCheckBudget&);
  [[nodiscard]] bool Matches(const analysis::ValueProgram& graph, const EvaluationPlan& plan) const {
    return &graph == &graph_ && &plan == &plan_;
  }
  [[nodiscard]] bool Available(analysis::OpId producer, analysis::UseId save) const;
 private:
  struct Position {
    std::uint32_t operation = 0;
    std::uint32_t operand = 0;
    auto operator<=>(const Position&) const = default;
  };
  struct Demand {
    std::uint32_t first = 0, last = 0;
    Position earliest;
  };
  const analysis::ValueProgram& graph_;
  const EvaluationPlan& plan_;
  [[nodiscard]] const analysis::DominatorTree& Order() const {
    return borrowed_order_ ? *borrowed_order_ : owned_order_;
  }
  const analysis::DominatorTree* borrowed_order_ = nullptr;
  analysis::DominatorTree owned_order_;
  std::vector<Demand> demands_;
};
}
#endif
