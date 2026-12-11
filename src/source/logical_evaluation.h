// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_LOGICAL_EVALUATION_H_
#define ABCD_SOURCE_LOGICAL_EVALUATION_H_

#include "evaluation_plan.h"
#include "tree_checks.h"

namespace abcd::source {
struct SelectionRegion;
struct EvaluationUses;
struct ClosedPureOperands;
class ClassKeyOperands;
// The literal plan owns these events through the aggregate expression.
// Staged definitions retain their own events until an outer interval checks them.
inline bool LocalLiteralMember(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    analysis::OpId id) {
  const auto kind = plan.operations[id.value].kind;
  if (kind == EvaluationKind::kNestedLiteral) return true;
  if (kind == EvaluationKind::kInitializer)
    return !IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, id);
  if (kind != EvaluationKind::kMemberProjection || !plan.literals) return false;
  const auto owners = EvaluationMemberOwners(plan);
  const auto owner = owners.empty() ? std::nullopt : owners[id.value];
  // Literal nesting already owns installs on an embedded object, including
  // the paired function creation. Standalone objects still extend their
  // interval at each projected member's original operation.
  const auto& nested = plan.literals->nested;
  return owner && owner->value < nested.size() && nested[owner->value] &&
      std::holds_alternative<analysis::ValueObjectAllocation>(graph.ops[owner->value].operation);
}
inline bool NativeStagedField(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    analysis::OpId id) {
  const auto& operation = graph.ops[id.value].operation;
  return IsStagedLiteral(plan.literals ? &*plan.literals : nullptr, id) &&
      (IsComputedDataDefinition(operation) || std::holds_alternative<analysis::ValueCopyProperties>(operation));
}
inline bool NativeStagedFieldOperand(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    analysis::OpId id, analysis::OperandRole role) {
  return NativeStagedField(graph, plan, id) &&
      (role == analysis::OperandRole::kStoredValue ||
       (role == analysis::OperandRole::kKey && IsComputedDataDefinition(graph.ops[id.value].operation)));
}
// Memoized unique consumer ancestry ending at a predicate or a phi arm.
// Only the candidate expression view follows the assignment occurrence of a
// predicate snapshot, reaches a phi input or follows a verified module guard
// to its read. The caller still proves effect order, exception scope, and the
// exact incoming edge before publication.
// Transparent copies additionally follow original single-reader SSA identity;
// callers still prove availability, execution count, effects and catch scope.
// The initializer view can additionally propose the eager key/value operand
// of a private staged definition. The complete construction still owns it.
// Published initializers follow actual inline and selection operands to their
// field. A saved result reaches a field only through its owning assignment.
enum class SelectionRoots : std::uint8_t {
  kPurePredicate, kCandidateExpression, kCandidateInitializer, kPublishedInitializer
};
enum class PredicateCopies : std::uint8_t { kRetained, kTransparent };
std::vector<std::optional<analysis::OpId>> IndexSelectionRoots(const analysis::ValueProgram&,
    const EvaluationPlan&, TreeCheckBudget&, PredicateCopies = PredicateCopies::kRetained,
    SelectionRoots = SelectionRoots::kPurePredicate,
    std::span<const std::optional<analysis::OpId>> module_peers = {});
// Original live occurrences indexed by their checked SSA alias root.
struct CanonicalUses {
  std::vector<std::optional<analysis::UseId>> heads, next;
  CanonicalUses(const analysis::ValueProgram&, const EvaluationPlan&, TreeCheckBudget&);
};
// Candidate eager ancestry through inline values and uniquely observed saved
// results. Optional output indexes sole canonical observations. The
// consuming proof still checks interval ownership, exception and effects.
std::vector<analysis::OpId> ScopedExpressionRoots(const analysis::ValueProgram&,
    const EvaluationPlan&, TreeCheckBudget&,
    std::span<std::optional<analysis::UseId>> observations = {}, const CanonicalUses* = nullptr);
