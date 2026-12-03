#ifndef ABCD_SOURCE_PHASED_SELECTION_PATHS_H_
#define ABCD_SOURCE_PHASED_SELECTION_PATHS_H_
#include "logical_regions.h"
namespace abcd::source {
struct ReferenceArguments;
// Index closed nested paths from original normal CFG/phi edges. Partial children
// retain their shared phi identity; executable placement needs operand/scope proof.
// Existing arm candidates let predicate ownership account for kept observations.
// Borrow the caller's normal incoming census, catch stages and predicate
// owners, proved for these roots and the current selection enclosure domain.
std::vector<SelectionRegion> NestedPhaseSelections(const analysis::ValueProgram&,
    const EvaluationPlan&, std::span<const SelectionRegion> candidates,
    std::span<const std::uint32_t> normal_incoming, std::span<const std::uint8_t> staged,
    std::span<const analysis::OpId> roots, std::span<const std::optional<analysis::OpId>> prefix_owners,
    const ReferenceArguments&, TreeCheckBudget&);
}
#endif
