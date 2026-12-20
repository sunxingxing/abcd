// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_MODULE_EVALUATION_H_
#define ABCD_SOURCE_MODULE_EVALUATION_H_

#include "evaluation_plan.h"

#include <algorithm>
#include <memory_resource>

namespace abcd::source {
// Only sites discharged by the sorted receiver proof are invisible to
// both the reference census and the final placement verifier.
inline bool IsProvedReceiverGuard(std::span<const analysis::OpId> guards, analysis::OpId owner) {
  return !guards.empty() && std::binary_search(guards.begin(), guards.end(), owner);
}

struct ModuleEvaluationIndex {
  // Symmetric read<->guard lookup; empty for all other operations.
  std::vector<std::optional<analysis::OpId>> peers;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
// The paired guard is a runtime event of this read. It does not consume a
// second source value independently of the read's actual language uses.
inline bool IsPairedModuleGuard(const analysis::ValueProgram& graph,
    std::span<const std::optional<analysis::OpId>> peers, analysis::OpId read, analysis::OpId guard) {
  return !peers.empty() && peers[read.value] == guard &&
      std::holds_alternative<analysis::ValueModuleRead>(graph.ops[read.value].operation);
}
// Validate exact live-read census and normal adjacency or phased pair order.
// This checks conditional evaluation structure, NOT original proof/record identity.
// Guards retain their exceptional effects. Normal-flow reads stay pinned;
// phased expression composition may move the proven pair as one effect subtree.
[[nodiscard]] std::variant<ModuleEvaluationIndex, EvaluationFailure>
IndexModuleEvaluations(const analysis::ValueProgram& graph,
    std::span<const ModuleEvaluation> modules);
// Conditional phased fusion: identical dispatch, unique load-Commit->guard
// corridor, and identical catch snapshots. Original pair/name/record proof
// remains mandatory at publication. No IR edges or staging writes are erased.
// Internal prerequisites: PhaseOrder follows the indexed pair shape checks;
// CatchCopies follows independent phase, module, phi, alias and staging validation.
std::variant<std::uint64_t, EvaluationFailure> VerifyModulePhaseOrder(
    const analysis::ValueProgram& graph, std::span<const ModuleEvaluation> modules);
std::variant<std::uint64_t, EvaluationFailure> VerifyModuleCatchCopies(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    std::span<const analysis::ValueId> identities);
struct EvaluationUses {
  std::optional<analysis::UseId> first;
  bool multiple = false;
};
// Borrow the source observation census used to place closed pure operands.
// Construction readiness can query the same occurrence before publication.
struct ClosedPureOperands {
  std::span<const EvaluationUses> visible;
  std::span<const std::uint8_t> pinned;
  [[nodiscard]] std::optional<analysis::UseId> Use(
      const analysis::ValueProgram& graph, const EvaluationPlan& plan, analysis::OpId id) const {
    const auto& uses = visible[id.value];
    if (pinned[id.value] || plan.operations[id.value].kind != EvaluationKind::kRoot ||
        !IsClosedPureValue(graph, id) || uses.multiple || !uses.first) return {};
    const auto& occurrence = graph.uses[uses.first->value];
    const auto* owner = std::get_if<analysis::OpId>(&occurrence.owner);
    if (!owner || graph.ops[owner->value].block == graph.ops[id.value].block ||
        NestedLiteralUse(plan, *owner)) return {};
    // Native field operands are visited by the literal's own schedule.
    // Keep an earlier value in its binding unless that schedule owns it.
    if (plan.operations[owner->value].kind == EvaluationKind::kInitializer) return {};
    const auto& consumer = graph.ops[owner->value];
    const auto shape = DescribeEvaluation(consumer.operation);
    if (!shape || shape->NeedsSnapshot(plan, *owner, occurrence.role) ||
        PredicateSnapshot(graph, consumer, occurrence.operand)) return {};
    return uses.first;
  }
};
// The original source-use census also applies when an operand tree is
// restored to a root and its result is retained in a binding.
[[nodiscard]] std::optional<TemporaryReason> RootTemporaryReason(
    const analysis::ValueProgram&, const EvaluationPlan&, analysis::OpId, EvaluationUses);
// Project verified observations: absorb the indexed guard dependency and, for
// a freshly verified normal LiteralPlan allocation, its initializer receivers.
// A member reference consumes its matching explicit VM receiver without a
// second source evaluation; mismatches and independent observers stay visible.
// Class projections consume the checked method/call/prototype uses as well.
// Fresh normal CellEvaluation witnesses also consume proved initialization
// checks; no parent/capture premise is invented by this use projection.
// Receiver protocol uses disappear only under the original guard obligation.
// One canonical-use census includes observations transported through proved
// copy/phi identities. O(I+U log(G+1)) work and O(I) result storage; no scan per
// producer or alias chain. Normal operands have identity canonicalization.
[[nodiscard]] std::pmr::vector<EvaluationUses> IndexEvaluationUses(
    std::pmr::memory_resource& rows, const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, const ModuleEvaluationIndex& modules,
    std::span<const std::uint8_t> literal_allocations,
    std::span<const std::optional<analysis::OpId>> class_projection,
    const CellEvaluation* initialized_cells, std::span<const analysis::OpId> receiver_guards);

}  // namespace abcd::source
#endif
