// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CHECKED_READ_EVENT_H_
#define ABCD_SOURCE_CHECKED_READ_EVENT_H_
#include "evaluation_plan.h"
namespace abcd::source {
enum class CheckedReadOwner { kRoot, kReference, kComposition, kLiteral, kPhiInput };

// A pair's source owner is the load's placement. Only the guard is a throwing
// event. Each embedded placement still needs the enclosing owner's proof.
inline std::optional<CheckedReadOwner> CheckedReadPlacement(const EvaluationPlan& plan,
    analysis::OpId read) {
  if (!GuardedInput(plan, read) || read.value >= plan.operations.size()) return {};
  const auto& placement = plan.operations[read.value];
  if (placement.kind == EvaluationKind::kRoot && !placement.consumer &&
      placement.temporary == TemporaryReason::kCrossRegionValue) return CheckedReadOwner::kRoot;
  if (!placement.consumer || placement.temporary) return {};
  if (placement.kind == EvaluationKind::kPhiInput) return CheckedReadOwner::kPhiInput;
  if (placement.kind == EvaluationKind::kInline) {
    if (read.value < plan.phase_references.size() && plan.phase_references[read.value] == placement.consumer)
      return CheckedReadOwner::kReference;
    if (!plan.checked_compositions.empty() || (plan.result_saved &&
        read.value < plan.result_saved->original.size() &&
        plan.result_saved->original[read.value] != placement)) return CheckedReadOwner::kComposition;
  }
  if (placement.kind != EvaluationKind::kNestedLiteral ||
      placement.consumer != NestedLiteralUse(plan, read)) return {};
  if (const auto* arrays = ArrayInitializations(plan);
      arrays && read.value < arrays->nested.size() && arrays->nested[read.value]) {
    if (read.value >= arrays->guards.size() || arrays->guards[read.value] != GuardedPeer(plan, read)) return {};
  }
  return CheckedReadOwner::kLiteral;
}

// A checked capture is one native read with two original members. Its value
// belongs to the load, but its abrupt completion belongs to the named guard.
// This view requires independently verified guarded_reads and cell bindings;
// it never changes raw IR or grants an initialized-cell premise.
inline analysis::OpId EvaluationThrowSite(const EvaluationPlan& plan, analysis::OpId operation) {
  return GuardedInput(plan, operation) ? *GuardedPeer(plan, operation) : operation;
}
inline bool EvaluationMayThrow(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    analysis::OpId operation) {
  // An always-throwing operation (`throw`) is a throw site too.
  return graph.ops[EvaluationThrowSite(plan, operation).value].exceptional !=
      analysis::ExceptionalCompletion::kImpossible;
}
inline bool DiscardedCheckedRead(const EvaluationPlan& plan, analysis::OpId read) {
  return GuardedInput(plan, read) &&
      plan.guarded_peers[read.value]->value_use == analysis::GuardedValueUse::kCheckOnly &&
      CheckedReadPlacement(plan, read) == CheckedReadOwner::kRoot;
}
}  // namespace abcd::source
#endif
