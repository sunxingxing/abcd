// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASE_COMPOSITION_H_
#define ABCD_SOURCE_PHASE_COMPOSITION_H_

#include "evaluation_plan.h"
#include "tree_checks.h"

namespace abcd::source {
struct ExceptionResultStages;
// Explicit proposal, not publication. Shared values own one eager assignment;
// subsequent uses retain the binding. Reuses the normal composition event and
// catch proof with independently proved normal-result exception checkpoints.
// Final projected read availability and source-flow correspondence remain
// obligations of the consumer; this entry never changes the supplied plan.
ResultSavedComposition PlanResultSavedExpressions(const analysis::ValueProgram&,
    const EvaluationPlan&, const ExceptionResultStages&, TreeCheckBudget&);
std::vector<std::uint8_t> VerifyResultSavedExpressions(const analysis::ValueProgram&, const EvaluationPlan&,
    const ExceptionResultStages&, const ResultSavedComposition&, TreeCheckBudget&);

// Attach only a separately verified proposal, retaining its original schedule.
void ApplyResultSavedExpressions(const analysis::ValueProgram&, EvaluationPlan&,
    const ExceptionResultStages&, const ResultSavedComposition&, TreeCheckBudget&);
OpEvaluation BeforeResultComposition(const EvaluationPlan&, std::size_t operation);
// An existing, exact eager operand. Discovery can follow the owner without
// moving any event or assigning the producer a second source occurrence.
std::optional<analysis::OpId> PublishedEagerOwner(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::OpId producer, bool argument = false);
std::vector<std::uint8_t> VerifyResultSavedEvaluation(const analysis::ValueProgram&,
    const EvaluationPlan&, TreeCheckBudget&);
// Phased expression composition across committed selections
// (docs/design/source-recovery/call-references.md §5.4). A committed top-level
// selection is one atomic event of its consumer's tree; its predicate, prefix
// and arms stay proved by the selection verifier. The shared proof expands the
// final-ownership tree of one execution root in source post-order and matches
// it against the actual normal path ending at that root: single-entry,
// copy-free edges, each selection crossed from its header to its own join.
// Every moved throw point keeps the root's handler and snapshot. Nonempty
// copies require the independently closed ExceptionCopyEmission certificate.
//
// Adds root->inline edges for committed selection trees or an unmet member
// Reference, independent of the presence of a selection/literal. Each complete
// tree proves its original events and final-root catch state; the selection
// proof, when present, remains unchanged except for its execution owner.
void ComposePhaseExpressions(const analysis::ValueProgram& graph, EvaluationPlan& plan,
    TreeCheckBudget& budget);
// A private staged literal can own composed fields at its original allocation.
// The caller and verifier both check the complete construction's order and exits.
void ComposeNativeLiteralFields(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&);
// Extend completed operand routes only for references the original schedule
// could not place. Verification replays only the roots proved in this domain.
bool ComposeNestedPhaseReferences(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&, bool guarded_argument);
// Argument occurrences whose entire suffix reaches a selection join in a
// verified expression root. The earlier selection and callee retain their
// independent prefix, scope and catch proof.
[[nodiscard]] std::vector<std::optional<analysis::WorkBlockId>> IndexComposedArgumentJoins(
    const analysis::ValueProgram&, const EvaluationPlan&, TreeCheckBudget&);
// Repair only unmet member references, treating a verified capture load/guard
// as an atomic throwing operand. Already valid call plans keep every placement.
// It uses the same path/ownership proof without requiring a selection region.
void ComposeCheckedCalls(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&);
// Independently re-proves every listed composition. Returns an OpId-indexed
// mask of operations owned by a composed tree (roots and inline members); the
// ordinary corridor equations do not apply to them. Throws EvaluationError.
inline constexpr std::uint8_t kComposedCellPostfixMember = 2;
[[nodiscard]] std::vector<std::uint8_t> VerifyPhaseCompositions(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, TreeCheckBudget& budget, const ExceptionCopyEmission* verified_emission);
}  // namespace abcd::source
#endif
