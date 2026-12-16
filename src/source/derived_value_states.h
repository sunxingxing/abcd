// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_DERIVED_VALUE_STATES_H_
#define ABCD_SOURCE_DERIVED_VALUE_STATES_H_
#include "derived_projection.h"
#include "abcd/analysis/capture_effect.h"
#include "abcd/analysis/local_ssa.h"
namespace abcd::source {
enum class DerivedValueState : std::uint8_t {
  kBottom, kUndefined, kSuper, kConstructor, kNewTarget, kBaseReceiver, kOther
};
struct DerivedValueEdge { std::size_t source, target; };
// Shared sparse SSA equation solver. A cycle without an external definition
// remains bottom and cannot certify a guard or a constructor return.
void SolveDerivedValueStates(std::span<DerivedValueState>, std::span<const DerivedValueEdge>);
struct DerivedValueStates {
  std::vector<DerivedValueState> values;
  bool capture_writes_known = false;
  std::vector<analysis::LocalCaptureWrite> capture_writes;
  std::vector<std::optional<analysis::InstructionRank>> site_order;
};
// One caller-owned local-SSA result can serve original receiver proofs and
// independent working-graph validation. Empty means no proven local SSA.
[[nodiscard]] std::variant<std::optional<analysis::LocalSsa>, DerivedProjectionError>
PrepareDerivedLocals(const FileFunction&,
                     std::span<const analysis::CapturePreservation>);
// Same original input and current work graph. Caller independently inspected
// every supplied same-body preservation site. Sparse local SSA selects stores;
// actual load/store addresses, effects and operands are checked again here.
// No captured incoming cell is inferred initialized or immutable. Each origin
// changes at most twice (bottom -> concrete -> other), bounding propagation.
[[nodiscard]] std::variant<DerivedValueStates, DerivedProjectionError>
BuildDerivedValueStates(const FileFunction&,
                        std::span<const analysis::OpId> calls,
                        std::span<const analysis::CapturePreservation>,
                        std::optional<analysis::LocalSsa>* prepared = nullptr,
                        CallableKind constructor = CallableKind::kDerivedConstructor);
[[nodiscard]] std::variant<DerivedValueStates, DerivedProjectionError> BuildDerivedValueStates(
    const FileFunction&, analysis::OpId call,
    std::span<const analysis::CapturePreservation>);
}
#endif
