// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "member_update.h"
#ifndef ABCD_SOURCE_EVALUATION_PLAN_H_
#define ABCD_SOURCE_EVALUATION_PLAN_H_
#include "../analysis/value_operation.h"
#include "condition_prefix.h"
#include "for_of_evaluation_plan.h"
#include "template_construction.h"
#include "joint_selection_use.h"
#include "literal_field_types.h"

#include <algorithm>
#include <array>
#include <span>
#include <variant>
#include "abcd/source/source_tree.h"
#include "phi_copies.h"
#include "for_in_events.h"
#include "concurrent_completion.h"
#include "abcd/source/evaluation_failure.h"
#include "exception_copies.h"
#include "exception_copy_emission.h"
#include "exception_result_stages.h"
#include "literal_plan.h"
#include "cell_evaluation.h"
#include "module_guards.h"
#include "hole_protocol.h"
#include "class_initializers.h"
#include "class_self_order.h"
#include "../analysis/guarded_reads.h"
#include "abcd/source/call_reference.h"

namespace abcd::source {
struct ObjectRestPlan;
struct CallRouteNote {
  analysis::OpId call;
  CallRouteRefusal refusal;
};
enum class BranchPolarity : std::uint8_t { kTaken, kFallthrough };
struct ConstructionArmInput {
  analysis::EdgeId entry;
  analysis::UseId input;
};
// Several complete source operands may execute within one original arm. Its
// interval and original use are checked together by the evaluation verifier.
struct ConstructionArmInterval { ConstructionArmInput input; };
using ConstructionArmPlacement = std::variant<std::monostate, ConstructionArmInput, ConstructionArmInterval>;
inline const ConstructionArmInput* ConstructionInput(const ConstructionArmPlacement& arm) {
  if (const auto* interval = std::get_if<ConstructionArmInterval>(&arm)) return &interval->input;
  return std::get_if<ConstructionArmInput>(&arm);
}
struct ConstructionSelection {
  analysis::OpId branch;
  // One branch has two original arms. Only the arms that needed construction
  // coverage are recorded here, keyed by the original entry edge.
  std::array<ConstructionArmPlacement, 2> arms;
};
// kPhiInput owns a sole executable incoming-copy RHS at its original edge.
// Original availability, effects and exceptional staging prove placement;
// it is neither a value snapshot nor permission for arbitrary movement.
// kLogicalLeft owns one native logical LHS: its original boolean use and
// retained phi input are two observations of that single expression result.
// kLogicalValue owns a logical/conditional result at one join consumer; logical_values
// identifies the eliminated phi location. Its cross-region inputs need interval proof.
// kPredicateSnapshot is the historical name for an eager use-site assignment:
// one consumer saves the value, all remaining occurrences read its private slot.
// Consumer syntax does not decide admission; reference/repeated-input boundaries
// and the independently checked effect interval still own that permission.
// kArrayCursor is a non-observable cursor/length step discharged by the
// current ArrayInitializationPlan, never a general-purpose pure elision.
enum class EvaluationFlow : std::uint8_t { kNormal, kPhased };
enum class LogicalObservations : std::uint8_t { kOrdinary, kJoint };
struct OpEvaluation {
  EvaluationKind kind = EvaluationKind::kRemoved;
  std::optional<analysis::UseId> consumer;
  std::optional<TemporaryReason> temporary;
  // A selected phi can use either the ordinary consumer proof or the
  // joint test/keep census. Replay must check the proof actually used.
  LogicalObservations logical_observations = LogicalObservations::kOrdinary;
  // A live immediate is spelled at each use. Its pure copy has no statement.
  bool repeats_immediate : 1 = false;
  // The normal selection executes the complete original parallel bundle on
  // each leaf edge, including the selected destination's binding.
  bool copies_selection_arms : 1 = false;
  // A checked selection interval owns this save at the first source read.
  // The original eager forest would read the same value at a different use.
  bool projected_snapshot : 1 = false;
  bool operator==(const OpEvaluation&) const = default;
};
// Ordered roots executed before the value of an exact eager argument.
// A root keeps its original placement and saves its result if still observed.
struct ArgumentPrefixes {
  struct Range {
    std::size_t first = 0, count = 0;
    // The local replay retains these roots at their original sites. The
    // Reference interval independently checks their placement in the argument.
    bool logical_reference = false;
  };
  std::vector<Range> operands;
  std::vector<analysis::OpId> roots;
  std::vector<std::optional<analysis::UseId>> owners;
  std::size_t RetainedBytes() const {
    return roots.capacity() * sizeof(analysis::OpId) +
        owners.capacity() * sizeof(std::optional<analysis::UseId>) +
        operands.capacity() * sizeof(Range);
  }
  std::span<const analysis::OpId> For(analysis::UseId use) const {
    if (use.value >= operands.size()) return {};
    const auto range = operands[use.value];
    if (range.first > roots.size() || range.count > roots.size() - range.first) return {};
    return std::span(roots).subspan(range.first, range.count);
  }
  bool Owns(analysis::OpId op) const {
    return op.value < owners.size() && owners[op.value].has_value();
  }
  bool InLogicalReference(analysis::UseId use) const {
    return use.value < operands.size() && operands[use.value].logical_reference;
  }
};
struct ResultSavedOperand { analysis::OpId producer; OpEvaluation placement; };
struct ResultSavedComposition {
  std::vector<analysis::OpId> roots;
  std::vector<ResultSavedOperand> operands;
};
struct ResultSavedEvaluation {
  ExceptionResultStages stages;
  ResultSavedComposition composition;
  // Original placements remain independently checked; publication also proves
  // exact agreement between each declared replacement and the actual plan.
  std::vector<OpEvaluation> original;
  // Selection corridors may borrow these independently verified subtrees
  // only after the joint schedule has passed evaluation verification.
  bool selection_prefixes = false;
};
// Conditional child-body/capture/write obligation, not a validated child.
// Sorted creation OpIds; distinct child owners are checked by AST ownership.
struct FunctionBinding {
  analysis::OpId creation;
  FunctionOwnerId child;
  // Parent mutable CellIds, in the child's incoming-cell order. Input/work
  // CaptureCells evidence must independently justify every edge at publication.
  std::vector<CellId> captures;
  // Object-literal key ordinal when creation is a buffered object allocation.
  std::uint32_t property = analysis::kNoLiteralProperty;
  [[nodiscard]] std::pair<analysis::OpId, std::uint32_t> Key() const { return {creation, property}; }
};
// Conditional source-module obligation. Original ModuleGuards and metadata
// binding must independently justify each entry before publishing any source.
// A guarded pair, or a parent-proven initialized load without a guard, becomes
// one throwing live-binding read. Absence never removes an original Hole check.
struct ModuleEvaluation {
  ModuleReadSite pair;
  analysis::ValueModuleRead read;
  ModuleSymbol target;
};
enum class NaNProjection : std::uint8_t { kExact, kIntegerCoercion };
struct PhaseCallReference {
  analysis::OpId callee, call;
  bool operator==(const PhaseCallReference&) const = default;
};
struct PhaseArgumentOperand {
  analysis::OpId producer;
  analysis::UseId argument;
  // The final argument also contains separately checked earlier operand
  // roots. The composition verifier replays their exact source order.
  bool composed_prefix = false;
  // First operation of an independently composed argument interval.
  std::optional<analysis::OpId> first = {};
  bool operator==(const PhaseArgumentOperand&) const = default;
};
struct PhaseSelectionArm {
  analysis::OpId parent;
  bool operator==(const PhaseSelectionArm&) const = default;
};
// A source-control candidate, never an eager EvaluationPlan placement.
// The original branch writes its retained phi once. There is no eager use
// owner and no permission to move the family into a later consumer. Control
// binding and the independent AST catch-scope check discharge original scope.
struct PhaseSelectionBinding {
  bool operator==(const PhaseSelectionBinding&) const = default;
};
// Proof domain, not movement permission. Preserve the predicate-only schedule
// if it closes every member Reference; selection enclosure is a bounded retry.
// Every selection verifier independently reconstructs the selected domain.
enum class PhasePrefixDomain : std::uint8_t { kPredicate, kSelection };
enum class PhaseSelectionPlacement : std::uint8_t { kExpression, kStatements, kValueRegions };
struct PhaseSelectionDomain {
  PhaseSelectionDomain(PhaseSelectionPlacement placement) : placement(placement) {}
  PhaseSelectionDomain(const ExceptionControl& projection, std::optional<abc::CodeOffset> invocation_end = {})
      : projection(&projection), invocation_end(invocation_end) {}
  PhaseSelectionPlacement placement = PhaseSelectionPlacement::kExpression;
  const ExceptionControl* projection = nullptr;
  std::optional<abc::CodeOffset> invocation_end;
  std::optional<analysis::OpId> retain_indexed_selections;
  // Discovery only. Independent replay must account for every published row.
  std::optional<analysis::OpId> retain_branch;
  std::span<const analysis::OpId> eager_references;
  // Only a rejected draft can request replanning a hidden iterator save.
  std::optional<analysis::OpId> implicit_save;
  std::span<const std::optional<analysis::ValueId>> catch_sources;
  CatchPhiBindings catch_mode = CatchPhiBindings::kPreserve;
};
struct PhaseSelectionControl {
  analysis::WorkBlockId header;
  // A nested arm can terminate at its parent's original join.
  std::optional<analysis::WorkBlockId> join;
  bool operator==(const PhaseSelectionControl&) const = default;
};
struct PhaseComposedJoin {
  analysis::WorkBlockId block;
  analysis::UseId argument;
  bool operator==(const PhaseComposedJoin&) const = default;
};
// An explicit-call surface may need the saved receiver after the property
// read. Keep that use in the common evaluation census from the start.
enum class ReceiverUses : std::uint8_t { kMemberReference, kExplicit, kRetainLexical };
inline ReceiverUses SelectReceiverUses(HostOperationSet host,
    ReceiverUses base = ReceiverUses::kMemberReference) {
  return host.Contains(HostOperation::kCallReceiver) ? ReceiverUses::kExplicit : base;
}
struct PhaseSelectionOperand {
  // Direct eager operands and member arguments share control ownership. A
  // member Reference additionally retains its original callee/receiver order.
  // Control children have a typed parent. Their optional input is the exact
  // phi-edge occurrence forwarding a distinct child result to that parent.
  std::variant<analysis::OpId, PhaseCallReference, PhaseSelectionArm, PhaseSelectionBinding> owner;
  analysis::OpId branch;
  analysis::ValueId value;
  std::optional<analysis::UseId> input;
  std::optional<analysis::OpId> transport;
  // Syntax still consumes input at Consumer(). Inline pure dependencies and
  // checked outer selections carry the original execution/exception scope.
  analysis::OpId execution;
  // A staged expression can install a different snapshot before its eager
  // tail. The original throwing root owns the selection's prefix saves.
  std::optional<analysis::OpId> prefix_dispatch;
  std::vector<analysis::OpId> prefix;
  std::vector<ConditionPrefix> condition_prefixes;
  std::vector<PhaseCallReference> ancestors;
  // Saved operands wholly inside the Reference interval. An exact use can
  // be on the call or inside an earlier eager argument. These uses commit
  // inline with the callee and the selections in their argument.
  std::vector<PhaseArgumentOperand> operands;
  // The selected value is also read after its first test (`($v = a || b)?.c`):
  // that test saves it and the guarded reads use the save.
  bool saved = false;
  // Preserve the transport's pre-composition placement. Saving the selection
  // does not imply that the register copy itself has multiple observations.
  std::optional<OpEvaluation> transport_origin;
  // The exact operand meets an independently composed suffix at its join.
  // The enclosing argument may differ from the selected use inside it.
  std::optional<PhaseComposedJoin> composed_join;
  [[nodiscard]] const PhaseCallReference* ComposedReference() const {
    if (!composed_join) return nullptr;
    if (const auto* reference = std::get_if<PhaseCallReference>(&owner)) return reference;
    return ancestors.empty() ? nullptr : &ancestors.front();
  }
  bool copy_arms = false;
  // The callee read and invocation keep distinct original Before schedules.
  bool separate_stages = false;
  // The eager operation within a staged literal installs its own Before
  // save after the selection commits the normal arm copies.
  bool stages_literal_operand = false;
  // Innermost enclosing references proved to share both stages. The base
  // staged reference, if stored in ancestors, precedes these entries.
  std::uint32_t staged_ancestors = 0;
  [[nodiscard]] const PhaseCallReference* StagedCall() const {
    if (!separate_stages) return nullptr;
    if (const auto* reference = std::get_if<PhaseCallReference>(&owner)) return reference;
    return ancestors.empty() ? nullptr : &ancestors.front();
  }
  [[nodiscard]] bool HasOperandStage() const { return stages_literal_operand || StagedCall(); }
  // Retained normal definitions between the selected join and invocation.
  std::vector<analysis::OpId> trailing;
  [[nodiscard]] analysis::OpId Consumer() const {
    if (const auto* reference = std::get_if<PhaseCallReference>(&owner)) return reference->call;
    if (const auto* arm = std::get_if<PhaseSelectionArm>(&owner)) return arm->parent;
    if (std::holds_alternative<PhaseSelectionBinding>(owner)) return branch;
    return std::get<analysis::OpId>(owner);
  }
  bool operator==(const PhaseSelectionOperand&) const = default;
};
enum class GuardedReadRole : std::uint8_t { kRead, kGuard };
struct GuardedReadPeer {
  analysis::OpId operation;
  GuardedReadRole role;
  analysis::GuardedValueUse value_use = analysis::GuardedValueUse::kObserved;
};
// An unmet member reference composed over an independently verified eager
// interval. An empty branch list denotes a linear staged literal interval.
// Selection branches retain their original phi and edge identities.
struct LogicalReferenceRoute {
  analysis::OpId call;
  std::vector<analysis::OpId> branches;
  // Proved over the consumer tree that includes a literal argument's fields
  // (tried only after the plain tree fails); the verifier rebuilds the same.
  bool literal = false;
  // Separately ordered domains evaluated inside the route's conditional arms.
  // Their original containment and joint keep edges are rebuilt by verification.
  std::vector<analysis::OpId> prefixes;
  // Reused prefixes whose complete local domains are verified separately.
  // They are dependencies of this route, never events owned twice by it.
  std::vector<analysis::OpId> independent_prefixes;
};
struct EvaluationPlan {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::vector<OpEvaluation> operations;
  std::optional<ResultSavedEvaluation> result_saved;
  // Empty functions retain no member-update arenas or per-vector headers.
  std::shared_ptr<const MemberUpdatePlan> member_updates;
  std::shared_ptr<const TemplateConstructions> templates;
  // Ordinary phi copies execute at incoming boundaries. Selected logical_values
  // consume both inputs in one expression instead; this table still proves
  // original values/schedules, not their eventual AST edge placement.
  std::optional<PhiCopies> phis;
  std::optional<ConcurrentCompletion> concurrent;
  std::shared_ptr<const ForInPlan> for_in;
  std::shared_ptr<const ForOfEvaluationPlan> for_of;
  std::optional<ForInEvents> for_in_events;
  std::optional<LiteralPlan> literals;
  // Candidate schedules borrow the same checked cell facts and complete
  // deferred declarations before sharing this owner.
  std::shared_ptr<const CellEvaluation> cells;
  std::vector<FunctionBinding> functions;
  std::vector<ModuleEvaluation> modules;
  // Native checked cell reads execute at the original guard, independently
  // rooted. The raw load is not an initialized/nonthrowing access proof.
  std::vector<analysis::GuardedRead> guarded_reads;
  std::vector<std::optional<GuardedReadPeer>> guarded_peers;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  std::shared_ptr<const ObjectRestPlan> object_rest;
  // Invocation count/tail obligation, not a native JS arguments binding.
  std::optional<analysis::ArgumentFrameFact> arguments;
  std::vector<std::optional<analysis::OpId>> assignment_values;
  std::vector<std::optional<analysis::UseId>> assignment_consumers;
  EvaluationFlow flow = EvaluationFlow::kNormal;
  SourceContract call_spread_contract = kSourceContract;
  std::optional<ExceptionCopies> exceptions;
  ExceptionStageDomain exception_stage_domain = ExceptionStageDomain::kOriginal;
  ExceptionCopyEmission exception_emission;
  // Flat, independently checked copy/phi identities in either flow. Exact
  // imports retain original transport anchors; optimization is optional.
  // Catch bindings and unresolved mutable phi
  // locations retain their original identity and first snapshot.
  std::vector<analysis::ValueId> aliases;
  std::optional<HoleProtocol> holes;
  std::vector<ClassInitializerCall> class_initializers;
  ClassProjection class_projection;
  std::shared_ptr<const SendableFunctionStorage> sendable_function_storage;
  // Original install identities share the unchanged creator arena. The class
  // projection still checks that each belongs to its actual effect corridor.
  std::shared_ptr<const ClassPrivateInstallations> private_installations;
  // Prepared method input owns this topology. The plan retains its lifetime
  // for independent checking of retained Sendable class stores.
  std::shared_ptr<const analysis::ValueEnvironments> sendable_environments;
  // Separate inventories retain their receiver-domain proof. The merged owner
  // index exists only when object definitions are requested; class-only plans
  // reuse the class index. A projected event is not an ordinary function value.
  std::vector<MemberDefinitionSite> object_definitions;
  std::vector<std::optional<analysis::OpId>> member_owners;
  bool guarded_member_operands = false;
  std::vector<ClassDefinitionSite> class_definitions;
  std::vector<ClassPrototypeRead> class_prototype_reads;
  analysis::ClosureWrites closure_writes = analysis::ClosureWrites::kUnknown;
  // A family publication owner must match every original capture occurrence
  // and supply direct, forwarded, class and signature demands before opting in.
  enum class CellCoverage : std::uint8_t { kAccesses, kFamily };
  CellCoverage cell_coverage = CellCoverage::kAccesses;
  // Conditional protocol obligation: the same derived owner, or actual capture
  // edges to its preserved receiver cells. The family factory discharges this
  // against unchanged input/work pairs after default recovery, never Language alone.
  std::vector<analysis::OpId> receiver_guards;
  // Indexed by update operation; original ToNumeric producer, independently checked.
  std::vector<std::optional<analysis::OpId>> numeric_updates;
  // Conversion-indexed inverse of the same relation, including copied operands.
  std::vector<std::optional<analysis::OpId>> numeric_successors;
  std::optional<DerivedNativeProtocol> derived_protocol;
  // Phi values exclusively owned by native logical or conditional expressions, indexed by
  // ValueId. Each entry points to its original conditional branch operation.
  std::vector<std::optional<analysis::OpId>> logical_values;
  // Selected operands sorted by consumer and original UseId. Each phi owns
  // its original control interval; member operands additionally retain the
  // shared Reference and prefix. Ordinary inline edges differ.
  std::vector<PhaseSelectionOperand> phase_selections;
  PhasePrefixDomain phase_prefix_domain = PhasePrefixDomain::kPredicate;
  PhaseSelectionPlacement phase_selection_placement = PhaseSelectionPlacement::kExpression;
  // A retry can keep the original phi bindings for the early operands of
  // one private array. Selection refresh must preserve that choice.
  std::optional<analysis::OpId> retain_indexed_selections;
  // Discovery only. Independent replay must account for every published row.
  std::optional<analysis::OpId> retain_branch;
  // An indexed construction refused by the linear literal planner. Only
  // chooses the proof to replay; the array verifier checks every write.
  std::optional<analysis::OpId> indexed_array_trial;
  // Sorted unresolved invocations for this trial. Membership only enables
  // a proof attempt. Each lookup retains its own suffix and dispatch proof.
  std::vector<analysis::OpId> eager_references;
  bool RequestsEagerReference(analysis::OpId call) const {
    return std::binary_search(eager_references.begin(), eager_references.end(), call);
  }
  // A late selection can retain the original producers of a parallel copy
  // arm. Keep that admission available to independent source replay.
  bool retained_copy_arms = false;
  // Sorted by original header. A forward value region lists its allowed
  // branch owners. Other projections list terminal branches that cannot own
  // a root expression followed by its consumer.
  std::vector<PhaseSelectionControl> phase_selection_controls;
  std::optional<abc::CodeOffset> invocation_end;
  ReceiverUses receiver_uses = ReceiverUses::kMemberReference;
  std::vector<std::optional<analysis::OpId>> phase_children;
  // Direct and ancestor callee references, indexed by original operation.
  // Entries are separately checked; they never license a .call substitution.
  std::vector<std::optional<analysis::UseId>> phase_references;
  // Exact owned occurrences of normal-flow closed pure expressions. Separate
  // from logical selection and phased event/catch certificates.
  std::vector<std::optional<analysis::UseId>> closed_expressions;
  // Original cross-block occurrences owned by the ordinary corridor forest.
  // Verification reconstructs execution coordinates and the full event order.
  std::vector<std::optional<analysis::UseId>> normal_expressions;
  ArgumentPrefixes argument_prefixes;
  std::vector<std::optional<analysis::UseId>> phase_transports;
  std::vector<std::optional<analysis::OpId>> phase_prefixes;
  // Ascending execution roots whose final-ownership trees were composed across
  // committed selections (phase_composition.h). Each is independently re-proved.
  std::vector<analysis::OpId> phase_compositions;
  // Subset of roots whose composition replays already sealed operand routes.
  std::vector<analysis::OpId> phase_reference_replays;
  std::vector<LogicalReferenceRoute> logical_reference_routes;
  // Original operand sites whose saved producer moves into a straight-line
  // member argument together with a verified native literal.
  std::vector<std::optional<analysis::UseId>> linear_reference_operands;
  std::vector<JointSelectionUse> joint_selection_uses;
  // Ascending selection phis saved by their first test (`($v = a || b)?.c`).
  // The owning route (joint uses, or phased selection operands) re-proves it.
  std::vector<analysis::ValueId> saved_selections;
  // Checked capture trees rooted at a call or an earlier argument separately
  // owned by its selection proof. Both are re-proved before this certificate
  // can replace ordinary corridor equations.
  std::vector<analysis::OpId> checked_compositions;
  std::vector<GuardedCallFailure> checked_failures; // Sorted by call; diagnostics only.
  // First refusal of the phased selection route per consumer, sorted by call.
  std::vector<CallRouteNote> call_route_refusals;
  // Pure immediate occurrences whose surviving uses span an earlier
  // argument and a checked selection of the same unresolved Reference.
  std::vector<PhaseArgumentOperand> repeated_argument_immediates;
  // Original phi inputs certified by a private literal arm view. Independently
  // rederived before exempting these allocations from the phased root pin.
  std::vector<std::optional<analysis::UseId>> literal_arm_inputs;
  // Buffered allocations own a chain of staged definitions across source operands.
  // Indexed by allocation, pointing to the last definition. Normal selected
  // objects and phased operand composition share the native forest/placement.
  // Original snapshots, external leaves, effects and catches remain checked.
  std::vector<std::optional<analysis::OpId>> logical_objects;
  // Private definitions materialized together at the original final commit.
  // Earlier operands keep their original evaluations and retained bindings.
  std::vector<std::optional<analysis::OpId>> retained_literal_definitions;
  // Replay each published construction arm at its original entry and phi use.
  // Recheck the whole arm after placement, even if it now also looks ordinary.
  std::vector<ConstructionSelection> construction_selections;
  // Effect-snapshot roots re-owned inline by a consumer once a predicate
  // snapshot at a later operand of that consumer absorbs the intervening
  // event (`s.charCodeAt($t = ++i)`): the read keeps its place before the
  // argument. Before logical fusion they are still the original roots;
  // VerifyPredicateSnapshots re-proves each one's interval.
  std::vector<std::uint8_t> snapshot_operands;
  LiteralFields literal_fields;
  std::vector<NaNProjection> integer_nans;
  std::optional<ClassSelfOrder> self_order;
};
inline std::optional<analysis::OpId> RetainedLiteralOwner(
    const EvaluationPlan& plan, analysis::OpId id) {
  return id.value < plan.retained_literal_definitions.size() ?
      plan.retained_literal_definitions[id.value] : std::nullopt;
}
inline std::optional<analysis::OpId> RetainedLiteralCommitOwner(
    const EvaluationPlan& plan, analysis::OpId id) {
  const auto owner = RetainedLiteralOwner(plan, id);
  return owner && owner->value < plan.logical_objects.size() &&
      plan.logical_objects[owner->value] == id ? owner : std::nullopt;
}
inline bool RetainedLiteralAllocation(const EvaluationPlan& plan, analysis::OpId id) {
  return id.value < plan.logical_objects.size() && plan.logical_objects[id.value] &&
      RetainedLiteralOwner(plan, *plan.logical_objects[id.value]) == id;
}
// A selection phi saved by its first test (`($v = a || b)?.c`): the selection
// stays one expression and the other occurrences read its symbol.
inline bool SavedSelection(const EvaluationPlan& plan, analysis::ValueId value) {
  return std::binary_search(plan.saved_selections.begin(), plan.saved_selections.end(), value);
}
inline bool SelectionCopyBinding(const EvaluationPlan& plan, analysis::ValueId value) {
  if (value.value >= plan.logical_values.size() || !plan.logical_values[value.value]) return false;
  const auto branch = *plan.logical_values[value.value];
  if (plan.flow == EvaluationFlow::kNormal)
    return branch.value < plan.operations.size() && plan.operations[branch.value].copies_selection_arms;
  const auto found = std::lower_bound(plan.phase_selections.begin(), plan.phase_selections.end(), branch,
      [](const PhaseSelectionOperand& selection, analysis::OpId target) { return selection.branch < target; });
  return found != plan.phase_selections.end() && found->branch == branch && found->copy_arms;
}
// The register copy carrying a saved selection to its first test (phase
// transport). Its other reads are reads of the save.
inline std::optional<analysis::ValueId> SavedTransport(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::ValueId value) {
  if (plan.saved_selections.empty()) return {};
  const auto* result = std::get_if<analysis::OpResult>(&graph.values[value.value].origin);
  if (!result || result->op.value >= plan.phase_transports.size() || !plan.phase_transports[result->op.value]) return {};
  const auto& op = graph.ops[result->op.value];
  const auto* carried = std::get_if<analysis::ValueId>(&graph.uses[op.first_use.value].operand);
  if (!carried || !SavedSelection(plan, *carried)) return {};
  return *carried;
}

inline analysis::ValueId ResolveEvaluationValue(const EvaluationPlan& plan, analysis::ValueId value) {
  return plan.aliases.empty() ? value : plan.aliases[value.value];
}
inline std::optional<analysis::OpId> GuardedPeer(const EvaluationPlan& plan, analysis::OpId id) {
  if (id.value >= plan.guarded_peers.size() || !plan.guarded_peers[id.value]) return {};
  return plan.guarded_peers[id.value]->operation;
}
inline bool GuardedInput(const EvaluationPlan& plan, analysis::OpId id) {
  return id.value < plan.guarded_peers.size() && plan.guarded_peers[id.value] &&
      plan.guarded_peers[id.value]->role == GuardedReadRole::kRead;
}
struct ArraySourceInput {
  SourceContract contract = kSourceContract;
  ExpressionConstants constants;
  std::span<const std::u16string> names;
};
struct EvaluationClassInput {
  const ClassInitializerCalls* initializers = nullptr;
  std::shared_ptr<const ClassPrivateInstallations> private_installations;
};
inline std::span<const ClassPrivateInstallation> PrivateInstallations(const EvaluationPlan& plan) {
  return plan.private_installations ? std::span{plan.private_installations->sites}
                                    : std::span<const ClassPrivateInstallation>{};
}
inline bool TemplateOwned(const EvaluationPlan& p, analysis::OpId op) { return p.templates && p.templates->owners[op.value].has_value(); }
inline bool TemplateHidden(const EvaluationPlan& p, analysis::UseId use) { return p.templates && p.templates->hidden[use.value]; }
inline const TemplateConstruction* TemplateSite(const EvaluationPlan& p, analysis::OpId op) {
  if(!p.templates)return nullptr;
  auto i=std::lower_bound(p.templates->sites.begin(),p.templates->sites.end(),op,[](const auto& site,auto id){return site.operation<id;});
  return i!=p.templates->sites.end()&&i->operation==op?&*i:nullptr;
}
inline const ArrayInitializationPlan* ArrayInitializations(const EvaluationPlan& plan) {
  return plan.literals && plan.literals->arrays ? &*plan.literals->arrays : nullptr;
}
inline bool HasArraySelections(const EvaluationPlan& plan) {
  const auto* arrays = ArrayInitializations(plan);
  return arrays && !arrays->selection_inputs.empty();
}
inline std::optional<analysis::ValueId> SelectedArrayInput(const EvaluationPlan& plan, analysis::UseId use) {
  const auto* arrays = ArrayInitializations(plan);
  return arrays && use.value < arrays->selection_inputs.size() ? arrays->selection_inputs[use.value] : std::nullopt;
}
inline const ArrayInitialization* ArrayLiteralFor(const EvaluationPlan& plan, analysis::OpId id) {
  const auto* arrays = ArrayInitializations(plan); if (!arrays) return nullptr;
  const auto found = std::lower_bound(arrays->arrays.begin(), arrays->arrays.end(), id,
      [](const auto& array, auto target) { return array.allocation < target; });
  return found != arrays->arrays.end() && found->allocation == id ? &*found : nullptr;
}
inline bool IsArrayInitialization(const EvaluationPlan& plan, analysis::OpId id) {
  const auto* arrays = ArrayInitializations(plan);
  return arrays && id.value < arrays->owners.size() &&
      (arrays->owners[id.value] || (arrays->Mutation(id) && !arrays->nested[id.value]));
}
inline std::optional<analysis::UseId> NestedLiteralUse(const EvaluationPlan& plan, analysis::OpId id) {
  if (const auto* arrays = ArrayInitializations(plan); arrays && id.value < arrays->nested.size() && arrays->nested[id.value])
    return arrays->nested[id.value];
  return plan.literals && id.value < plan.literals->nested.size() ? plan.literals->nested[id.value] : std::nullopt;
}
inline bool IsArrayCursor(const EvaluationPlan& plan, analysis::OpId id, const analysis::ValueProgram& graph) {
  return IsArrayInitialization(plan, id) && !ArrayInitializations(plan)->Mutation(id) &&
      !analysis::IsValueOperation<analysis::ValueArraySpread>(graph.ops[id.value].operation) &&
      !analysis::IsValueOperation<analysis::ValueComputedOwnWrite>(graph.ops[id.value].operation) &&
      !analysis::IsValueOperation<analysis::ValueIndexedWrite>(graph.ops[id.value].operation);
}
// After fresh evaluation verification: Hole transport closed over copies and
// absent heritage has positions, but no JS value/binding. Phased comparisons,
// rethrows and phi storage retain their existing source-token representation.
inline bool IsAbsentHeritageTransport(const analysis::ValueProgram& graph,
                                      const EvaluationPlan& plan,
                                      const analysis::ValueOp& op) {
  return plan.holes &&
         (plan.flow == EvaluationFlow::kNormal ||
          (!plan.holes->phi_transport && plan.holes->comparisons.empty() &&
           plan.holes->rethrows.empty())) &&
         op.result && op.normal == analysis::LanguageEffect::kNone &&
         op.before_throw == analysis::LanguageEffect::kNone &&
         op.exceptional == analysis::ExceptionalCompletion::kImpossible &&
         graph.values[op.result->value].domain ==
             analysis::ValueKinds::Hole() &&
         (analysis::IsValueOperation<analysis::ValueHole>(op.operation) ||
          analysis::IsValueOperation<analysis::ValueCopy>(op.operation));
}
inline bool NeedsHoleToken(const EvaluationPlan& plan) {
  if (!plan.holes || plan.flow != EvaluationFlow::kPhased) return false;
  if (plan.holes->phi_transport) return true;
  // The implicit native close owns these sentinel tests/rethrows. A VM Hole
  // token is needed only by surviving source operations, never for that state.
  for (const auto& comparison : plan.holes->comparisons)
    if (!plan.for_of || plan.operations[comparison.operation.value].kind !=
                            EvaluationKind::kForOfEvent)
      return true;
  for (const auto& rethrow : plan.holes->rethrows)
    if (!plan.for_of || plan.operations[rethrow.operation.value].kind !=
                            EvaluationKind::kForOfEvent)
      return true;
  return false;
}
inline analysis::ValueOperand ResolveEvaluationOperand(
    const EvaluationPlan& plan, const analysis::ValueOperand& operand) {
  if (const auto* value = std::get_if<analysis::ValueId>(&operand))
    return ResolveEvaluationValue(plan, *value);
  return operand;
}

// ConditionalArgument reads a declared slot only when ordinal < actual count.
// A later AST must bind that count and the extra tail to this invocation; this
// scheduling mode never authorizes an eager call-argument array or rest rewrite.
// ClassHeritage preserves the class-creation protocol occurrence and evaluates
// language heritage in order; definite Hole means absent extends. Scheduling
// does not establish constructor/member bodies, captures or inheritance syntax.
// ConstructorGuard retains the VM check as an ordered event and snapshots its
// input. It does not authorize guard elision or reading uninitialized JS this.
// kPatternRecord: the private array-pattern record, read only by step/close.
enum class InputEvaluation : std::uint8_t { kEager, kConditionalArgument, kClassHeritage, kReceiverGuard, kInvocationConstructor, kPatternRecord, kMaterialized };
// Source lowering capability, independent of opcode layout and SSA ownership.
// Snapshot inputs can expand to repeated reads; suspension and invocation
// protocols need their own control/ABI owner before expression composition.
enum class SourceEvaluation : std::uint8_t { kDirect, kPure, kSnapshotInputs, kSuspending, kInvocation, kUnsupported };
// Normal control observes existing operands and chooses successors. It has no
// language effect of its own; purity and all-path execution still need proof.
enum class ControlEvaluation : std::uint8_t { kNone, kNormal };
// Native invocation storage, separate from a derived VM's undefined entry.
// Initialization itself remains an owned, potentially throwing super event.
enum class ReceiverValue : std::uint8_t { kNone, kCurrent, kInitialized };
enum class StoredValuePlacement : std::uint8_t { kDefault, kMaterializeStandalone, kMaterialize };
struct EvaluationShape {
  // Fixed prefix followed by argument occurrences. No array proportional to
  // range-call arity is allocated merely to describe their roles.
  std::span<const analysis::OperandRole> roles;
  bool expression;
  std::uint32_t arguments = 0;
  StoredValuePlacement stored_value = StoredValuePlacement::kDefault;
  InputEvaluation inputs = InputEvaluation::kEager;
  // The current invocation constructor is a protocol identity, never a JS
  // variable. Derived lowering must separately prove its actual origin.
  bool invocation_constructor = false;
  SourceEvaluation source = SourceEvaluation::kDirect;
  ControlEvaluation control = ControlEvaluation::kNone;
  ReceiverValue receiver = ReceiverValue::kNone;
  // Source [[Set]] expression yields the stored value only after successful write.
  std::optional<analysis::OperandRole> assignment_result;
  // Native super syntax reads its receiver implicitly, without evaluating an
  // explicit expression in the bytecode receiver operand's position.
  bool implicit_base = false;
  bool ordered_call_reads = false;
  [[nodiscard]] bool CanEmbedOperandEvaluation(analysis::OperandRole role) const {
    return !implicit_base || role != analysis::OperandRole::kBase;
  }
  [[nodiscard]] bool NeedsArgumentFrame() const {
    return inputs == InputEvaluation::kConditionalArgument || inputs == InputEvaluation::kInvocationConstructor;
  }
  [[nodiscard]] bool NeedsSnapshot(analysis::OperandRole role, bool assignment_result_used = false) const {
    // Native super dispatch has no syntax slot for the invocation constructor.
    if (invocation_constructor && role == analysis::OperandRole::kConstructor) return true;
    return inputs == InputEvaluation::kConditionalArgument || inputs == InputEvaluation::kReceiverGuard ||
        inputs == InputEvaluation::kMaterialized ||
        (role == analysis::OperandRole::kStoredValue &&
         (stored_value == StoredValuePlacement::kMaterialize ||
          (stored_value == StoredValuePlacement::kMaterializeStandalone && !assignment_result_used)));
  }
  [[nodiscard]] bool NeedsSnapshot(const EvaluationPlan& plan, analysis::OpId owner,
                                   analysis::OperandRole role) const {
    return NeedsSnapshot(role, owner.value < plan.assignment_consumers.size() &&
        plan.assignment_consumers[owner.value].has_value());
  }
  [[nodiscard]] std::uint64_t Count() const { return roles.size() + static_cast<std::uint64_t>(arguments); }
  [[nodiscard]] std::optional<analysis::OperandRole> Role(std::uint32_t index) const {
    if (index < roles.size()) return roles[index];
    if (index < Count()) return analysis::OperandRole::kArgument;
    return {};
  }
};
// Common consumer view of independently verified member ownership.
[[nodiscard]] inline std::span<const std::optional<analysis::OpId>>
EvaluationMemberOwners(const EvaluationPlan& plan) {
  return plan.object_definitions.empty() ? std::span<const std::optional<analysis::OpId>>(plan.class_projection.owners)
      : std::span<const std::optional<analysis::OpId>>(plan.member_owners);
}
// Member installations carry the allocation proved by the member projection.
[[nodiscard]] inline std::optional<analysis::OpId> ObjectInstallationOwner(
    const analysis::ValueProgram& graph, std::span<const std::optional<analysis::OpId>> owners,
    std::size_t operation) {
  const auto owner = owners.empty() ? std::nullopt : owners[operation];
  return owner && analysis::IsValueOperation<analysis::ValueObjectAllocation>(graph.ops[owner->value].operation)
      ? owner : std::nullopt;
}
// Scalar JS order or staged invocation inputs (callee, raw receiver, args).
// Call syntax must separately prove reference binding and avoid direct eval;
// this forest alone does not authorize a member call or extra receiver read.
[[nodiscard]] std::optional<EvaluationShape> DescribeMemberEvaluation(const analysis::ValueProgram& graph,
    const analysis::ValueOp& op, SourceContract contract);
[[nodiscard]] std::optional<EvaluationShape> DescribeEvaluation(
    const analysis::ValueOperation& operation);
[[nodiscard]] bool OrderedEvaluation(const analysis::ValueOp& operation);
// A language expression with no dependencies, effects, implicit context or
// abrupt completion. Fresh availability/ownership still governs each use.
[[nodiscard]] bool IsClosedPureValue(const analysis::ValueProgram&, analysis::OpId);
// Constant-time semantic checks. Conditional slot uses remain protocol reads:
// their producers execute at the original point, never inside a count predicate.
[[nodiscard]] std::optional<EvaluationFailure> CheckArgumentSnapshot(
    const analysis::ValueProgram& graph, const analysis::ValueOp& operation);
[[nodiscard]] std::optional<EvaluationFailure> CheckEvaluationUse(
    const analysis::ValueProgram& graph, const analysis::OperandUse& use,
    const EvaluationShape& shape, std::uint32_t ordinal);
[[nodiscard]] bool BooleanEvaluation(const analysis::ValueProgram& graph,
                                     const analysis::ValueOperand& operand);
// Identity conversion requires an existing domain proof, never a source name
// or apparent loop-counter shape. Arbitrary Language includes BigInt/coercion.
[[nodiscard]] bool LegacyNegationEvaluation(const analysis::ValueProgram& graph,
                                          const analysis::ValueOperand& operand,
    analysis::ArithmeticSemantics arithmetic = analysis::ArithmeticSemantics::kPinnedRuntime);
[[nodiscard]] bool NumberEvaluation(const analysis::ValueProgram& graph, const analysis::ValueOperand& operand);
[[nodiscard]] bool NonNaNNumberEvaluation(const analysis::ValueProgram& graph,
                                        const analysis::ValueOperand& operand);
// An unproved ToNumeric input uses exclusive scratch for one conversion.
[[nodiscard]] bool NeedsNumericScratch(const analysis::ValueProgram&, const analysis::ValueOp&);
// A proved conversion/update relation. Placement and observations of its two
// results remain separate obligations; no block/PC adjacency is inferred.
inline std::optional<analysis::OpId> PostfixSource(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId inc) {
  if (inc.value >= graph.ops.size() || inc.value >= plan.numeric_updates.size()) return {};
  return plan.numeric_updates[inc.value];
}
// The postfix update whose old value this ToNumeric produces, if any.
inline std::optional<analysis::OpId> PostfixUpdateOf(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId conversion) {
  if (conversion.value >= plan.numeric_successors.size()) return {};
  const auto update = plan.numeric_successors[conversion.value];
  if (update && update->value < plan.operations.size() &&
      plan.operations[update->value].kind == EvaluationKind::kPostfixUpdate &&
      PostfixSource(graph, plan, *update) == conversion) return update;
  return {};
}
// `o.m(x++)` on a captured binding: LexicalLoad(c) -> ToNumeric -> inc/dec ->
// LexicalStore(c). Phased movement separately proves the successful event
// corridor, each exception snapshot, and the use of the converted old value.
struct CellPostfix { analysis::OpId load, conversion, update, store; };
inline std::optional<CellPostfix> CellPostfixAt(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId conversion,
    std::optional<analysis::UseId> write = {}) {
  using namespace analysis;
  const auto& op = graph.ops[conversion.value];
  const auto* unary = std::get_if<ValueUnary>(&op.operation);
  if (!plan.cells || op.life != ValueLife::kLive || !unary || unary->op != UnaryOperator::kToNumeric ||
      !op.result || op.use_count != 1) return {};
  const auto producer = [&](const ValueOperand& operand) -> std::optional<OpId> {
    const auto resolved = ResolveEvaluationOperand(plan, operand);
    const auto* value = std::get_if<ValueId>(&resolved);
    const auto* result = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    return result ? std::optional{result->op} : std::nullopt;
  };
  const auto transport = [&](OpId id) {
    const auto kind = plan.operations[id.value].kind;
    // The common cell-initialization proof owns an initialized TDZ check.
    // It observes neither the postfix result nor a mutable effect boundary.
    return kind == EvaluationKind::kAlias || kind == EvaluationKind::kElidedPure ||
        kind == EvaluationKind::kCellGuard;
  };
  // The single reader that remains after source evaluation projection.
  const auto only = [&](OpId id) -> std::optional<OpId> {
    std::optional<OpId> found;
    for (auto at = graph.values[graph.ops[id.value].result->value].first_use; at; at = graph.uses[at->value].next) {
      const auto& use = graph.uses[at->value];
      if (use.life != ValueLife::kLive) continue;
      const auto* owner = std::get_if<OpId>(&use.owner);
      if (owner && transport(*owner)) continue;
      if (!owner || found) return {};
      found = *owner;
    }
    return found;
  };
  const auto load = producer(graph.uses[op.first_use.value].operand);
  if (!load || !analysis::IsValueOperation<ValueLexicalLoad>(graph.ops[load->value].operation) ||
      !graph.ops[load->value].result || (plan.flow == EvaluationFlow::kNormal && only(*load) != conversion)) return {};
  std::optional<OpId> update;
  std::optional<OpId> store;
  if (plan.flow == EvaluationFlow::kPhased) {
    if (conversion.value >= plan.numeric_successors.size()) return {};
    update = plan.numeric_successors[conversion.value];
    if (!update || update->value >= graph.ops.size() || PostfixSource(graph, plan, *update) != conversion)
      return {};
    // Carry the existing canonical write occurrence through the native
    // update placement. The raw def-use list can end at register aliases.
    if (!write) write = plan.operations[update->value].consumer;
    if (!write || write->value >= graph.uses.size()) return {};
    const auto& use = graph.uses[write->value];
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (!owner || owner->value >= graph.ops.size() || use.life != ValueLife::kLive ||
        use.role != OperandRole::kStoredValue || graph.ops[owner->value].first_use != *write) return {};
    store = *owner;
  } else {
    for (auto at = graph.values[op.result->value].first_use; at; at = graph.uses[at->value].next) {
      const auto& use = graph.uses[at->value];
      const auto* owner = std::get_if<OpId>(&use.owner);
      if (use.life != ValueLife::kLive || !owner) continue;
      const auto* step = std::get_if<ValueUnary>(&graph.ops[owner->value].operation);
      if (step && (step->op == UnaryOperator::kIncrement || step->op == UnaryOperator::kDecrement) &&
          graph.ops[owner->value].use_count == 1 && graph.ops[owner->value].result) update = *owner;
    }
    if (update) store = only(*update);
  }
  if (!store || !analysis::IsValueOperation<ValueLexicalStore>(graph.ops[store->value].operation) ||
      producer(graph.uses[graph.ops[store->value].first_use.value].operand) != update) return {};
  const auto& cells = *plan.cells;
  const auto cell = cells.cells.operations[load->value];
  if (!cell || cells.cells.operations[store->value] != cell ||
      (cell->value < cells.deferred.size() && cells.deferred[cell->value] == *store)) return {};
  if (plan.flow == EvaluationFlow::kPhased) return CellPostfix{*load, conversion, *update, *store};
  const auto& block = graph.ops[load->value].block;
  if (graph.ops[store->value].block != block || graph.ops[conversion.value].block != block ||
      graph.ops[update->value].block != block) return {};
  const auto first = graph.blocks[block.value].first_op.value;
  for (auto i = first + graph.ops[load->value].order + 1; i < first + graph.ops[store->value].order; ++i) {
    if (i != conversion.value && i != update->value && graph.ops[i].life == ValueLife::kLive &&
        !transport({i})) return {};
  }
  if (!(graph.ops[load->value].order < op.order && op.order < graph.ops[update->value].order &&
        graph.ops[update->value].order < graph.ops[store->value].order)) return {};
  return CellPostfix{*load, conversion, *update, *store};
}
// The normal array replay owns the converted old value at its exact
// consumer. Only a proved native postfix absorbs the late lexical read
// instead of giving it a second, independently nested source expression.
inline std::optional<CellPostfix> ArrayCellPostfix(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId id) {
  const auto* arrays = ArrayInitializations(plan);
  if (plan.flow != EvaluationFlow::kNormal || !arrays || !arrays->nested[id.value]) return {};
  const auto cell = CellPostfixAt(graph, plan, id);
  if (!cell || arrays->nested[cell->load.value]) return {};
  return cell;
}
// A conversion whose load, update and store were absorbed into native `x++`.
inline std::optional<CellPostfix> AbsorbedCellPostfix(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId conversion) {
  if (plan.flow == EvaluationFlow::kPhased) {
    if (conversion.value >= plan.numeric_successors.size()) return {};
    const auto update = plan.numeric_successors[conversion.value];
    if (!update || update->value >= plan.operations.size() ||
        plan.operations[update->value].kind != EvaluationKind::kCellUpdate) return {};
  }
  const auto found = CellPostfixAt(graph, plan, conversion);
  if (!found || plan.operations[found->update.value].kind != EvaluationKind::kCellUpdate) return {};
  if (plan.flow == EvaluationFlow::kPhased &&
      (plan.operations[found->load.value].kind != EvaluationKind::kCellUpdate ||
       plan.operations[found->store.value].kind != EvaluationKind::kCellUpdate)) return {};
  return found;
}
// The native update that absorbed this load, update or store, re-derived.
inline std::optional<CellPostfix> CellPostfixOwning(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId part) {
  using namespace analysis;
  const auto& op = graph.ops[part.value];
  const auto producer = [&](UseId use) -> std::optional<OpId> {
    const auto resolved = ResolveEvaluationOperand(plan, graph.uses[use.value].operand);
    const auto* value = std::get_if<ValueId>(&resolved);
    const auto* result = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
    return result ? std::optional{result->op} : std::nullopt;
  };
  std::optional<OpId> conversion;
  if (analysis::IsValueOperation<ValueLexicalLoad>(op.operation) && op.result) {
    for (auto at = graph.values[op.result->value].first_use; at && !conversion; at = graph.uses[at->value].next) {
      const auto* owner = std::get_if<OpId>(&graph.uses[at->value].owner);
      if (graph.uses[at->value].life == ValueLife::kLive && owner &&
          plan.operations[owner->value].kind != EvaluationKind::kAlias &&
          plan.operations[owner->value].kind != EvaluationKind::kCellGuard) conversion = *owner;
    }
  } else if (analysis::IsValueOperation<ValueUnary>(op.operation) && op.use_count == 1) {
    conversion = producer(op.first_use);
  } else if (analysis::IsValueOperation<ValueLexicalStore>(op.operation) && op.use_count >= 1) {
    if (const auto update = producer(op.first_use); update && graph.ops[update->value].use_count == 1)
      conversion = producer(graph.ops[update->value].first_use);
  }
  if (!conversion) return {};
  const auto found = AbsorbedCellPostfix(graph, plan, *conversion);
  if (!found || (found->load != part && found->update != part && found->store != part)) return {};
  return found;
}
// Numeric conversions and updates that print through compiler scratch,
// including a number-identity ToNumeric whose postfix update reads it.
inline bool NumericScratch(const analysis::ValueProgram& graph, const EvaluationPlan& plan, analysis::OpId id) {
  const auto& op = graph.ops[id.value];
  const auto kind = plan.operations[id.value].kind;
  const auto* unary = std::get_if<analysis::ValueUnary>(&op.operation);
  // These operations have no independent source update. In particular, the
  // array proof already owns a cursor update as part of the array expression.
  if (!unary || op.life != analysis::ValueLife::kLive || kind == EvaluationKind::kElidedPure ||
      kind == EvaluationKind::kArrayCursor || kind == EvaluationKind::kPostfixUpdate ||
      kind == EvaluationKind::kCellUpdate || MemberUpdateIntrinsic(plan, id) || AbsorbedCellPostfix(graph, plan, id))
    return false;
  return NeedsNumericScratch(graph, op) ||
      (unary->op == analysis::UnaryOperator::kToNumeric && PostfixUpdateOf(graph, plan, id).has_value());
}
[[nodiscard]] bool PredicateSnapshot(const analysis::ValueProgram& graph,
    const analysis::ValueOp& consumer, const analysis::ValueOperand& operand);
// Requires verified normal IR. Produces a single-parent expression forest;
// a failed fusion keeps a snapshot, never duplicates or drops an effect.
// kConditional incoming cells retain external-binding obligations. It does not
// authorize standalone source publication. Supplying all FunctionBindings adds
// an explicit Language child-write premise; every child must discharge it.
// A non-Unknown closure_writes premise requires complete family write validation,
// including primitive buffered objects without actual child functions.
// Family demands retain forwarded storage even without local lexical accesses;
// they must come from these actual child occurrences, not arbitrary slots.
[[nodiscard]] std::variant<EvaluationPlan, EvaluationFailure>
BuildEvaluationPlan(
    const analysis::ValueProgram& graph,
    IncomingCells incoming = IncomingCells::kReject,
    std::span<const FunctionBinding> functions = {},
    std::span<const ModuleEvaluation> modules = {},
    std::span<const CellDemand> demands = {},
    std::span<const ClassInitializerCall> initializers = {},
    analysis::ClosureWrites closure_writes = analysis::ClosureWrites::kUnknown,
    std::span<const ClassDefinitionSite> definitions = {},
    std::span<const analysis::OpId> receiver_guards = {},
    std::span<const IncomingCell> entry_demands = {},
    const ClassSelfOrder* self_order = nullptr,
    std::span<const ClassPrototypeRead> prototype_reads = {},
    ArraySourceInput arrays = {},
    const DerivedNativeProtocol* derived = nullptr,
    std::span<const DeferredCellInitialization> declarations = {},
    std::span<const MemberDefinitionSite> object_definitions = {},
    std::span<const CellStorage> binding_demands = {},
    EvaluationPlan::CellCoverage cell_coverage = EvaluationPlan::CellCoverage::kAccesses,
    ReceiverUses receiver_uses = ReceiverUses::kMemberReference,
    const EvaluationClassInput& class_input = {},
    std::span<const analysis::OpId> lexical_receiver_checks = {});
// Iteratively expands the proposed forest in the declared input order, checking
// exact ordered occurrences and availability. Cross-phase expressions require
// contiguous effect intervals and equal catch snapshots at their final roots.
[[nodiscard]] std::variant<std::uint64_t, EvaluationFailure> VerifyEvaluationPlan(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan);
// Same expression planner with phase availability and staged exceptional phi
// writes. Cross-phase fusion requires its independent corridor certificate.
// Normal entry points still refuse these plans; phased consumers verify catch
// scope and exceptional placement separately.
// Explicit closure_writes retains the same complete-family write obligation as
// normal evaluation, including buffered allocations with no child functions.
// The caller can supply verified original regions to keep ordered phi
// producers before a lexical boundary when the copy is emitted on its edge.
[[nodiscard]] std::variant<EvaluationPlan, EvaluationFailure> BuildPhasedEvaluationPlan(
    const analysis::ValueProgram& graph,
    IncomingCells incoming = IncomingCells::kReject,
    std::span<const FunctionBinding> functions = {},
    std::span<const ModuleEvaluation> modules = {}, std::span<const CellDemand> demands = {},
    std::span<const ClassInitializerCall> initializers = {},
    analysis::ClosureWrites closure_writes = analysis::ClosureWrites::kUnknown, ArraySourceInput arrays = {},
    std::span<const analysis::GuardedRead> guarded = {}, const ForOfEvaluationInput* for_of = nullptr,
    const ClassSelfOrder* self_order = nullptr, std::span<const ClassDefinitionSite> definitions = {},
    std::span<const DeferredCellInitialization> declarations = {},
    std::span<const MemberDefinitionSite> object_definitions = {},
    std::span<const analysis::OpId> receiver_guards = {},
    PhaseSelectionDomain selection_placement = PhaseSelectionPlacement::kExpression,
    EvaluationPlan::CellCoverage cell_coverage = EvaluationPlan::CellCoverage::kAccesses,
    ReceiverUses receiver_uses = ReceiverUses::kMemberReference,
    const analysis::ExceptionRegions* exception_regions = nullptr,
    const std::shared_ptr<const analysis::ValueEnvironments>& sendable_environments = {},
    ClassStorageSource class_storage = ClassStorageSource::kExplicit,
    const DerivedNativeProtocol* derived = nullptr,
    std::span<const analysis::OpId> lexical_receiver_checks = {},
    std::span<const IncomingCell> entry_demands = {},
    EvaluationClassInput class_input = {});
[[nodiscard]] std::variant<std::uint64_t, EvaluationFailure> VerifyPhasedEvaluationPlan(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan, const ForOfEvaluationInput* for_of = nullptr,
    const analysis::ExceptionRegions* exception_regions = nullptr);
}  // namespace abcd::source
#endif
