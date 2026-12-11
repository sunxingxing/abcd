// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_PHASED_VALUE_IMPORT_H_
#define ABCD_ANALYSIS_PHASED_VALUE_IMPORT_H_

#include "abcd/analysis/environment_slot_writes.h"
#include "abcd/analysis/exception_inputs.h"
#include "abcd/analysis/value_import.h"

namespace abcd::analysis {
// All analyses must belong to the same unchanged BuildExceptionFlow input.
// Borrowed for this call only; source owners must separately certify creation,
// module/capture bindings, normalization, dispatch and source-contract premises.
struct PhasedValueInput {
  const ExceptionFlow& flow;
  const ExceptionSsa& ssa;
  const EnvironmentFlow& environments;
  const ExceptionValueFlow& values;
  const ExceptionInputProof& proof;
  const abc::FrameLayout& frame;
};
struct PhasedImportProof { std::uint64_t work; std::size_t allocated_bytes = 0; };
struct ImportedPhases {
  ValueProgram graph;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
struct FramedValueInput {
  const ExceptionFlow& flow;
  const ExceptionSsa& ssa;
  const ExceptionValueFlow& values;
  const abc::FrameLayout& frame;
  std::shared_ptr<const EnvironmentFrames> frames;
};
// Borrow for the duration of a control analysis. Catch topology and iterator
// completion can be checked on either exact import without asserting a static
// binding for a dynamically selected lexical frame.
class PhasedControlInput {
 public:
  PhasedControlInput(const PhasedValueInput& input)
      : flow(input.flow), ssa(input.ssa), values(input.values), frame(input.frame), bound_(&input) {}
  PhasedControlInput(const FramedValueInput& input)
      : flow(input.flow), ssa(input.ssa), values(input.values), frame(input.frame), framed_(&input) {}

  const ExceptionFlow& flow;
  const ExceptionSsa& ssa;
  const ExceptionValueFlow& values;
  const abc::FrameLayout& frame;
  const PhasedValueInput* Bound() const { return bound_; }
  const FramedValueInput* Framed() const { return framed_; }

 private:
  const PhasedValueInput* bound_ = nullptr;
  const FramedValueInput* framed_ = nullptr;
};
// Working value/phase correspondence for a method with edge-selected frames.
// Reads retain their original VM domains, including Unknown. This immutable
// owner has no conversion to a source-certified PhasedValueInput or PhasedBody.
class FramedValueProgram {
 public:
  [[nodiscard]] const ValueProgram& Graph() const { return imported_.graph; }
  [[nodiscard]] const std::shared_ptr<const EnvironmentFrames>& Frames() const { return frames_; }
  [[nodiscard]] const EnvironmentSlotWrites& SlotWrites() const { return slot_writes_; }
  [[nodiscard]] std::size_t AllocatedBytes() const { return imported_.allocated_bytes + slot_writes_.AllocatedBytes(); }
  [[nodiscard]] std::uint64_t Work() const { return imported_.work + slot_writes_.work; }

 private:
  friend std::variant<FramedValueProgram, ValueImportFailure>
      BuildFramedValues(const FramedValueInput&, SemanticBudget);
  FramedValueProgram(ImportedPhases graph, std::shared_ptr<const EnvironmentFrames> frames,
                     EnvironmentSlotWrites slot_writes)
      : imported_(std::move(graph)), frames_(std::move(frames)), slot_writes_(std::move(slot_writes)) {}
  ImportedPhases imported_;
  std::shared_ptr<const EnvironmentFrames> frames_;
  EnvironmentSlotWrites slot_writes_;
};
[[nodiscard]] std::variant<FramedValueProgram, ValueImportFailure>
BuildFramedValues(const FramedValueInput&, SemanticBudget = {});
// Import and independent verification share the supplied peak allowance.
// The result reports total work and retained graph bytes for the caller.
[[nodiscard]] std::variant<ImportedPhases, ValueImportFailure> BuildPhasedValues(
    const PhasedValueInput& input, SemanticBudget budget = {});
// Low-level import, not a source receipt. Retains typed Hole operations and
// their original SSA domains; callers may use kHoleTransport input checking.
// Such graphs require protocol recovery before source evaluation. No internal
// domain is upgraded to Language by importing it.
// Additional owned graph and scratch
// share the budget; caller separately admits retained input analyses.
[[nodiscard]] std::variant<ValueProgram, ValueImportFailure> ImportPhasedValues(
    const PhasedValueInput& input, SemanticBudget budget = {});
// Independent comparison of the unedited graph, not another importer run.
[[nodiscard]] std::variant<PhasedImportProof, ValueImportFailure> VerifyImportedPhases(
    const ValueProgram& graph, const PhasedControlInput& input, SemanticBudget budget = {});
}  // namespace abcd::analysis
#endif
