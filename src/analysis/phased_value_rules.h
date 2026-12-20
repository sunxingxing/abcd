// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_PHASED_VALUE_RULES_H_
#define ABCD_ANALYSIS_PHASED_VALUE_RULES_H_

#include <limits>
#include "../phase_arena.h"
#include "phased_value_import.h"
#include "operand_view.h"

namespace abcd::analysis { struct EnvironmentRenewal; class MethodAnalysisContext; }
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
// One synchronous call owns the immutable input proof. Only Populate can
// carry it into graph verification. A standalone Verify always proves its
// own input, even at the same address and revision.
class PhaseImportScope final {
 public:
  [[nodiscard]] static std::optional<ValueImportFailure> Populate(
      const PhaseImportInput&, ValueProgram&, std::optional<MethodAnalysisContext>*);
  [[nodiscard]] static std::variant<PhasedImportProof, ValueImportFailure> Verify(
      const ValueProgram&, const PhaseImportInput&);
 private:
  explicit PhaseImportScope(const PhaseImportInput&);
  void Assemble(ValueProgram&) const;
  void CheckGraph(const ValueProgram&) const;
  const PhaseImportInput& input_;
  PhaseArena scratch_;
  std::pmr::vector<PhaseReachability> reachable_{&scratch_};
  const EnvironmentRenewal* reset_ = nullptr;
  std::size_t edges_ = 0;
  std::size_t exceptional_ = 0;
  std::size_t literal_hint_ = 0;
};
ValueOperand PhaseLiteral(const ScalarValue& value);
}  // namespace abcd::analysis::detail
#endif
