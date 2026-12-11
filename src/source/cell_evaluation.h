// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CELL_EVALUATION_H_
#define ABCD_SOURCE_CELL_EVALUATION_H_

#include "abcd/source/evaluation_plan_cause.h"
#include "cell_initialization.h"
#include "../analysis/value_phi.h"

namespace abcd::source {
enum class IncomingCells : std::uint8_t { kReject, kConditional };
struct CellEvaluation {
  CellPlan cells;
  CellInitializations initialization;
  IncomingCells incoming = IncomingCells::kReject;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  // One immutable working-IR topology, including success-only transitions.
  // Verification checks this instance; downstream lifetime/source owners share
  // it rather than rebuilding a second set of EnvironmentIds.
  std::shared_ptr<const analysis::ValueEnvironments> environments;
  // Shared SSA copy/phi identity equations. Initialization and source alias
  // consumers use this same index; no per-guard copy-chain walk or layout test.
  analysis::ValueIdentities identities;
  // Indexed by CellId: the first store that must be this local cell's native
  // lexical declaration. A child's TDZ or certified renewal may require it.
  std::vector<std::optional<analysis::OpId>> deferred;
};

// O(1) after fresh CellEvaluation verification. Incoming witnesses retain the
// existing enclosing-owner obligation; they never authorize standalone output.
// Add deferred TDZ declarations to a verified working plan. Existing owners
// remain in force and a failed merge leaves the plan unchanged. Each entry
// names an allocated cell and its live first store: ordered in the same
// block without an intervening access, or a unique store dominated by the
// allocation in independently verified normal or phased working flow.
// Exception edges bypass the allocation Commit. Tree scope/activation
// and original capture requirements remain separate obligations.
// Returns the work spent, or nothing when any entry fails these checks.
[[nodiscard]] std::optional<std::uint64_t> MarkDeferredCells(const analysis::ValueProgram& graph,
    CellEvaluation& cells, std::span<const DeferredCellInitialization> deferred, analysis::SemanticBudget budget,
    std::optional<std::size_t>* rejected = nullptr, CellEvaluationError* failure = nullptr);
// Recheck entries and rebuild cross-block dominance once: O((V+E) log V),
// plus indexed cell accesses. Scratch is charged while the table is alive.
[[nodiscard]] std::optional<std::uint64_t> VerifyDeferredCells(const analysis::ValueProgram& graph,
    const CellEvaluation& cells, analysis::SemanticBudget budget, CellEvaluationError* failure = nullptr);
[[nodiscard]] bool IsInitializedCellGuard(const analysis::ValueProgram&, const CellEvaluation&, analysis::OpId);
[[nodiscard]] std::optional<analysis::ValueId> InitializedCellGuardInput(const analysis::ValueProgram&, const CellEvaluation&, analysis::OpId);
[[nodiscard]] bool IsEnvironmentState(const analysis::ValueOperation& operation);
[[nodiscard]] bool NeedsCellEvaluation(const analysis::ValueOperation& operation);
// Incoming cells default to rejection. Conditional mode retains their owner
// obligation for child-tree construction, NOT permission to publish. Neither
// mode permits observed VM environment identities. A Language writes premise
// is explicit and must be discharged by complete child validation.
[[nodiscard]] std::variant<CellEvaluation, CellEvaluationError> BuildCellEvaluation(
    const analysis::ValueProgram& graph, analysis::SemanticBudget budget = {},
    IncomingCells incoming = IncomingCells::kReject,
    analysis::ClosureWrites writes = analysis::ClosureWrites::kUnknown,
    std::span<const CellDemand> demands = {},
    std::span<const IncomingCell> entry_demands = {}, EvaluationInputSite* failure = nullptr,
    std::span<const CellStorage> binding_demands = {});
[[nodiscard]] std::variant<std::uint64_t, CellEvaluationError> VerifyCellEvaluation(
    const analysis::ValueProgram& graph, const CellEvaluation& plan, analysis::SemanticBudget budget = {}, EvaluationInputSite* failure = nullptr);
// Phase-aware storage and completed-store witnesses, not source lifetimes.
// Keep publication closed until exception scopes/capture ownership are proved.
[[nodiscard]] std::variant<CellEvaluation, CellEvaluationError> BuildPhasedCellEvaluation(
    const analysis::ValueProgram& graph, analysis::SemanticBudget budget = {},
    IncomingCells incoming = IncomingCells::kReject,
    analysis::ClosureWrites writes = analysis::ClosureWrites::kUnknown,
    std::span<const CellDemand> demands = {}, EvaluationInputSite* failure = nullptr,
    std::span<const IncomingCell> entry_demands = {});
[[nodiscard]] std::variant<std::uint64_t, CellEvaluationError> VerifyPhasedCellEvaluation(
    const analysis::ValueProgram& graph, const CellEvaluation& plan, analysis::SemanticBudget budget = {}, EvaluationInputSite* failure = nullptr);

// Lend the identity equations checked by the cell verifier to another
// consumer in the same verification. The graph and cell plan stay immutable.
class VerifiedCellEvaluation {
 public:
  [[nodiscard]] static std::variant<VerifiedCellEvaluation, CellEvaluationError> Check(
      const analysis::ValueProgram&, const CellEvaluation&, analysis::SemanticBudget,
      EvaluationInputSite* = nullptr);
  [[nodiscard]] const analysis::ValueIdentities* Identities(
      const analysis::ValueProgram& graph, const CellEvaluation& plan) const {
    return graph_ == &graph && plan_ == &plan && graph.revision == revision_ &&
        graph.cfg_revision == cfg_revision_ ? &plan.identities : nullptr;
  }
  [[nodiscard]] std::uint64_t Work() const { return work_; }

 private:
  VerifiedCellEvaluation(const analysis::ValueProgram& graph, const CellEvaluation& plan,
      std::uint64_t work)
      : graph_(&graph), plan_(&plan), revision_(graph.revision),
        cfg_revision_(graph.cfg_revision), work_(work) {}
  const analysis::ValueProgram* graph_;
  const CellEvaluation* plan_;
  analysis::IrRevision revision_;
  analysis::CfgRevision cfg_revision_;
  std::uint64_t work_;
};
}  // namespace abcd::source
#endif
