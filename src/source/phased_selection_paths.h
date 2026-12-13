// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASED_SELECTION_PATHS_H_
#define ABCD_SOURCE_PHASED_SELECTION_PATHS_H_
#include "logical_regions.h"
#include <functional>
namespace abcd::source {
struct ReferenceArguments;
struct PhaseSelectionInputs {
  std::span<const std::optional<analysis::UseId>> edge_inputs;
  std::span<const std::uint32_t> edge_copy_counts;
  std::span<const std::uint32_t> phi_input_counts;

  // Nested paths consume a single expression wire. Flat discovery can also
  // select a wire from a bundle whose other copies must stay scheduled.
  std::optional<analysis::UseId> SingleCopy(analysis::EdgeId edge) const {
    return edge_copy_counts[edge.value] == 1 ? edge_inputs[edge.value] : std::nullopt;
  }
};
std::vector<analysis::WorkBlockId> PhaseSelectionPostorder(const analysis::ValueProgram&);
using PhaseOwnerLookup = std::function<std::span<const std::optional<analysis::OpId>>()>;
// Index closed nested paths from original normal CFG/phi edges. Partial children
// retain their shared phi identity; executable placement needs operand/scope proof.
// Existing arm candidates let predicate ownership account for kept observations.
// Borrow the caller's normal incoming census, catch stages and predicate
// owners, proved for these roots and the current selection enclosure domain.
// Only nested children with retained operations need the ownership column.
std::vector<SelectionRegion> NestedPhaseSelections(const analysis::ValueProgram&,
    const EvaluationPlan&, std::span<const SelectionRegion> candidates, PhaseSelectionInputs,
    std::span<const std::uint32_t> normal_incoming, std::span<const std::uint8_t> staged,
    std::span<const analysis::OpId> roots, const PhaseOwnerLookup& lookup,
    const ReferenceArguments&, std::vector<analysis::WorkBlockId> order);
}
#endif
