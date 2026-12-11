// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXCEPTION_RESULT_STAGES_H_
#define ABCD_SOURCE_EXCEPTION_RESULT_STAGES_H_
#include "exception_snapshot_index.h"

namespace abcd::source {
struct ForOfEvaluationInput;
struct ExceptionResultStage {
  CatchSlotId slot;
  analysis::ValueId value;
  // A parameter can supply the invocation's initial save before any original
  // operation. All other writes correspond to a successful result Commit.
  std::optional<analysis::OpId> producer;
  analysis::WorkBlockId commit;
};
enum class ExceptionResultStageStatus : std::uint8_t { kNoDemand, kUnproven, kProven };
struct ExceptionResultStages {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  analysis::WorkBlockId entry;
  std::vector<ExceptionResultStageStatus> slots;
  std::vector<ExceptionResultStage> writes;
};
// The stage index verifies each copy's exact producer before it can suppress
// the throw-side assignment. A proved slot has a write for every such copy.
inline bool ProvenResultStageSlot(const ExceptionResultStages& stages, CatchSlotId slot) {
  return slot.value < stages.slots.size() && stages.slots[slot.value] == ExceptionResultStageStatus::kProven;
}
struct ExceptionResultWriteId {
  std::size_t value;
  auto operator<=>(const ExceptionResultWriteId&) const = default;
};
struct ExceptionResultWriteRange { std::size_t first = 0, count = 0; };
struct ExceptionResultStageIndex {
  std::vector<std::uint8_t> saved_slots; // CatchSlotId indexed physical normal-save ownership.
  // Invocation first, then producer/slot order. Ranges index this array.
  std::vector<ExceptionResultStage> writes;
  ExceptionResultWriteRange invocation;
  std::vector<ExceptionResultWriteRange> producers;
  // Original ParallelCopy index. Absence retains the existing copy placement;
  // a present entry names the single physical normal-result assignment.
  std::vector<std::optional<ExceptionResultWriteId>> copies;
};
// Requires validated phased SSA, copies, aliases, and the actual invocation
// entry. Candidate private writes occur at original normal result commits.
// Shared sparse liveness/reaching definitions must prove the exact operand at
// EVERY demanding throw; no per-slot CFG walk. Unsupported operand placement
// or competing/missing state leaves that slot unproven, never silently staged.
// When a checked read has distinct spill names at its two raw throw ports,
// reuse proved dominating snapshots for the write and its original consumers.
// This proves the raw state schedule only. Native expression ownership, result
// availability at other uses and source execution counts need their own proof.
// With native iterators, only retained catch commits can own result saves.
ExceptionResultStages BuildExceptionResultStages(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::WorkBlockId entry, TreeCheckBudget&,
    const ForOfEvaluationInput* = nullptr);
// Re-proves the supplied writes, never regenerates missing candidates. A
// conservative Unproven slot is allowed; every claimed Proven slot must pass
// all original throw queries. Writes have unique physical ownership.
void VerifyExceptionResultStages(const analysis::ValueProgram&, const EvaluationPlan&,
    analysis::WorkBlockId entry, const ExceptionResultStages&, TreeCheckBudget&);
// Re-proves the supplied schedule before connecting original copy occurrences
// to physical writes. Source construction and original-flow correspondence can
// independently rebuild the same index; neither searches by printed syntax.
// O(I + P log(W+1) + W log(W+1)) indexing beyond schedule verification,
// O(I + P + W) storage; I operations, P copies, W proposed writes.
ExceptionResultStageIndex IndexExceptionResultStages(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::WorkBlockId entry, const ExceptionResultStages&,
    TreeCheckBudget&);
}  // namespace abcd::source
#endif
