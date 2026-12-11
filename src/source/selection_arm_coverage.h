// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SELECTION_ARM_COVERAGE_H_
#define ABCD_SOURCE_SELECTION_ARM_COVERAGE_H_
#include <limits>
#include "logical_regions.h"
#include "evaluation_plan.h"
#include "../analysis/value_flow.h"
namespace abcd::source {
struct ModuleEvaluationIndex;
[[nodiscard]] const analysis::DominatorTree& NormalSelectionDominators(
    const analysis::ValueProgram&, TreeCheckBudget&, std::optional<analysis::ValueFlowProof>&);
// Borrow the distinct scalar predicates of a verified short-circuit decision.
// Their shared ports must include the original entry and exhaust the normal
// incoming edges. The caller supplies the target's existing incoming census.
[[nodiscard]] bool OwnsSelectionArmEntries(const analysis::ValueProgram&, analysis::EdgeId,
    std::uint32_t normal_incoming, std::span<const SelectionCondition>, TreeCheckBudget&);
// A census of already native evaluation ownership, not relocation permission.
// Requires verified normal SSA, evaluation and selection correspondence. The
// dominated arm must contain exactly the root's native expression events;
// the consumer still proves original exit, order, scope and exception behavior.
// One indexed forest serves all arms, including nested constructions. No query
// walks an expression, CFG range or dominator chain.
class SelectionArmCoverage {
 public:
  SelectionArmCoverage(const analysis::ValueProgram&, const EvaluationPlan&,
      std::span<const SelectionRegion>, TreeCheckBudget&);
  // The normal selection finder owns the module census and the lazy
  // availability proof for this graph across discovery and published replay.
  SelectionArmCoverage(const analysis::ValueProgram&, const EvaluationPlan&,
      std::span<const SelectionRegion>, TreeCheckBudget&, const ModuleEvaluationIndex&,
      std::optional<analysis::ValueFlowProof>&);
  SelectionArmCoverage(const SelectionArmCoverage&) = delete;
  SelectionArmCoverage& operator=(const SelectionArmCoverage&) = delete;
  SelectionArmCoverage(SelectionArmCoverage&&) = delete;
  SelectionArmCoverage& operator=(SelectionArmCoverage&&) = delete;
  [[nodiscard]] bool Covers(analysis::EdgeId entry, analysis::OpId root,
      std::span<const SelectionCondition> shared = {}) const;
  // A verified selection prefix can have already evaluated operands of the
  // suffix root. Prove all of its events stay in the original arm and every
  // event in the continuation belongs to that root.
  [[nodiscard]] bool CoversSuffix(analysis::EdgeId entry, analysis::WorkBlockId continuation,
      analysis::OpId root, std::span<const SelectionCondition> shared);
  // Set coverage only: disjoint evaluation subtrees must
  // cover every arm event exactly once. Does NOT prove order, expression
  // representability, output identity, single entry/exit or effect relocation.
  // O(roots log roots), using the same precomputed ownership forest as Covers().
  [[nodiscard]] bool CoversSequence(analysis::EdgeId entry,
      std::span<const analysis::OpId> roots) const;
  // Replay the original arm, from entry through its exact exit, against the
  // expression owners in source order. The sequence may be entirely
  // discarded. The caller still owns each expression's syntax and the
  // join's parallel copies.
  [[nodiscard]] bool CoversLinearSequence(analysis::EdgeId entry, analysis::EdgeId exit,
      std::span<const std::optional<analysis::ValueId>> phis,
      std::span<const SelectionCondition> shared, std::span<const analysis::OpId> roots) const;
  // The caller owns every entry to the selection's join. Its checked arm
  // prefix may already own operands of these roots, such as a member lookup
  // before a selected argument. Replay every suffix event and bound all
  // operand forests to the same original arm.
  [[nodiscard]] bool CoversLinearSequenceFrom(analysis::WorkBlockId start, analysis::EdgeId exit,
      std::span<const std::optional<analysis::ValueId>> phis, std::span<const analysis::OpId> roots,
      std::optional<analysis::WorkBlockId> enclosing_arm = {}) const;
  [[nodiscard]] bool Owns(analysis::OpId root, analysis::OpId operation) const;
 private:
  void CheckAvailability(std::optional<analysis::ValueFlowProof>&);
  void Build(const EvaluationPlan&, std::span<const SelectionRegion>, const ModuleEvaluationIndex*);
  [[nodiscard]] bool CoversRegion(analysis::WorkBlockId,
      std::span<const analysis::OpId>) const;
  struct Events {
    std::uint32_t count = 0;
    // A nonempty event set owns both endpoints in the checked dominator tree.
    std::uint32_t first = 0, last = 0;
    std::uint32_t ownership_begin = 0, ownership_end = 0;
    bool native = false;
    bool original_event = false;
  };
  struct OwnershipRange {
    std::size_t first = std::numeric_limits<std::size_t>::max(), end = 0;
  };
  void IndexDominatedOwners();
  std::vector<OwnershipRange> dominated_owners_;
  const analysis::ValueProgram& graph_;
  TreeCheckBudget& budget_;
  std::optional<analysis::ValueFlowProof> owned_availability_;
  const analysis::DominatorTree* dominators_ = nullptr;
  std::vector<Events> events_;
  std::vector<std::size_t> prefix_;
  std::vector<std::uint32_t> incoming_;
};
}  // namespace abcd::source
#endif
