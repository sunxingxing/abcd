#ifndef ABCD_SOURCE_REFERENCE_ARGUMENTS_H_
#define ABCD_SOURCE_REFERENCE_ARGUMENTS_H_
#include "call_plan.h"
#include "logical_evaluation.h"
#include "tree_checks.h"
#include <limits>
namespace abcd::source {
// Original placements seed only an unmet member Reference. Inline eager
// argument ancestry is indexed once; verification rebuilds it after fusion.
struct ReferenceArguments {
  std::vector<std::uint8_t> calls;
  // Per operation: 0, or the owning member call's index + 1, or kUnowned for
  // the element tree of a staged indexed array that has no consuming call.
  static constexpr std::uint32_t kUnowned = std::numeric_limits<std::uint32_t>::max();
  std::vector<std::uint32_t> arguments;
  ReferenceArguments(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
      TreeCheckBudget& budget) {
    budget.Array(calls, graph.ops.size()); budget.Array(arguments, graph.ops.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      budget.Step();
      const auto property = MemberProperty(graph, evaluation, analysis::OpId{static_cast<std::uint32_t>(i)});
      if (!property) continue;
      const auto placement = BeforeLogicalFusion(graph, evaluation, property->value);
      calls[i] = placement.kind == EvaluationKind::kRoot &&
          placement.temporary == TemporaryReason::kCrossRegionValue;
    }
    // Existing eager inline edges run forward in operation order. Propagate
    // the enclosing argument once, without per-selection ancestor walks.
    Propagate(graph, evaluation, budget);
    // An object literal argument owns its field definitions, which the
    // literal plan places as initializers rather than inline consumers.
    // Mark them, then propagate once more into their field values.
    if (!evaluation.literals) return;
    bool marked = false;
    for (const auto& object : evaluation.literals->objects) {
      budget.Step();
      // The allocation may be a snapshot crossing the selection; its actual
      // value uses decide whether it is an argument of an unmet Reference.
      const auto& result = graph.ops[object.allocation.value].result;
      if (!result) continue;
      std::uint32_t argument = 0;
      for (auto use = graph.values[result->value].first_use; use && !argument; use = graph.uses[use->value].next) {
        budget.Step();
        if (graph.uses[use->value].life == analysis::ValueLife::kLive) argument = Owning(graph.uses[use->value]);
      }
      // A staged indexed array has no source Set fallback (a fresh index is
      // not an own property yet): its whole aggregate must be one expression,
      // exactly like an argument tree, so its element values are seeds too.
      if (!argument && !object.indexed_first) continue;
      for (std::uint32_t d = 0; d < object.count; ++d) {
        budget.Step();
        const auto definition = evaluation.literals->definitions[object.first + d].value;
        if (!arguments[definition]) { arguments[definition] = argument ? argument : kUnowned; marked = true; }
      }
    }
    if (marked) Propagate(graph, evaluation, budget);
  }
  void Propagate(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
      TreeCheckBudget& budget) {
    for (std::size_t i = graph.ops.size(); i-- > 0;) {
      budget.Step();
      const auto placement = BeforeLogicalFusion(graph, evaluation, i);
      if (placement.kind == EvaluationKind::kPredicateSnapshot ||
          (placement.kind == EvaluationKind::kRoot && placement.temporary == TemporaryReason::kMultipleUses)) {
        if (!arguments[i]) arguments[i] = KeptIntoArgument(graph, i, budget);
        continue;
      }
      if (placement.kind == EvaluationKind::kRoot && placement.temporary == TemporaryReason::kCrossRegionValue) {
        // Saved across a later selection of the same argument (`a + (b ?? c)`).
        const auto* only = graph.ops[i].result ? SoleUse(graph, *graph.ops[i].result, budget) : nullptr;
        if (!arguments[i] && only) arguments[i] = Owning(*only);
        continue;
      }
      if (placement.kind != EvaluationKind::kInline || !placement.consumer) continue;
      if (!arguments[i]) arguments[i] = Owning(graph.uses[placement.consumer->value]);
    }
  }
  // `X ?? d` as an argument: X is a predicate snapshot, read by the tests and
  // kept through the join. A selection inside X (`o[c ?? ''] ?? d`) belongs to
  // the same argument. Each phi is asked for at most two uses.
  std::uint32_t KeptIntoArgument(const analysis::ValueProgram& graph, std::size_t op, TreeCheckBudget& budget) const {
    const auto& result = graph.ops[op].result;
    if (!result) return 0;
    for (auto use = graph.values[result->value].first_use; use; use = graph.uses[use->value].next) {
      budget.Step();
      const auto* phi = std::get_if<analysis::ValueId>(&graph.uses[use->value].owner);
      if (!phi || graph.uses[use->value].life != analysis::ValueLife::kLive) continue;
      const auto* only = SoleUse(graph, *phi, budget);
      if (only && Owning(*only)) return Owning(*only);
    }
    return 0;
  }
  // The value's one live use; at most two uses are inspected.
  static const analysis::OperandUse* SoleUse(const analysis::ValueProgram& graph, analysis::ValueId value, TreeCheckBudget& budget) {
    const analysis::OperandUse* only = nullptr;
    for (auto use = graph.values[value.value].first_use; use; use = graph.uses[use->value].next) {
      budget.Step();
      if (graph.uses[use->value].life != analysis::ValueLife::kLive) continue;
      if (only) return nullptr;
      only = &graph.uses[use->value];
    }
    return only;
  }
  bool Contains(const analysis::OperandUse& use) const { return Owning(use) != 0; }
  // The member call whose argument tree holds this occurrence, when known.
  std::optional<analysis::OpId> ArgumentCall(const analysis::OperandUse& use) const {
    const auto owner = Owning(use);
    if (!owner || owner == kUnowned) return {};
    return analysis::OpId{owner - 1};
  }
 private:
  std::uint32_t Owning(const analysis::OperandUse& use) const {
    const auto* owner = std::get_if<analysis::OpId>(&use.owner);
    if (!owner) return 0;
    if (arguments[owner->value]) return arguments[owner->value];
    return calls[owner->value] && use.role == analysis::OperandRole::kArgument ? owner->value + 1 : 0;
  }
};
}  // namespace abcd::source
#endif
