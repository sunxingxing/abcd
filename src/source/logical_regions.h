// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_LOGICAL_REGIONS_H_
#define ABCD_SOURCE_LOGICAL_REGIONS_H_
#include <array>
#include "condition_prefix.h"

#include "control_plan.h"
#include "joint_selection_use.h"
#include "abcd/source/source_tree.h"
#include "literal_field_types.h"
#include "truth_domains.h"

namespace abcd::source {
class TreeCheckBudget;
struct EvaluationPlan;
struct ExceptionTreeInput;
struct ReferenceArguments;
// Predicate continuations inherited from the verified shared decision.
std::vector<std::optional<analysis::WorkBlockId>> IndexSharedDecisionJoins(
    const ControlPlan&, TreeCheckBudget&);
// Control ancestry only. The returned block identifies a candidate result
// join; it does not prove that a predicate or either arm can move.
std::optional<analysis::WorkBlockId> SelectionDecisionJoin(
    const analysis::ValueProgram&, const ControlPlan&, analysis::OpId,
    std::span<const std::optional<analysis::WorkBlockId>> shared_joins = {});
// A value-selection diamond, not permission to move effects across its header.
// The expression planner must still own the RHS subtree, remove its phi copies,
// and preserve the order of every surrounding call/reference before emission.
struct SelectionChild { analysis::OpId branch; };
// A dominating entry/private snapshot, read again without replaying its producer.
// Forwarded from the original incoming edge, without owning the producer.
// Source can read a retained binding or spell an independently proved immediate.
struct SelectionSnapshot { analysis::ValueId value; };
// The original phi occurrence observes the RHS after its proved assignment.
// No synthetic SSA value: the assignment certificate retains the exact use.
struct SelectionAssignment { analysis::UseId input; };
struct SelectionCondition {
  analysis::OpId branch;
  bool shared_on_taken;
  // An additional direct edge that supplies the same retained consequent.
  // The first predicate's edge remains SelectionRegion::keep_input.
  std::optional<analysis::EdgeId> shared_input;
};
struct SelectionPureTest {analysis::OpId operation;PureTruthTest meaning;};
// Representation of a proved retained-value truth selection. The original
// arms/edges remain authoritative; this is not another control recognizer.
using SelectionOperand = std::variant<analysis::ValueId, analysis::SpecialValue,
    analysis::IntegerLiteral, analysis::Float64Bits, SelectionChild, SelectionSnapshot, SelectionAssignment>;
// The operation evaluated by this leaf. Forwarding a snapshot does not
// take ownership of its earlier producer.
std::optional<analysis::OpId> SelectionArmProducer(const analysis::ValueProgram&,
    const EvaluationPlan&, const SelectionOperand&);
struct SelectionLogical {
  TreeLogical operation;
  analysis::ValueId value;
  analysis::UseId input;
  bool keep_consequent;
  std::vector<analysis::OpId> truths;
  // A domain-partitioned subtree may share the root phi (e.g. separate null
  // and undefined tests). Preserve every original region and edge; only their
  // pure truth/constant occurrences share the native logical expression.
  std::optional<analysis::OpId> shared_owner;
  std::optional<SelectionOperand> shared_right;
  std::optional<analysis::UseId> shared_keep;
  std::vector<analysis::OpId> shared_branches;
};
inline SelectionOperand SelectionLeaf(const analysis::ValueOperand& value) {
  return std::visit([](const auto& input) -> SelectionOperand { return input; }, value);
}
enum class ConstructionArmDiscovery : std::uint8_t { kExisting, kCandidates, kPendingReferences, kPublished };
// An original expression output, not a native-expression certificate.
// Candidate discovery is private to evaluation planning. Existing source
// consumers see only explicitly published, independently checked proposals.
struct SelectionConstructionArm {
  ControlId control;
  analysis::OpId producer;
  analysis::UseId input;
  analysis::EdgeId entry, exit;
};
std::size_t DiscardedSelectionsBytes(const std::vector<DiscardedSelection>&, TreeCheckBudget&);
struct SelectionRegion {
  TreeLogical operation;
  analysis::OpId boolean;
  analysis::OpId branch;
  analysis::ValueId merged;
  analysis::ValueId left;
  SelectionOperand right;
  analysis::WorkBlockId header;
  std::optional<analysis::WorkBlockId> keep;
  // Absent when the arm is the bare branch edge into the join: its phi input
  // is an already available value, so the arm owns no block or operation.
  std::optional<analysis::WorkBlockId> evaluate;
  analysis::WorkBlockId join;
  std::optional<analysis::EdgeId> keep_input;
  std::optional<analysis::EdgeId> evaluate_input;
  // Present for a true/false value selection; left is its actual predicate.
  std::optional<SelectionOperand> consequent;
  // Conditional arms may start with empty jump corridors. Their final blocks
  // remain keep/evaluate. A subset of a shared phi must stay an assignment at
  // this branch, never replace the phi's other incoming values.
  std::optional<ControlId> keep_path;
  std::optional<ControlId> evaluate_path;
  bool complete_phi = true;
  // Exactly one containing selection may own this branch as an expression.
  std::optional<analysis::OpId> parent;
  // Latest nonconstant dependency needed before a fused join consumer.
  std::optional<analysis::OpId> last_dependency;
  // A shared-arm decision retains every original scalar predicate and its
  // conditional evaluation path. These are disjoint, flat ownership lists,
  // never a copied CFG or an unconditional evaluation of the RHS.
  std::vector<SelectionCondition> conditions;
  [[nodiscard]] bool HasSharedInputs() const {
    return conditions.size() > 1 && conditions[1].shared_input.has_value();
  }
  std::vector<ControlId> condition_blocks;
  // Candidate discovery records the exact References whose member reads
  // must be inline before their containing decision can be published.
  std::vector<analysis::OpId> pending_references;
  // A complete child phi may feed exactly one parent phi through its own
  // pure jump-only join. Preserve that actual edge use, not an alias between
  // the two phi identities or permission to move a join's effects.
  std::optional<analysis::UseId> forwarded;
  // Complete value selections evaluated only inside a decision's RHS prefix.
  // They retain their own phi/edge identity and must fuse before this owner.
  std::vector<ControlId> prefix_regions;
  std::optional<analysis::OpId> prefix_parent;
  // An arm may apply one owned suffix to an inner selected value before
  // supplying its outer phi. The child join stays on that arm's path.
  std::vector<analysis::OpId> arm_prefixes;
  // The first nested selection on each arm can have earlier eager inputs
  // evaluated after the outer decision. Keep the original path boundary.
  std::optional<analysis::WorkBlockId> arm_entry;
  // Original phase blocks on short-circuited scalar-test paths. The control
  // adapter binds these to condition_blocks without conflating the ID spaces.
  std::vector<analysis::WorkBlockId> condition_phases;
  // Initialized lexical guards in the bound expression paths have no
  // executable source throw. Close snapshot emission can use this ownership
  // to avoid creating a statement outside the selected path.
  std::vector<analysis::OpId> initialized_guards;
  std::optional<SelectionLogical> logical;
  // Present only after the complete original-site binding family is bound to
  // source control. Empty on the root; child prefixes stay in selected arms.
  std::optional<std::vector<analysis::OpId>> original_prefix;
  std::vector<ConditionPrefix> original_condition_prefixes;
  // Discarded roots found on the original path to a short-circuit test.
  // The phased prefix index must still prove their placement and dispatch.
  std::vector<ConditionPrefix> condition_effect_candidates;
  // Semantic components survive either existing selection representation.
  // Source verification publishes them once; recovery never re-reads opcodes.
  std::vector<SelectionPureTest> tests;
  std::vector<SelectionConstructionArm> constructions;
  // Each leaf executes its original parallel bundle and reads the selected
  // destination. Sibling phi destinations stay live after this expression.
  bool copy_arms = false;
  // Standalone expression roots executed before the selected edge value.
  // A single ordered list keeps both original arms disjoint.
  std::vector<analysis::OpId> arm_effects;
  std::size_t consequent_effects = 0;
  [[nodiscard]] std::span<const analysis::OpId> ArmEffects(bool consequent) const {
    const std::span<const analysis::OpId> effects = arm_effects;
    return consequent ? effects.first(consequent_effects) : effects.subspan(consequent_effects);
  }
};
[[nodiscard]] std::size_t SelectionRegionsBytes(const std::vector<SelectionRegion>&,
    TreeCheckBudget&);
inline bool IsSelectionConstant(const analysis::ValueProgram& graph, analysis::OpId id) {
  if (id.value >= graph.ops.size()) return false;
  const auto& op = graph.ops[id.value];
  return op.life == analysis::ValueLife::kLive && std::holds_alternative<analysis::ValueCopy>(op.operation) &&
      op.result && op.use_count == 1 && op.first_use.value < graph.uses.size() &&
      !std::holds_alternative<analysis::ValueId>(graph.uses[op.first_use.value].operand) &&
      op.normal == analysis::LanguageEffect::kNone && op.before_throw == analysis::LanguageEffect::kNone &&
      op.exceptional == analysis::ExceptionalCompletion::kImpossible;
}
// Requires verified simplified normal IR and its verified ControlPlan. Finds
// ToBoolean diamonds with a single result phi, including an empty keep arm.
// O(operations + values + uses + control nodes), with indexed block summaries;
// never scans the whole graph separately for each branch or phi.
[[nodiscard]] std::vector<SelectionRegion> FindLogicalRegions(
    const analysis::ValueProgram& graph, const ControlPlan& control, TreeCheckBudget* budget = nullptr);
// Select short-circuit regions or two-arm conditional regions. Every selected
// arm must be one owned evaluation subtree; the predicate remains at its site.
[[nodiscard]] std::vector<SelectionRegion> FindSelectionExpressions(
    const analysis::ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, TreeCheckBudget& budget,
    const ExceptionTreeInput* exceptions = nullptr,
    std::span<const JointSelectionUse> joints = {},
    // False: discovery without the plan's committed joint proofs (the
    // proposal search itself, identical before and after commitment).
    bool committed_joints = true,
    ConstructionArmDiscovery constructions = ConstructionArmDiscovery::kPublished,
    std::vector<DiscardedSelection>* discarded = nullptr);
// Project only branch-owned pure truth equations testing the exact retained
// SSA value. Copies/aliases, unary composition and predicate polarity share
// one indexed proof; VM numeric predicates require a Boolean input.
void ProjectSelectionLogicals(const analysis::ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, std::span<SelectionRegion> regions, TreeCheckBudget& budget,
    std::span<const JointSelectionUse> joints = {});
// Candidate discovery from checked phase/SSA edges before a control tree is
// available. Endpoints are original block IDs; keep_path/evaluate_path remain
// empty until FindPhasedSelections binds the actual control owner.
// When requested by the builder, record the immediate copies that block an
// otherwise complete composed predicate. Replay uses their published placement.
// Operand proof callers can take the literal-aware predicate roots from this
// discovery pass. These roots describe the current evaluation placements.
[[nodiscard]] std::vector<SelectionRegion> FindPhasedPhiSelections(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation, TreeCheckBudget& budget,
    std::optional<ReferenceArguments>* arguments = nullptr,
    std::vector<std::uint8_t>* repeated_immediates = nullptr,
    std::vector<analysis::OpId>* literal_roots = nullptr);
// Phased adapter for the same SelectionRegion/AST path. Requires verified
// control/evaluation. Original phase blocks, phi occurrences and catch edges stay
// authoritative. Selected expression arms cannot require pre-throw copies.
[[nodiscard]] std::vector<SelectionRegion> FindPhasedSelections(
    const analysis::ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, TreeCheckBudget& budget,
    const ExceptionTreeInput* exceptions = nullptr);
// Indexed eligible LHS producers; only the exact predicate/keep-edge pair is
// projected. Requires checked value uses and base evaluation placements. Each
// producer stays in its header, across no observable event/environment change.
[[nodiscard]] std::vector<std::optional<analysis::UseId>> FindLogicalLeftInputs(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation, TreeCheckBudget& budget);
// Pinned predicate meaning over the verified input category. A numeric VM
// predicate may use JS truth domains only when its input proof permits it.
// Reused for native conditional correspondence; this proves no movement.
[[nodiscard]] std::optional<PureTruthTest> PureBranchTruth(
    const analysis::ValueProgram&,analysis::OpId);
}  // namespace abcd::source
#endif
