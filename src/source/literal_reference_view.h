// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_LITERAL_REFERENCE_VIEW_H_
#define ABCD_SOURCE_LITERAL_REFERENCE_VIEW_H_
#include <memory_resource>

#include "evaluation_plan.h"
#include "tree_checks.h"
namespace abcd::source {
// A verified literal remains an ordered, potentially throwing forest. This view is
// a separate composition boundary; ordinary allocation exclusion still holds.
struct LiteralReferenceView {
  analysis::OpId last;
  std::optional<analysis::UseId> input;
  std::optional<analysis::OpId> thrower;
  // Original ordered events outside separately proved selection regions.
  // The composer must independently match each to the interval.
  std::optional<std::size_t> ordered_events;
  std::uint32_t selected_inputs = 0;
  // A separately staged eager operand may change the snapshot in a field.
  // For this forest, thrower denotes the final stage and this its entry.
  std::optional<analysis::OpId> prefix_thrower;
  bool operator==(const LiteralReferenceView&) const = default;
};
// Parent allocations precede children, followed by the original field events.
// Only nested staged intervals need this finer view of outer membership.
struct NestedLiteralMember {
  analysis::OpId allocation, member;
};
enum class LiteralReferenceDomain {
  kMemberCalls, kEagerArguments, kNativeExpressions, kNativeWithStagedArguments
};
// Requires independent LiteralPlan/selection/object verification. Reconstructs
// the outer forest's effect chain, sole observation, nesting and every catch.
// Nested interval members describe the immediate interval at an already sealed
// operand when the enclosing forest still owns the same original events.
[[nodiscard]] std::vector<std::optional<LiteralReferenceView>>
IndexLiteralReferences(
    const analysis::ValueProgram&, const EvaluationPlan&, std::vector<std::optional<analysis::OpId>>* members = nullptr,
    LiteralReferenceDomain = LiteralReferenceDomain::kMemberCalls,
    std::vector<std::optional<analysis::OpId>>* nested_intervals = nullptr,
    std::vector<NestedLiteralMember>* staged_members = nullptr);
// Re-derive the private construction boundaries after a composition changes
// their RHS ownership. Publish only if every requested final write is proved.
// The expanded native-field route may propose late immediate leaves for the
// requested aggregates. The caller publishes those only with the composition.
// The caller owns the optional immediate-leaf vector.
// Published leaves keep their caller-owned charge through the composition trial.
bool PublishStagedObjectOperands(const analysis::ValueProgram&, EvaluationPlan&,
    std::span<const std::pair<analysis::OpId, analysis::OpId>>,
    std::pmr::vector<analysis::OpId>* immediate_leaves = nullptr);
}  // namespace abcd::source
#endif
