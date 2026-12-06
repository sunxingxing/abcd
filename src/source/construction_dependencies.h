#ifndef ABCD_SOURCE_CONSTRUCTION_DEPENDENCIES_H_
#define ABCD_SOURCE_CONSTRUCTION_DEPENDENCIES_H_
#include "logical_regions.h"
#include <memory>
namespace abcd::source {
struct ClosedPureOperands;
// Requires verified normal SSA/literals and sized base evaluation placements.
// Candidate use ancestry is immutable; native readiness changes only after a
// separately proved evaluation placement is published. Refresh every changed
// operation/phi before querying. This is neither an effect nor a control proof.
// Module peers come from the verified pair index for the same graph and plan.
class ConstructionDependencies {
 public:
  struct Arm {
    const SelectionRegion* selection;
    const SelectionConstructionArm* construction;
  };
  ConstructionDependencies(const analysis::ValueProgram&, const EvaluationPlan&,
      std::span<const SelectionRegion>, const ClosedPureOperands&, TreeCheckBudget&, std::span<const JointSelectionUse> = {},
      std::span<const std::optional<analysis::OpId>> module_peers = {});
  ~ConstructionDependencies();
  ConstructionDependencies(const ConstructionDependencies&) = delete;
  ConstructionDependencies& operator=(const ConstructionDependencies&) = delete;
  [[nodiscard]] bool Ready(const SelectionRegion&) const;
  [[nodiscard]] bool Ready(const Arm&) const;
  // An ordered arm trial can satisfy its remaining dependencies with
  // checked parallel copies at their original edges. Ancestor arms in the
  // same trial consume those facts through Ready(). Clear them on exit.
  [[nodiscard]] bool CoverArmCopies(const Arm&, std::span<const SelectionRegion* const>);
  void ClearArmCopyCredits();
  // Full arm entry and event coverage precedes every proposed operand move.
  // The group includes same-Phi descendants whose own branch may be absent
  // from the enclosing Reference route.
  [[nodiscard]] std::span<const Arm> CoveredArms(const SelectionRegion&) const;
  [[nodiscard]] std::span<const Arm> CandidateArms(const SelectionRegion&) const;
  [[nodiscard]] bool Covers(const Arm&, std::span<const DiscardedSelection* const> effects) const;
  void Refresh(analysis::OpId);
  void Refresh(analysis::ValueId);
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  TreeCheckBudget& budget_;
  std::size_t bytes_ = 0;
};
}
#endif
