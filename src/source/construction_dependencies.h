#ifndef ABCD_SOURCE_CONSTRUCTION_DEPENDENCIES_H_
#define ABCD_SOURCE_CONSTRUCTION_DEPENDENCIES_H_
#include "logical_regions.h"
#include <memory>
namespace abcd::source {
// Requires verified normal SSA/literals and sized base evaluation placements.
// Candidate use ancestry is immutable; native readiness changes only after a
// separately proved evaluation placement is published. Refresh every changed
// operation/phi before querying. This is neither an effect nor a control proof.
class ConstructionDependencies {
 public:
  ConstructionDependencies(const analysis::ValueProgram&, const EvaluationPlan&,
      std::span<const SelectionRegion>, TreeCheckBudget&, std::span<const JointSelectionUse> = {});
  ~ConstructionDependencies();
  ConstructionDependencies(const ConstructionDependencies&) = delete;
  ConstructionDependencies& operator=(const ConstructionDependencies&) = delete;
  [[nodiscard]] bool Ready(const SelectionConstructionArm&) const;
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