// Eager expressions can assign their retained private slot at the earliest
// eligible use. Current interval proofs are local; reference/RHS and repeated
// input boundaries retain snapshots. No consumer opcode or predicate shape gate.
void BuildPredicateSnapshots(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&,
    std::span<const EvaluationUses>, const ClassKeyOperands* = nullptr);
void RestoreSnapshotEvaluations(const analysis::ValueProgram&, EvaluationPlan&,
    std::span<const analysis::OpId>, TreeCheckBudget&, const ClassKeyOperands*);
// Phased `o.cb?.(v)`: the read is a corridor predicate snapshot whose uses are
// the guard's null/undefined tests and this call's callee (through moves).
bool PhasedGuardedCallee(const analysis::ValueProgram&, const EvaluationPlan&, analysis::OpId property, analysis::OpId call);
void CommitPredicateSnapshots(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&, const ClassKeyOperands* = nullptr);
void RetainProjectedSnapshotInputs(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&,
    const ClassKeyOperands&, std::span<const SelectionRegion>, std::span<const SelectionRegion> completed = {});
void VerifyPredicateSnapshots(const analysis::ValueProgram&, const EvaluationPlan&, TreeCheckBudget&,
    std::span<const EvaluationUses>, const ClassKeyOperands* = nullptr, std::span<const SelectionRegion> = {});
// The builder starts from a freshly constructed local forest. Its backwards
// choices are checked by independent forward interval equations; the original
// local forest, conditional arms and all incoming copies remain checked too.
void BuildLogicalValues(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&,
    std::span<const std::optional<analysis::OpId>> module_peers, const ClassKeyOperands&, const ClosedPureOperands&);
void BuildRetainedLiteralCommits(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&,
    std::span<const EvaluationUses>, const analysis::DominatorTree* = nullptr,
    const ClassKeyOperands* = nullptr);
void VerifyLogicalValues(const analysis::ValueProgram& graph, const EvaluationPlan& plan, TreeCheckBudget& budget,
    const ClassKeyOperands* = nullptr, const analysis::DominatorTree* = nullptr,
    std::span<const EvaluationUses> = {});
struct StagedArgumentDemand {
  analysis::OpId allocation, last;
  analysis::UseId input;
};
struct InitialPhaseSelections {
  std::vector<std::uint32_t> member_arguments;
  std::vector<StagedArgumentDemand> staged_arguments;
};
// Reuse the value roots already found by reference discovery while proving
// staged literals. A demand identifies an earlier operand blocked on a
// still-unpublished construction.
// Publication refusals return after all work has been charged to the caller's
// budget. Discovery errors still propagate with their original resource class.
std::variant<InitialPhaseSelections, EvaluationError> BuildPhaseSelectionOperands(const analysis::ValueProgram&, EvaluationPlan&,
    TreeCheckBudget&, bool& guarded_argument, std::span<const analysis::OpId> repeated_immediates = {});
std::vector<analysis::OpId> ProposeRepeatedArgumentImmediates(const analysis::ValueProgram&, const EvaluationPlan&,
    analysis::OpId call, TreeCheckBudget&);
struct StagedPhiArm {
  analysis::OpId allocation;
  analysis::UseId input;
  OpEvaluation original;
};
// Replay sealed selections after a change of expression ownership. Discovery
// can publish additional complete selections with the same scope proof.
bool RefreshPhaseSelectionExecutions(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&,
    bool discover_completed_arms = false);
bool RefreshPhaseSelectionExecutions(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&,
    bool discover_completed_arms, std::span<const StagedPhiArm> required_arms);
bool RefreshPhaseSelectionExecutions(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&,
    bool discover_completed_arms, std::span<const StagedPhiArm> required_arms,
    std::span<const PhaseCallReference> required_references,
    std::span<const PhaseArgumentOperand> earlier_arguments = {});
