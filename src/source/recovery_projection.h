// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_RECOVERY_PROJECTION_H_
#define ABCD_SOURCE_RECOVERY_PROJECTION_H_
#include "../analysis/method_analysis_context.h"
#include "binding_plan_view.h"
#include "expression_children.h"
#include "flow_constants.h"
#include "flow_dominance.h"
#include "binding_paths.h"
#include <memory_resource>
#include <utility>
namespace abcd::source {
struct RecoveryValueIdentities {
  std::vector<std::optional<SymbolId>> bindings;
  std::vector<std::optional<PrimitiveId>> literals;
};
// Moving a declaration without changing expression operands, replacements
// or binding maps preserves these four tables. No execution facts live here.
struct RecoveryExpressionStructure : RecoveryValueIdentities {
  std::vector<ExprId> roots;
  std::vector<LexicalDependency> lexical;
};
struct RecoveryExpressionFacts : RecoveryExpressionStructure {
  std::vector<std::uint8_t> normal_stores;
  std::vector<ExpressionEvaluation> evaluations;
};
// Standalone queries have no graph to own the normal domains.
struct RecoveryExpressions : RecoveryExpressionFacts {
  std::vector<analysis::ValueKinds> kinds;
};
struct RecoveryExpressionInput;
// Borrow the planner's immutable postorder and index its occurrence ranks.
// A revision can remove dependencies or replace them with earlier inputs
// without rebuilding the expression schedule.
class CanonicalRecoveryOrder {
 public:
  [[nodiscard]] static std::optional<CanonicalRecoveryOrder> Verify(
      const FunctionTree&, std::span<const ExprId>);
  [[nodiscard]] std::optional<std::span<const ExprId>> For(
      const FunctionTree&, const RecoveryExpressionInput&) const;
  [[nodiscard]] std::vector<ExprId> Update(
      const FunctionTree&, const RecoveryExpressionInput&) const;
  [[nodiscard]] bool MatchesTree(const FunctionTree&) const;
  [[nodiscard]] std::optional<std::uint32_t> Rank(ExprId id) const {
    if (id.value >= ranks_.size() || ranks_[id.value] == kAbsent) return {};
    return ranks_[id.value];
  }
  [[nodiscard]] std::optional<std::span<const ExprId>> Children(ExprId id) const {
    const auto rank = Rank(id);
    if (!rank) return {};
    return std::span<const ExprId>(children_).subspan(child_offsets_[*rank], child_offsets_[*rank+1]-child_offsets_[*rank]);
  }
  [[nodiscard]] std::size_t RetainedBytes() const {
    return (ranks_.capacity()+child_offsets_.capacity()) * sizeof(ranks_[0]) + children_.capacity() * sizeof(ExprId);
  }
 private:
  friend class ProjectionEquations;
  [[nodiscard]] bool Matches(const FunctionTree&, const RecoveryExpressionInput&) const;
  [[nodiscard]] bool AllowsReplacement(ExprId target, ExprId source) const {
    const auto rank = ranks_[target.value];
    return rank == kAbsent || (source.value < ranks_.size() && ranks_[source.value] < rank);
  }
  static constexpr auto kAbsent = std::numeric_limits<std::uint32_t>::max();
  CanonicalRecoveryOrder(const FunctionTree& tree, std::span<const ExprId> order,
      std::vector<std::uint32_t> ranks, std::vector<std::uint32_t> child_offsets, std::vector<ExprId> children)
      : tree_(&tree), order_(order), ranks_(std::move(ranks)), child_offsets_(std::move(child_offsets)),
        children_(std::move(children)), value_(tree.value_revision), cfg_(tree.cfg_revision) {}
  const FunctionTree* tree_;
  std::span<const ExprId> order_;
  std::vector<std::uint32_t> ranks_;
  std::vector<std::uint32_t> child_offsets_;
  std::vector<ExprId> children_;
  analysis::IrRevision value_;
  analysis::CfgRevision cfg_;
};
// Checked syntax children are independent of replacements and value proofs.
// An analysis still selects the projected child/root before using this view.
template <class Visit>
void VisitRecoveryChildren(const FunctionTree& tree, const CanonicalRecoveryOrder* order, ExprId id, Visit visit) {
  if (order) if (const auto children = order->Children(id)) {
    for (const auto child : *children) visit(child);
    return;
  }
  VisitExpressionChildren(tree, tree.expressions[id.value].expression, visit);
}
// Borrow one complete, unchanged proposal during synchronous analysis. The
// binding/declaration/value plan is read-only; owned candidate overlays replace
// its spans before any query. Canonical equations belong to preparation.
// No trial accepts another projection's occurrence-initialization proofs.
struct RecoveryExpressionInput {
  BindingPlanView bindings;
  std::span<const FlowValueEquation> equations;
  std::span<const ExprId> postorder;
  const OriginalFlow* original=nullptr;
  // Exact-projection normal domains from the shared success-definition solver.
  // Internal expression-analysis input only. PrepareRecoveryProjection rejects
  // a supplied span, computes its own facts, and never borrows a prior plan.
  std::span<const analysis::ValueKinds> normal_kinds;
  const CanonicalRecoveryOrder* canonical_order = nullptr;
  analysis::MethodAnalysisContext::Recovery* method = nullptr;
};
[[nodiscard]] FlowValueEquation ProjectedRecoveryEquation(const RecoveryExpressionInput&,ExprId);
// Mark current expression subtrees that still own a checked source action or
// exception-stage boundary. Use only with the flow for this same projection.
void IndexRetainedRecoverySubtrees(const FunctionTree&, const RecoveryExpressionInput&,
    const RecoveryFlow&, std::pmr::vector<std::uint8_t>& retained);
[[nodiscard]] bool WritableRecoveryBinding(const FunctionTree&,SymbolId);
// Successful result identities depend on the proposal's expression operands
// and canonical bindings. They carry no initialization or execution proof.
[[nodiscard]] RecoveryValueIdentities AnalyzeRecoveryValueIdentities(
    const FunctionTree&, const RecoveryExpressionInput&);
// Pure facts, not a plan updater. Original normal-result facts are replaced by
// the actual proposal producer; effects and initialization remain independent.
[[nodiscard]] RecoveryExpressions AnalyzeRecoveryExpressions(const FunctionTree&,
    const RecoveryExpressionInput&,std::span<const std::uint8_t> initialized,std::span<const std::uint8_t> retained = {});
// Synchronous loan from the current immutable planning revision. A trial
// may overlay declaration tables only. Neither the owner nor its expression
// operands may be edited before the trial returns.
struct DeclarationExpressionSource {
  const FunctionTree& tree;
  const BindingInitializers& plan;
  const RecoveryExpressionStructure& structure;
  std::span<const FlowValueEquation> equations;
  std::span<const ExprId> postorder;
};
struct FlowKindScratch;
struct UnpairedExceptionStages;
struct RecoveryProjection {
  RecoveryExpressionFacts expressions;
  // Both bootstrap and refinement write this graph's normal_kinds in place.
  // No borrowed view has to survive moving a candidate or extracting its CFG.
  RecoveryFlow flow;
  std::optional<BindingActions> binding_actions;
  std::vector<std::uint8_t> initialized_reads;

