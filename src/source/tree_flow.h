// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_TREE_FLOW_H_
#define ABCD_SOURCE_TREE_FLOW_H_

#include "carried_lifetimes.h"
#include "control_plan.h"
#include "evaluation_plan.h"
#include "original_flow.h"
#include "exception_result_stages.h"
#include "for_in_emission.h"
#include "for_of_emission.h"

namespace abcd::source {
struct CompletionPlan;
struct ExceptionTreeInput;
struct SelectionRegion;
class TreeBuilder;
class TreeCheckBudget;
// Facts proved from the immutable plan before assembling syntax. Only the
// synchronous builder can issue this handoff; the checker still proves the
// actual AST independently. Storage charges transfer with the views.
class TreeAssemblyFacts {
 public:
  [[nodiscard]] bool Matches(const analysis::ValueProgram&, const ControlPlan&,
      const EvaluationPlan&, const ExceptionTreeInput*) const;
  [[nodiscard]] std::span<const SelectionRegion> Selections() const;
  [[nodiscard]] const CompletionPlan* Completions() const { return completions_; }
  [[nodiscard]] ForOfEmissionView* TakeIteration();
  [[nodiscard]] ForInEmissionView* TakeEnumeration();
  TreeAssemblyFacts(const TreeAssemblyFacts&) = delete;
 private:
  friend class TreeBuilder;
  TreeAssemblyFacts(const analysis::ValueProgram&, const ControlPlan&,
      const EvaluationPlan&, const ExceptionTreeInput*, std::span<const SelectionRegion>,
      ForOfEmissionView*, ForInEmissionView*, const CompletionPlan*);
  const analysis::ValueProgram& graph_;
  const ControlPlan& control_;
  const EvaluationPlan& evaluation_;
  const ExceptionTreeInput* exceptions_;
  const ForOfEvaluationPlan* iterator_plan_;
  analysis::IrRevision value_revision_;
  analysis::CfgRevision cfg_revision_;
  std::span<const SelectionRegion> selections_;
  ForOfEmissionView* iteration_;
  ForInEmissionView* enumeration_;
  const CompletionPlan* completions_;
};
// Reuse is confined to one synchronous construction: the builder has checked
// this exact control input and has not modified it. Independent callers must
// retain kFresh; this does not skip checking the tree or evaluation plan.
enum class TreeControlCheck : std::uint8_t { kFresh, kReuseInBuild };
enum class TreeFlowError : std::uint8_t {
  kRevision, kStructure, kControl, kEvaluation, kPlacement, kSnapshot,
  kSequence, kResourceLimit, kWorkLimit
};
struct TreeEdgeCopies {
  analysis::IncomingKey incoming;
  // Normal bundles follow ParallelSchedule. Exceptional bundles follow the
  // remaining PhiBundle copy order and target private staging slots instead;
  // proven normal saves are separately indexed by result_assignments.
  std::vector<ExprId> expressions;
  std::vector<std::optional<SymbolId>> temporaries;
  // A native logical/conditional expression selects this value without a copy statement.
  std::optional<ExprId> selected;
  std::optional<std::uint32_t> stage_group;
  bool embedded_stage = false; // Independently consumed local snapshot prefix.
  bool stage_after_operands = false;
};
struct TreeSelectionTruth {
  // Owns the retained input's source origin, independently of the raw test
  // that consumes it. A folded decision cannot borrow a later branch origin.
  analysis::OpId input_owner;
  analysis::ValueId value;
  ExprId input;
  analysis::UseId occurrence;
  std::optional<PureTruthTest> test;
};
using TreeForInEvents = OriginalEnumeration;
enum class EnumerationControl : std::uint8_t { kLoop, kExhausted };
struct ForOfTreeFlow {
  ForOfEmissionView view;
  std::vector<std::optional<ExprId>> step_assignments;
  std::vector<StmtId> statements;
  std::vector<std::optional<StmtId>> closes;
  struct RetainedCloseSite {
    ControlId close;
    BlockBoundary boundary;
  };
  // Original source position of an action whose successful close edge still
  // reaches the expanded cleanup. No physical close is synthesized here.
  std::vector<RetainedCloseSite> retained_close_sites;
  std::vector<OriginalRetainedCloseReturn> retained_returns;
  std::vector<OriginalEnclosingTransfer> enclosing_transfers;
  std::vector<std::optional<EnumerationControl>> controls;
  // The enclosing block bypassed by abrupt breaks when exhaustion owns copies.
  std::vector<std::optional<StmtId>> exhaustion_scopes;
  std::vector<StmtId> break_scopes;
  std::vector<std::optional<StmtId>> exit_skips;
};
struct TreePostfixValue {
  analysis::OpId source, update;
  ExprId expression, save, read;
  SymbolId binding;
};
struct TreeFlow {
  std::vector<OriginalConcurrentNotification> notifications;
  // Independent typed protocol correspondence. Advance Commit and success-only
  // key assignment remain distinct; neither is an ordinary shared expression.
  std::vector<TreeForInEvents> enumerations;
  std::vector<std::optional<std::uint32_t>> forwarded_operations, forwarded_blocks;
  analysis::IrRevision value_revision;
  analysis::CfgRevision cfg_revision;
  bool requires_ark_generator = false;
  // Indexed by OpId. Branches/returns map to their condition/returned value;
  // jumps and removed operations have no expression. Snapshot symbols come
  // from actual assignment targets, never from regenerated binding decisions.
  std::vector<std::optional<ExprId>> expressions;
  // Original ToBoolean/branch operations composed into one native logical node.
  // Absent until a verified logical placement needs the index.
  std::vector<std::optional<TreeLogical>> logical_operations;
  // Independently proved pure truth equations consumed by a retained-value
  // logical selection; input retains its original saving assignment, if any,
  // after ordered prefixes. Conditional-only plans can leave this index empty.
  std::vector<std::optional<TreeSelectionTruth>> selection_truths;
  std::vector<std::uint8_t> conditional_operations;
  // A decision-selection root also produces a complete conditional value.
  // Keep its independently reconstructed scalar predicate separate, so the
  // original branch is checked without confusing it with the selected value.
  std::vector<std::optional<ExprId>> branch_predicates;
  // Derived from actual statement arms; expression verification checks the
  // corresponding original or complemented predicate without repeating reads.
  std::vector<BranchPolarity> branch_polarity;
  std::vector<std::optional<analysis::OpId>> edge_controls;
  std::vector<std::optional<StmtId>> statements;
  // Published on the first actual own-property definition, indexed by OpId.
  std::vector<std::optional<PropertyId>> initializers;
  [[nodiscard]] std::optional<PropertyId> Initializer(analysis::OpId operation) const {
    return operation.value < initializers.size() ? initializers[operation.value] : std::nullopt;
  }
  void SetInitializer(analysis::OpId, PropertyId, TreeCheckBudget&);
  // Actual original buffer prefix length per allocation. Constants verify the
  // count/keys; definitions may overwrite prefix positions in RHS order.
  std::vector<std::uint32_t> buffered_properties;
  std::vector<std::uint8_t> defined_properties; // PropertyId indexed, unique own write.
  std::vector<std::optional<SymbolId>> snapshots;
  // Written by the proof owning the actual snapshot/edge/catch assignment.
  // Recovery must not reconstruct raw definition identity from AST shape.
  OriginalDefinitions<ExprId> definitions;
  // OpId indexed, reconstructed from actual native roots. These values reuse
  // immutable invocation storage, not a source symbol or a derived VM entry.
  std::vector<ReceiverValue> receivers;
  // Indexed by CellId; recovered from actual allocation-site declarations.
  // These mutable storage identities are not SSA read snapshots.
  std::vector<std::optional<SymbolId>> cells;
  std::vector<OriginalCellBinding> cell_bindings; // Same verified CellId order.
  // These declarations have checked allocation and loop syntax. The operand
  // and recovery verifiers still need to close every carrier access/transfer.
  std::vector<OriginalCarriedSlot> carried_declarations;
  std::vector<OriginalCarriedSeed> carried_seeds;
  std::vector<std::optional<CarriedAccess>> carried_accesses;
  std::vector<CellId> guarded_local_slots;
  // Actual assignment targets, not regenerated BindingPlan identities.
  std::vector<std::optional<SymbolId>> phis;
  // Indexed by the freshly checked PhiCopies bundle ordinal.
  std::vector<TreeEdgeCopies> copies;
  // Phased mode only: recovered from actual catch clauses and assignment
  // targets, never copied from the builder's BindingPlan.
  std::vector<std::optional<SymbolId>> catch_parameters; // ValueId indexed.
  std::vector<std::optional<SymbolId>> catch_slots; // CatchSlotId indexed.
  std::vector<std::optional<ExprId>> staged_values; // Checked prefix/normal-save value identity, ExprId indexed.
  std::vector<std::uint8_t> field_snapshot_uses; // Authorized writes and reads of private field RHS snapshots.
  std::optional<ExceptionResultStageIndex> result_stages;
  std::vector<ExprId> result_assignments; // Freshly recovered, physical normal-write order.
  std::vector<TreePostfixValue> postfix_values;
  std::vector<std::optional<ExprId>> close_assignments; // Checked ForOfCloseStages ordinal.
  std::vector<ExprId> shared_stages; // ExceptionCopyEmission assignment order.
  ForwardedStages forwarded_stages;
  std::vector<ForInCopyPlacement> enumeration_copy_placements;
  std::vector<std::optional<ExprId>> forwarded_stage_assignments;
  LoopStepStages enumeration_steps;
  std::vector<std::optional<ExprId>> enumeration_step_assignments;
  std::vector<std::vector<ExprId>> catch_commits; // ExceptionCopies commit order.
  std::vector<OriginalExceptionRegion> exception_regions;
  std::vector<analysis::InactiveExceptionRegion> inactive_regions;
  std::vector<std::optional<StmtId>> tries; // Original TryId indexed.
  // Origins of independently checked synthetic loop/transfer statements.
  // Indexed by the synthetic ControlNode suffix, not inferred from text.
  std::vector<TreeOriginId> controls;
  std::vector<std::optional<ControlForward>> forwarded_controls;
  // Checked provenance-only controls, including iterator-owned transfers.
  std::vector<std::uint8_t> inactive_controls;
  std::vector<std::uint8_t> switch_controls; // Freshly proved ports with no source statement.
  std::vector<std::optional<EnumerationControl>> enumeration_controls;
  ControlId first_control;
  std::vector<StmtId> control_statements; // Same synthetic suffix as controls.
  // Private boolean routing expressions checked by the completion projection.
  std::vector<ExprId> completion_expressions;
  std::vector<OriginalYieldThrowRelay> yield_throw_relays;
  std::optional<ExprId> hole_initializer;
  std::optional<ForOfTreeFlow> for_of;
  std::shared_ptr<const OriginalFlow> original;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  // The admission peak includes checked tree input and verifier scratch.
  // Only the tree input and surviving proof need to remain charged on return.
  std::size_t released_bytes = 0;
  [[nodiscard]] std::size_t RetainedBytes() const { return allocated_bytes - released_bytes; }
};
// Requires admitted/verified input IR. Checks actual tree sequences and arm
// ownership against normal ControlPlan and EvaluationPlan. Does not yet prove
// expression operands/operators, input constants, or original-PC fidelity.
// Counts tree storage and all owned verification output/scratch in budget;
// caller separately admits input graph/control/evaluation storage.
[[nodiscard]] std::variant<TreeFlow, TreeFlowError> VerifyTreeFlow(
    const analysis::ValueProgram& graph, const ControlPlan& control,
    const EvaluationPlan& evaluation, const FunctionTree& tree,
    analysis::SemanticBudget budget = {}, TreeLocation* failure_location = nullptr, TreeCensusFailure* census = nullptr,
    const CarriedExpressionCells* incoming = nullptr, TreeControlCheck control_check = TreeControlCheck::kFresh,
    TreeAssemblyFacts* assembly = nullptr);
// Checks the actual tree against freshly verified original exceptional control
// and staged copies. Same expression/ABI limitations as normal flow above.
// Exceptional indexing/traversal adds O(B + E + O + V + R + C) work/storage
// for blocks, edges, operations, values, regions and copy occurrences beyond
// the shared flow checks and prerequisites. Does not replay AST construction.
[[nodiscard]] std::variant<TreeFlow, TreeFlowError> VerifyExceptionTreeFlow(
    const analysis::ValueProgram& graph, const ExceptionTreeInput& exceptions,
    const EvaluationPlan& evaluation, const FunctionTree& tree,
    analysis::SemanticBudget budget = {},
    TreeControlCheck control_check = TreeControlCheck::kFresh, TreeLocation* failure_location = nullptr, TreeCensusFailure* census = nullptr,
    const CarriedExpressionCells* incoming = nullptr, TreeAssemblyFacts* assembly = nullptr);
}  // namespace abcd::source
#endif