void BuildComposedSelectionOperands(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&);
bool AdoptComposedSelectionOperands(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&,
    std::span<std::optional<analysis::WorkBlockId>> joins, std::span<const analysis::OpId> suffix_calls,
    std::span<const analysis::OpId> earlier_operands);
// Tentatively attach verified result compositions to selection prefixes. On a
// failed full evaluation replay, the original composition remains unmodified.
enum class SavedSelectionReplay : std::uint8_t { kDiscover, kPublished };
struct SavedSelectionExposure {
  bool reference = false;
  bool literal_fields = false;
};
bool TryResultSavedSelections(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&,
    const ForOfEvaluationInput*, const analysis::ExceptionRegions*, SavedSelectionReplay,
    SavedSelectionExposure&);
// Compose enclosing calls made available by the just-published selections.
bool ExtendResultSavedSelections(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&,
    const ForOfEvaluationInput*, const analysis::ExceptionRegions*, SavedSelectionExposure);
// Extend an unresolved phased plan without replacing any sealed selection,
// phi schedule, or snapshot correspondence.
enum class RetainedArmStage : std::uint8_t { kAny, kIndependent };
// Deferred identifies a covered Reference that can be retried after the
// original routes. Its speculative placements have been discarded.
enum class RetainedArmTrial : std::uint8_t { kRefused, kDeferred, kPublished };
RetainedArmTrial TryRetainedCopyArms(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&,
    analysis::OpId missing_call, const ForOfEvaluationInput*, const analysis::ExceptionRegions*,
    RetainedArmStage = RetainedArmStage::kAny);
void VerifyPhaseSelectionOperands(const analysis::ValueProgram&, const EvaluationPlan&, TreeCheckBudget&);
void BuildPhasedObjectOperands(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&);
void BuildInitialStagedOperands(const analysis::ValueProgram&, EvaluationPlan&, TreeCheckBudget&,
    const InitialPhaseSelections&);
void VerifyPhasedObjectOperands(const analysis::ValueProgram&, const EvaluationPlan&, TreeCheckBudget&);
// An inline, already selected construction at an original staged definition
// is checked by the aggregate effect/catch proof, including across blocks.
bool PhasedLiteralOperand(const analysis::ValueProgram&, const EvaluationPlan&, analysis::OpId);
// Lookup by original branch on a freshly verified plan, including partial
// control children that share their parent's original phi without a fake use.
const PhaseSelectionOperand* FindPhaseSelectionOperand(const analysis::ValueProgram&, const EvaluationPlan&, analysis::OpId branch);
// Candidates for original-site phi assignments. Source control must bind the
// whole family before owning any prefixes; the AST independently checks scope.
std::vector<PhaseSelectionOperand> FindPhaseSelectionBindings(const analysis::ValueProgram&,
    const EvaluationPlan&, std::span<const SelectionRegion>, TreeCheckBudget&,
    std::span<const analysis::OpId> literal_roots = {});
// Only after fresh evaluation verification, which checks the contracted
// diamond's effect intervals and its exclusively owned incoming values.
bool CrossLogicalInline(const analysis::ValueProgram& graph, const EvaluationPlan& plan, analysis::OpId producer);
// Local verification still checks the original forest at original block sites.
// The separate forward interval proof checks the proposed cross-region edges.
OpEvaluation BeforeLogicalFusion(const analysis::ValueProgram& graph, const EvaluationPlan& plan, std::size_t operation);
// A raw register update inside an inline postfix expression keeps its own
// effect and throw site. Its source execution owner is the paired conversion.
inline std::optional<analysis::OpId> InlinePostfixOwner(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId update) {
  if (plan.operations[update.value].kind != EvaluationKind::kPostfixUpdate) return {};
  const auto conversion = PostfixSource(graph, plan, update);
  if (conversion && PostfixUpdateOf(graph, plan, *conversion) == update &&
      BeforeLogicalFusion(graph, plan, conversion->value).kind == EvaluationKind::kInline) return conversion;
  return {};
}

}  // namespace abcd::source
#endif
