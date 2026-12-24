// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EVALUATION_ALIASES_H_
#define ABCD_SOURCE_EVALUATION_ALIASES_H_

#include "evaluation_plan.h"

namespace abcd::graph { struct DominatorTree; }
namespace abcd::analysis { using graph::DominatorTree; }
namespace abcd::source {
struct EvaluationAliasesBuilt {};
[[nodiscard]] std::vector<std::optional<analysis::ValueId>> ArrayJoinCopies(
    const analysis::ValueProgram& graph);
// A proved SSA identity is projected only onto an existing language binding.
// Mutable phi locations require an independent availability and activation proof.
bool IsIdentityPhiInput(const EvaluationPlan& plan, const analysis::OperandUse& use);
bool SourceIdentityRoot(const analysis::ValueProgram& graph, analysis::ValueId root);
std::optional<analysis::ValueId> SourcePhiAlias(const analysis::ValueProgram& graph,
    std::span<const analysis::ValueId> identities, analysis::ValueId value);
[[nodiscard]] std::vector<std::optional<analysis::ValueId>> IndexPhasedPhiAliases(
    const analysis::ValueProgram&, std::span<const analysis::ValueId>,
    const analysis::DominatorTree&, bool& has_phi_binding_roots,
    std::span<const ForOfUseDisposition> for_of = {}, CatchPhiBindings catch_bindings = CatchPhiBindings::kPreserve,
    std::span<const std::uint8_t> joined = {});
// Internal, after fresh availability/use checking and liveness projection.
// Changes only the local plan under construction; discard it on failure.
[[nodiscard]] std::variant<EvaluationAliasesBuilt, EvaluationFailure> BuildEvaluationAliases(
    const analysis::ValueProgram& graph, EvaluationPlan& plan,
    const CellEvaluation* literal_cells = nullptr,
    std::span<const std::optional<analysis::ValueId>> snapshot_aliases = {},
    const analysis::DominatorTree* dominators = nullptr);
struct CatchSnapshotAliases {
  std::vector<std::optional<analysis::ValueId>> values;
  bool has_catch_phi_candidate = false;
  bool has_equivalent_phi_candidate = false;
};
// Only staged exceptional copies can reuse a dominating materialization of
// the same phi/catch value. The caller may supply already checked dominance.
[[nodiscard]] std::variant<CatchSnapshotAliases, EvaluationFailure> BuildCatchSnapshotAliases(
    const analysis::ValueProgram&, const EvaluationPlan&,
    const analysis::DominatorTree* dominators = nullptr);
// Borrow the original phi binding proof. A physical save still checks its
// own availability and retains the raw copies. A placement retry can use
// the index to identify a changed premise and verify its new schedule.
[[nodiscard]] std::variant<std::vector<std::optional<analysis::ValueId>>, EvaluationFailure> IndexCatchPhiBindings(
    const analysis::ValueProgram&, const EvaluationPlan&, const analysis::DominatorTree&, CatchPhiBindings);
struct SelectionSnapshotAliases {
  std::vector<std::optional<analysis::ValueId>> values;
};
// Propose sharing private phi copies for a still-unplaced selection. Exception
// snapshots keep their own proof and original Before occurrences.
[[nodiscard]] std::variant<SelectionSnapshotAliases, EvaluationFailure> ProposeSelectionSnapshotAliases(
    const analysis::ValueProgram&, const EvaluationPlan&, const analysis::DominatorTree&);
enum class SnapshotRead : std::uint8_t { kBeforeCopy, kCurrent };
// Match a pure exceptional snapshot with its input at a proposed earlier
// save or at a point dominated by the copy. A physical save can borrow the
// checked phi input index while keeping the original SSA identity.
[[nodiscard]] std::optional<analysis::ValueId> CatchSnapshotInputAt(
    const analysis::ValueProgram&, const EvaluationPlan&, analysis::ValueId snapshot,
    analysis::WorkBlockId, std::uint32_t order, const analysis::DominatorTree&,
    SnapshotRead = SnapshotRead::kBeforeCopy,
    std::span<const std::optional<analysis::ValueId>> save_phi_inputs = {});
// Checks local copy equations/flat roots against independently checked
// phi/copy SCC identities. A caller can lend the proof from cell verification.
// A downstream checker can take ownership of the independently built map.
[[nodiscard]] std::variant<std::uint64_t, EvaluationFailure> VerifyEvaluationAliases(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    const analysis::DominatorTree* dominators = nullptr,
    const VerifiedPhiCopies* verified = nullptr,
    const VerifiedCellEvaluation* verified_cells = nullptr,
    std::vector<analysis::ValueId>* retained_identities = nullptr);
}  // namespace abcd::source
#endif
