#ifndef ABCD_SOURCE_LITERAL_REFERENCE_VIEW_H_
#define ABCD_SOURCE_LITERAL_REFERENCE_VIEW_H_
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
  bool operator==(const LiteralReferenceView&) const = default;
};
enum class LiteralReferenceDomain { kMemberCalls, kEagerArguments, kNativeExpressions };
// Requires independent LiteralPlan/selection/object verification. Reconstructs
// the outer forest's effect chain, sole observation, nesting and every catch.
[[nodiscard]] std::vector<std::optional<LiteralReferenceView>>
IndexLiteralReferences(
    const analysis::ValueProgram&, const EvaluationPlan&, TreeCheckBudget&,
    std::vector<std::optional<analysis::OpId>>* members = nullptr,
    LiteralReferenceDomain = LiteralReferenceDomain::kMemberCalls);
// Re-derive the private construction boundaries after a composition changes
// their RHS ownership. Publish only if every requested final write is proved.
bool PublishStagedObjectOperands(const analysis::ValueProgram&, EvaluationPlan&,
    TreeCheckBudget&, std::span<const std::pair<analysis::OpId, analysis::OpId>>);
}  // namespace abcd::source
#endif
