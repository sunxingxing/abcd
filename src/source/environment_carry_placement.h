// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ENVIRONMENT_CARRY_PLACEMENT_H_
#define ABCD_SOURCE_ENVIRONMENT_CARRY_PLACEMENT_H_

#include "abcd/analysis/environment_renewal.h"
#include "abcd/analysis/value_ir.h"
#include "abcd/source/source_ids.h"

namespace abcd::source {
struct FunctionTree;
struct OriginalFlow;

struct CarryPlacementEdge {
  analysis::ExceptionNodeId source;
  std::uint8_t successor;
  auto operator<=>(const CarryPlacementEdge&) const = default;
};
enum class CarryEntryKind : std::uint8_t { kInitial = 1, kRestored, kEither };
struct CarryLoopEntry {
  CarryPlacementEdge edge;
  CarryEntryKind kind;
  auto operator<=>(const CarryLoopEntry&) const = default;
};
struct CarryPendingAccess {
  analysis::ExceptionNodeId before;
  std::uint16_t slot;
  auto operator<=>(const CarryPendingAccess&) const = default;
};
// The source copy consumes the SSA snapshot taken in the old environment.
// The stored value can be an intermediate copy of that same snapshot.
struct CarryLoopTransfer {
  std::uint32_t event, raw_transfer;
  std::uint16_t slot;
  analysis::ExceptionNodeId snapshot_before, snapshot_commit;
  analysis::SsaValueId snapshot;
  analysis::ExceptionNodeId restore_before, restore_commit;
  analysis::SsaValueId saved;
  std::uint32_t saved_ordinal;
  auto operator<=>(const CarryLoopTransfer&) const = default;
};
enum class CarryPlacementError : std::uint8_t {
  kInput, kHeader, kRestore, kActivation, kObservation, kOwner,
  kResourceLimit, kWorkLimit, kTransport
};
struct CarryPlacementFailure {
  CarryPlacementError kind;
  std::optional<analysis::ExceptionNodeId> phase;
};
// Before the source-loop header, private lexical accesses address the next
// generation. Captures require the installed binding. The original snapshot
// and copy remain distinct from both placements.
struct CarryLoopPlacement {
  analysis::EnvironmentId family;
  analysis::ExceptionNodeId header;
  std::vector<analysis::ExceptionNodeId> first_allocations;
  std::vector<std::uint32_t> restores;  // Indices in original restore_frontiers.
  std::vector<CarryLoopEntry> entries;
  std::vector<CarryPendingAccess> pending_accesses;  // Sorted by original phase.
  std::vector<CarryLoopTransfer> transfers;  // Sorted by event and slot.
};
struct CarryWorkingTransfer {
  std::uint32_t event;
  std::uint16_t slot;
  analysis::OpId snapshot_op;
  analysis::WorkBlockId snapshot_commit;
  analysis::ValueId snapshot;
  analysis::OpId restore_op;
  analysis::WorkBlockId restore_commit;
  analysis::UseId restore_input;
  analysis::ValueId saved;
  auto operator<=>(const CarryWorkingTransfer&) const = default;
};
struct CarryWorkingTransport {
  std::vector<CarryWorkingTransfer> transfers;  // Same order as raw placement.
};

// A single carried capture rules out a creation even if its other captures
// are independent. Unknown and empty demand sets remain conservative.
struct CarryCaptureUse {
  bool resolved = false;
  bool carried = false;
  void Include(bool uses_carried_slot) {
    resolved = true;
    carried |= uses_carried_slot;
  }
};
// Borrowed for one placement query. Only the checked cell plan can supply
// this operation-indexed projection. An absent demand is not proof of safety.
struct CarryCreationInput {
  const analysis::ValueProgram& graph;
  std::span<const CarryCaptureUse> captures;
};
// A candidate original header is supplied by a verified control owner. This
// phase only checks its raw binding paths and does not authorize emission.
[[nodiscard]] std::variant<CarryLoopPlacement, CarryPlacementFailure>
ProveCarryLoopPlacement(const analysis::EnvironmentRenewalEvidence& renewal,
                        analysis::EnvironmentId family,
                        analysis::ExceptionNodeId header,
                        const CarryCreationInput* creations = nullptr);

// Bind a freshly verified placement to unchanged phased input. This
// construction-time query retains the exact original SSA/store use. The
// independent post-tree check below replays the raw certificate.
[[nodiscard]] std::variant<CarryWorkingTransport, CarryPlacementFailure>
BindCarryWorkingTransport(const analysis::ValueProgram& graph,
                         const CarryLoopPlacement& placement);
// Original allocation/snapshot/restore Commit -> retained working operation
// and exact Commit block. Caller checks that the raw phase has the needed
// semantic role. Never interprets a PC or an ID from a different graph.
[[nodiscard]] std::optional<std::pair<analysis::OpId, analysis::WorkBlockId>>
CarriedWorkingOperation(const analysis::ValueProgram&, analysis::ExceptionNodeId commit);

// Rebind to the actual loop and the retained phased operations after tree
// flow checks its LoopOrigin. Replay raw placement once for all slots.
[[nodiscard]] std::variant<CarryWorkingTransport, CarryPlacementFailure>
BindCarryLoopTransport(const FunctionTree& tree, const OriginalFlow& original,
                       StmtId loop, const CarryLoopPlacement& placement);
[[nodiscard]] std::variant<std::uint64_t, CarryPlacementFailure>
VerifyCarryLoopPlacement(const FunctionTree& tree, const OriginalFlow& original,
                         StmtId loop, const CarryLoopPlacement& placement);
}  // namespace abcd::source
#endif
