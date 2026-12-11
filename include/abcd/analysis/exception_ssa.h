// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_EXCEPTION_SSA_H_
#define ABCD_ANALYSIS_EXCEPTION_SSA_H_
#include <utility>
#include "abcd/analysis/exception_flow.h"

namespace abcd::analysis {
class ExceptionSsa {
 public:
  ExceptionSsa(ExceptionSsa&&) noexcept = default;
  ExceptionSsa& operator=(ExceptionSsa&&) noexcept = default;
  // Requires the unchanged output of BuildExceptionFlow. Site/phi indices in
  // Values/Inputs refer to flow.nodes, never directly to ABC instructions.
  // Catch definitions are not yet a Language-value or environment-state proof.
  [[nodiscard]] static std::variant<ExceptionSsa, RegisterUseFailure, IdfError,
                                    DominatorError, SsaError>
  Build(const ExceptionFlow& flow, std::uint64_t frame_size,
        IdfQuota& quota, IdfBudget budget = {});
  [[nodiscard]] std::span<const SsaRead> Reads(ExceptionNodeId node) const {
    return registers_.Reads(InstructionId{node.value});
  }
  [[nodiscard]] std::span<const SsaRead> AllReads() const {
    return registers_.AllReads();
  }
  [[nodiscard]] std::optional<SsaValueId> Write(ExceptionNodeId node) const {
    return registers_.Write(InstructionId{node.value});
  }
  [[nodiscard]] std::span<const RegisterValue> Values() const { return registers_.Values(); }
  [[nodiscard]] std::span<const PhiInput> AllInputs() const { return registers_.AllInputs(); }
  [[nodiscard]] std::span<const PhiInput> Inputs(SsaValueId phi) const {
    return registers_.Inputs(phi);
  }
  [[nodiscard]] const SsaWork& Work() const { return registers_.work; }
  // For a local named guard, every use of a register carrying the
  // accumulator snapshot must be another transfer or follow guard success.
  [[nodiscard]] bool HiddenGuardCopies(InstructionId load, InstructionId guard) const;
  [[nodiscard]] std::size_t AllocatedBytes() const {
    return registers_.AllocatedBytes() + hidden_.capacity() * sizeof(hidden_.front());
  }
 private:
  friend class EnvironmentFrames;
  using PhaseRegisters = std::optional<RegisterEffect> (*)(const SemanticInstruction&, ExceptionPhase);
  // State owners share the original phased topology and edge ordinals.
  static std::variant<RegisterSsa, RegisterUseFailure, IdfError, DominatorError, SsaError>
  BuildRegisters(const ExceptionFlow&, std::uint64_t slots, PhaseRegisters, IdfQuota&, IdfBudget,
                 DominatorTree* = nullptr);
  void IndexGuardCopies(const ExceptionFlow&, const DominatorTree&, IdfQuota&, IdfBudget);
  explicit ExceptionSsa(RegisterSsa registers) : registers_(std::move(registers)) {}
  RegisterSsa registers_;
  std::vector<std::pair<InstructionId, InstructionId>> hidden_;
};
}  // namespace abcd::analysis
#endif