  // A projection can move before publication. Rebind only its own completed
  // order, certified for this exact entry and post-refinement revision.
  const FlowDominance* PlacementDominance() & {
    if (!placement_ || entry_ != flow.entry || placement_->order.topology != flow.TopologyStamp())
      return nullptr;
    placement_->order.owner = &flow;
    return &placement_->order;
  }
  std::variant<FlowInitializationOrder, TreeStructureError> TakePlacementOrder() & {
    if (!PlacementDominance()) return AnalyzeFlowInitializationOrder(flow);
    auto result = std::move(*placement_);
    placement_.reset();
    return result;
  }

  std::optional<BindingPaths> TakeLivenessPaths() & {
    if (!paths_ || entry_ != flow.entry || topology_ != flow.TopologyStamp()) return {};
    BindingPaths result(flow, std::move(*paths_));
    paths_.reset();
    return result;
  }

  // No graph parameter: only this projection can consume its solve. A trial
  // may move as a whole. Entry/revision checks are additional guards, not
  // evidence that unrelated graphs of the same size have the same edges.
  std::vector<std::uint8_t> TakeReachability() & {
    if (reached_.empty() || entry_ != flow.entry || topology_ != flow.TopologyStamp()) return {};
    return std::exchange(reached_, {});
  }

 private:
  friend struct FlowKindScratch;
  friend std::variant<RecoveryProjection, UnpairedExceptionStages, TreeStructureError>
      TryPrepareRecoveryProjection(const FunctionTree&, LegacyFlowProjection, const RecoveryExpressionInput&,
                                   FlowKindScratch*, const DeclarationExpressionSource*);
  std::optional<FlowInitializationOrder> placement_;
  std::optional<BindingPathIndex> paths_;
  FlowPoint entry_{};
  FlowTopologyStamp topology_{};
  std::vector<std::uint8_t> reached_;
};
struct UnpairedExceptionStages {
  std::size_t nodes, edges;
};
// Common provider: conservative proposal -> shared initialization equations
// and sparse value facts -> joint executable-completion solve -> final effects.
// Both current and candidate plans use it, with or without original IR.
// Raw-proof invalidation participates in the same completion dependencies.
// The returned facts/flow describe ONLY this
// proposal. Scope/handler/provenance use the same adapter as committed passes;
// preparation must not publish them as facts of another revision.
[[nodiscard]] std::variant<RecoveryProjection,TreeStructureError> PrepareRecoveryProjection(
    const FunctionTree&,LegacyFlowProjection,const RecoveryExpressionInput&);
// A speculative caller may decline a well-formed projection that changes
// the exception-stage history. No flow or expression facts escape that trial.
[[nodiscard]] std::variant<RecoveryProjection, UnpairedExceptionStages, TreeStructureError> TryPrepareRecoveryProjection(
    const FunctionTree&, LegacyFlowProjection, const RecoveryExpressionInput&, FlowKindScratch*,
    const DeclarationExpressionSource* declaration = nullptr);
}  // namespace abcd::source
#endif
