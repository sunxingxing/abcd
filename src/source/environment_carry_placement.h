#ifndef ABCD_SOURCE_ENVIRONMENT_CARRY_PLACEMENT_H_
#define ABCD_SOURCE_ENVIRONMENT_CARRY_PLACEMENT_H_

#include "abcd/analysis/environment_renewal.h"
#include "abcd/source/source_ids.h"

namespace abcd::source {
struct FunctionTree;
struct OriginalFlow;

struct CarryPlacementEdge {
  analysis::ExceptionNodeId source;
  std::uint8_t successor;
  auto operator<=>(const CarryPlacementEdge&) const = default;
};
enum class CarryPlacementError : std::uint8_t {
  kInput, kHeader, kRestore, kActivation, kObservation, kOwner,
  kResourceLimit, kWorkLimit
};
struct CarryPlacementFailure {
  CarryPlacementError kind;
  std::optional<analysis::ExceptionNodeId> phase;
};
// Both first and subsequent activation paths must pass the same source loop
// header before any use of the moved binding. The original snapshot and copy
// are separate: a checked placement must not resample an old closure's cell.
struct CarryLoopPlacement {
  analysis::EnvironmentId family;
  analysis::ExceptionNodeId header;
  std::vector<analysis::ExceptionNodeId> first_allocations;
  std::vector<std::uint32_t> restores;  // Indices in original restore_frontiers.
  std::vector<CarryPlacementEdge> entries;
  std::uint64_t work = 0;
};

// A candidate original header is supplied by a verified control owner. This
// phase only checks its raw binding paths and does not authorize emission.
[[nodiscard]] std::variant<CarryLoopPlacement, CarryPlacementFailure>
ProveCarryLoopPlacement(const analysis::EnvironmentRenewalEvidence& renewal,
                        analysis::EnvironmentId family,
                        analysis::ExceptionNodeId header,
                        analysis::SemanticBudget budget = {});

// Rebind to the actual loop statement after tree flow verifies its LoopOrigin.
// Replay the raw paths; do not trust a stored placement or the printer.
[[nodiscard]] std::variant<std::uint64_t, CarryPlacementFailure>
VerifyCarryLoopPlacement(const FunctionTree& tree, const OriginalFlow& original,
                         StmtId loop, const CarryLoopPlacement& placement,
                         analysis::SemanticBudget budget = {});
}  // namespace abcd::source
#endif
