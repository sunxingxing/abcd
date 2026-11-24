#ifndef ABCD_SOURCE_PHASED_SELECTION_PATHS_H_
#define ABCD_SOURCE_PHASED_SELECTION_PATHS_H_
#include "logical_regions.h"
namespace abcd::source {
struct ReferenceArguments;
// Index closed nested paths from original normal CFG/phi edges. Partial children
// retain their shared phi identity; executable placement needs operand/scope proof.
// Existing arm candidates let predicate ownership account for kept observations.
// Staged copies are the caller's index of original catch snapshots by operation.
std::vector<SelectionRegion> NestedPhaseSelections(const analysis::ValueProgram&,
    const EvaluationPlan&, std::span<const SelectionRegion> candidates,
    std::span<const std::uint8_t> staged, const ReferenceArguments&, TreeCheckBudget&);
}
#endif
