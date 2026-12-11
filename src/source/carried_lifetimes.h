// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CARRIED_LIFETIMES_H_
#define ABCD_SOURCE_CARRIED_LIFETIMES_H_

#include "cell_lifetime.h"
#include "environment_carry_placement.h"

namespace abcd::source {
struct CarriedFamilyLifetime {
  LoopId loop;
  ControlId body;
  CellScopeId scope;
  std::vector<analysis::OpId> seeds;
  CarryLoopPlacement placement;
  std::vector<CarryWorkingTransfer> transfers;
};
struct CarriedSlotLifetime {
  CellId cell;
  std::uint32_t family;
  LoopId loop;
};
enum class CarriedAccessKind : std::uint8_t { kLoad, kStore, kSnapshot, kRestore, kGuard };
struct CarriedAccess {
  CellId cell;
  CarriedAccessKind kind;
  // Local to the slot family's transfers. The guard's ValueId is still its
  // original SSA operand; load identifies the canonical lexical definition.
  std::optional<std::uint32_t> transfer;
  std::optional<analysis::OpId> load;
  bool pending = false;  // Private ordinary access before installation.
  bool UsesPending() const { return pending || kind == CarriedAccessKind::kRestore; }
};
struct CarriedCellRange { std::uint32_t first, count; };
struct CarriedLifetimes {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::vector<CarriedFamilyLifetime> families;
  std::vector<std::optional<CarriedSlotLifetime>> cells;
  std::vector<std::optional<CarriedAccess>> operations;
  std::vector<CarriedCellRange> seeds;  // OpId -> seed_cells
  std::vector<CarriedCellRange> loops;  // LoopId -> loop_cells
  std::vector<CellId> seed_cells, loop_cells;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;

  [[nodiscard]] std::span<const CellId> SeedCells(analysis::OpId seed) const;
  [[nodiscard]] std::span<const CellId> LoopCells(LoopId loop) const;
};

// Inputs borrow the independently checked working cell/evaluation and control
// owners of this revision. This schedules lexical activations; only checked
// source syntax and correspondence at those exact origins may publish.
[[nodiscard]] std::variant<CarriedLifetimes, CarryPlacementFailure>
BuildCarriedLifetimes(const analysis::ValueProgram&, const analysis::ValueEnvironments&,
    const CellPlan&, const CellLifetimes&, const ExceptionTreeInput&,
    analysis::SemanticBudget = {}, std::span<const analysis::ValueId> canonical_values = {});
}  // namespace abcd::source
#endif
