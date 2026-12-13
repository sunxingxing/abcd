// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_PHASED_VALUE_RULES_H_
#define ABCD_ANALYSIS_PHASED_VALUE_RULES_H_

#include <limits>
#include "phased_value_import.h"
#include "operand_view.h"

namespace abcd::analysis { struct EnvironmentRenewal; }
namespace abcd::analysis::detail {
using PhaseError = ValueImportError;
inline void RequirePhase(bool condition, PhaseError error,
                         std::optional<abc::CodeOffset> pc = {}) {
  if (!condition) throw ValueImportFailure{error, pc};
}
template <typename T> void ReservePhaseEntries(std::vector<T>& values, std::size_t count) {
  RequirePhase(count <= std::numeric_limits<std::uint32_t>::max(), PhaseError::kResourceLimit);
  values.reserve(count);
}
inline bool SameSlot(const ScalarSlot& a, const ScalarSlot& b) {
  if (a.index() != b.index()) return false;
  const auto* reg = std::get_if<abc::RegisterId>(&a);
  return !reg || *reg == std::get<abc::RegisterId>(b);
}
FlowEdgeKind PhaseEdgeKind(ExceptionArcKind kind);
OperandView PhaseOperands(const SemanticInstruction& instruction);
struct PhaseImportInput {
  explicit PhaseImportInput(const PhasedValueInput& bound)
      : flow(bound.flow), ssa(bound.ssa), values(bound.values), frame(bound.frame), bound(&bound) {}
  explicit PhaseImportInput(const FramedValueInput& framed)
      : flow(framed.flow), ssa(framed.ssa), values(framed.values), frame(framed.frame),
        frames(framed.frames.get()) {}
  const ExceptionFlow& flow;
  const ExceptionSsa& ssa;
  const ExceptionValueFlow& values;
  const abc::FrameLayout& frame;
  const PhasedValueInput* bound = nullptr;
  const EnvironmentFrames* frames = nullptr;
  FrameLocalInitialization FrameLocals() const {
    return bound ? bound->frame_locals : FrameLocalInitialization::kUnproved;
  }
};
// Traverses every kind of successor from entry; environment absence is checked
// against this topology, never used as a reachability oracle.
std::vector<PhaseReachability> CheckPhaseInput(const PhaseImportInput& input);
const EnvironmentRenewal* ResetProjection(const PhasedValueInput& input);
[[nodiscard]] std::variant<PhasedImportProof, ValueImportFailure> VerifyPhaseGraph(
    const ValueProgram&, const PhaseImportInput&);
ValueOperand PhaseLiteral(const ScalarValue& value);
}  // namespace abcd::analysis::detail
#endif
