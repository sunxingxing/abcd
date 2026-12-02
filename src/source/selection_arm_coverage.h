#ifndef ABCD_SOURCE_SELECTION_ARM_COVERAGE_H_
#define ABCD_SOURCE_SELECTION_ARM_COVERAGE_H_
#include "logical_regions.h"
#include "evaluation_plan.h"
#include "../analysis/value_flow.h"
namespace abcd::source {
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
  SelectionArmCoverage(const SelectionArmCoverage&) = delete;
  SelectionArmCoverage& operator=(const SelectionArmCoverage&) = delete;
  SelectionArmCoverage(SelectionArmCoverage&&) = delete;
  SelectionArmCoverage& operator=(SelectionArmCoverage&&) = delete;
  [[nodiscard]] bool Covers(analysis::EdgeId entry, analysis::OpId root,
      std::span<const SelectionCondition> shared = {}) const;
  // Verify coverage from an entry block whose incoming control the caller
  // has already proved, such as a prefix continuation or a shared arm.
  [[nodiscard]] bool CoversContinuation(analysis::WorkBlockId, analysis::OpId root) const;
  // Set coverage only: disjoint evaluation subtrees must
  // cover every arm event exactly once. Does NOT prove order, expression
  // representability, output identity, single entry/exit or effect relocation.
  // O(roots log roots), using the same precomputed ownership forest as Covers().
  [[nodiscard]] bool CoversSequence(analysis::EdgeId entry,
      std::span<const analysis::OpId> roots) const;
  [[nodiscard]] bool Owns(analysis::OpId root, analysis::OpId operation) const;
 private:
  [[nodiscard]] bool CoversRegion(analysis::WorkBlockId,
      std::span<const analysis::OpId>) const;
  struct Events {
    std::size_t count = 0;
    std::optional<std::size_t> first, last;
    bool native = false;
    std::size_t ownership_begin = 0, ownership_end = 0;
  };
  const analysis::ValueProgram& graph_;
  TreeCheckBudget& budget_;
  analysis::DominatorTree dominators_;
  std::vector<Events> events_;
  std::vector<std::size_t> prefix_;
  std::vector<std::uint32_t> incoming_;
};
}  // namespace abcd::source
#endif
