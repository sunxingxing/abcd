#ifndef ABCD_SOURCE_EVALUATION_ALIASES_H_
#define ABCD_SOURCE_EVALUATION_ALIASES_H_

#include "evaluation_plan.h"

namespace abcd::analysis { struct DominatorTree; }
namespace abcd::source {
struct EvaluationAliasCost {
  std::size_t bytes;
  std::uint64_t work;
};
// A proved SSA identity is projected only onto an existing language binding.
// Catch bindings/staging and mutable unresolved phi locations stay distinct.
bool IsIdentityPhiInput(const EvaluationPlan& plan, const analysis::OperandUse& use);
bool SourceIdentityRoot(const analysis::ValueProgram& graph, analysis::ValueId root);
std::optional<analysis::ValueId> SourcePhiAlias(const analysis::ValueProgram& graph,
    std::span<const analysis::ValueId> identities, analysis::ValueId value,
    std::span<const std::optional<analysis::ValueId>> native_phi_aliases = {});
[[nodiscard]] std::vector<std::optional<analysis::ValueId>> IndexNativePhiAliases(
    const analysis::ValueProgram&, std::span<const analysis::ValueId>,
    const analysis::DominatorTree&, TreeCheckBudget&,
    std::span<const ForOfUseDisposition> for_of = {});
// Internal, after fresh availability/use checking and liveness projection.
// Changes only the local plan under construction; discard it on failure.
[[nodiscard]] std::variant<EvaluationAliasCost, EvaluationFailure> BuildEvaluationAliases(
    const analysis::ValueProgram& graph, EvaluationPlan& plan, analysis::SemanticBudget budget,
    const CellEvaluation* literal_cells = nullptr,
    std::span<const std::optional<analysis::ValueId>> catch_snapshots = {},
    const analysis::DominatorTree* dominators = nullptr);
struct CatchSnapshotAliases {
  std::vector<std::optional<analysis::ValueId>> values;
  std::uint64_t work = 0;
  std::size_t checked_bytes = 0;
};
// Only staged exceptional copies can reuse a dominating materialization of
// the same phi/catch value. The caller may supply already checked dominance.
[[nodiscard]] std::variant<CatchSnapshotAliases, EvaluationFailure> BuildCatchSnapshotAliases(
    const analysis::ValueProgram&, const EvaluationPlan&, analysis::SemanticBudget,
    const analysis::DominatorTree* dominators = nullptr);
// Checks local copy equations/flat roots against independently checked
// phi/copy SCC identities. A caller can lend the proof from cell verification.
[[nodiscard]] std::variant<std::uint64_t, EvaluationFailure> VerifyEvaluationAliases(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan, analysis::SemanticBudget budget,
    const analysis::DominatorTree* dominators = nullptr,
    const VerifiedPhiCopies* verified = nullptr,
    const VerifiedCellEvaluation* verified_cells = nullptr);
}  // namespace abcd::source
#endif
