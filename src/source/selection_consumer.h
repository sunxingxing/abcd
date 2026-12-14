// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SELECTION_CONSUMER_H_
#define ABCD_SOURCE_SELECTION_CONSUMER_H_
#include "logical_regions.h"
#include "evaluation_plan.h"
namespace abcd::source {
struct ReferenceArguments;
// A discovered continuation is not permission to consume its result. Retained
// values stop the route without changing their phi, reads or local snapshots.
enum class SelectionExitKind : std::uint8_t { kUnique, kPredicateKeep, kSnapshot, kMaterialized };
struct SelectionConsumer {
  SelectionExitKind kind = SelectionExitKind::kMaterialized;
  SelectionExitReason reason = SelectionExitReason::kNoUse;
  std::optional<analysis::UseId> use, witness, keep;
  std::optional<analysis::EdgeId> edge;
  // A cross-block sole argument of a member call whose callee read is still
  // a cross-region snapshot. Only the call's joint reference route (one
  // interval from the read through every sibling selection to the call) may
  // consume it; single-region domains skip it.
  bool reference_only = false;
  // This use evaluates a joint selection once. Other original observations,
  // including an unchanged phi input, read the retained value.
  bool saves_value = false;
  // A retained keep edge scoped to the same enclosing selection as the save.
  bool ScopedKeep() const { return saves_value && edge.has_value(); }
  // Only admitted exits supply an operand occurrence to the interval proof.
  std::optional<analysis::UseId> InlineUse() const {
    return kind == SelectionExitKind::kUnique || kind == SelectionExitKind::kPredicateKeep ? use : std::nullopt;
  }
};
// Shared normal CFG equality-of-execution index. Single-entry/single-successor
// corridors preserve availability and execution count, independent of layout.
// They do not prove effect order; each consumer still seals its effect domain.
struct SelectionCorridors {
  std::vector<std::optional<analysis::WorkBlockId>> previous, corridor, tails;
  std::vector<std::size_t> position;
  // Branch heads with a verified continuation, borrowed from the owner of
  // the discarded selections for the lifetime of this interval index.
  std::vector<const DiscardedSelection*> selections;
  explicit SelectionCorridors(const analysis::ValueProgram&,
      std::span<const DiscardedSelection> = {});
  bool Follows(analysis::WorkBlockId start,analysis::WorkBlockId end) const;
};
SelectionConsumer FindSelectionConsumer(const analysis::ValueProgram&, const SelectionRegion&,
    const SelectionRegion* logical_left = nullptr, const SelectionCorridors* = nullptr,
    const EvaluationPlan* = nullptr, const ReferenceArguments* = nullptr);
}
#endif
