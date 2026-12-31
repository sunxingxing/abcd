// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASED_METHOD_H_
#define ABCD_SOURCE_PHASED_METHOD_H_

#include "phased_body.h"

namespace abcd::source {
struct PrefixCaptureBinding;
[[nodiscard]] bool ReadOnlyCloseContinuation(const analysis::ExceptionFlow&,
    std::span<const FrameCloseArrival>, std::span<const analysis::EnvironmentFrameObservation>);
// A failed close-only projection can admit the ordinary frame for a
// closure only as a measured slot-range approximation. A depth conflict
// alone is insufficient, as is capacity evidence for another invocation.
inline bool MeasuredClosureSlotGap(const PhasedCaptureGap& gap, abc::EntityOffset method,
                                   analysis::EntryFrameCoverage coverage) {
  const auto& evidence = gap.slot_range;
  return coverage == analysis::EntryFrameCoverage::kModuleChain &&
      gap.kind == PhasedCaptureGapKind::kSlotRange && evidence &&
      evidence->creator == method && evidence->pc == gap.pc &&
      evidence->slot.value == gap.address.slot.value && evidence->slot.value >= evidence->slots;
}
// Immutable owner for original phase analyses and their working control/value
// products. Views are assembled on demand: moving this owner never leaves
// references into moved stack objects. Same-file selection/body is a caller
// prerequisite; constants, ABI, captures and publication remain downstream.
class PhasedMethod {
 public:
  PhasedMethod(PhasedMethod&&) noexcept;
  PhasedMethod& operator=(PhasedMethod&&) noexcept;
  ~PhasedMethod();
  [[nodiscard]] static std::variant<PhasedMethod, PhasedMethodError, EvaluationFailure> Build(
      const FunctionContext& context, const abc::MethodBody& body, const PhasedModuleBinding* modules = nullptr,
      std::span<const analysis::AwaitSite> awaits = {},
      std::span<const abc::CodeOffset> source_pcs = {},
      std::span<const analysis::YieldSite> yields = {},
      std::optional<abc::CodeOffset> generator_invocation_end = {},
      std::span<const analysis::PrivateFieldSite> private_fields = {},
      std::span<const PrefixCaptureBinding> prefix = {});
  // Missing child ownership still rejects; staged discovery cannot publish.
  [[nodiscard]] static std::variant<PhasedMethod, PhasedMethodError, EvaluationFailure> Evaluate(
      PhasedBody body);
  const analysis::ValueProgram& Graph() const;
  const EvaluationPlan& Evaluation() const;
  const ControlPlan& Control() const;
  const ModuleAliases* Modules() const;
  ExceptionTreeInput TreeInput(const abc::MethodBody& body) const;
 private:
  static std::variant<PhasedMethod, PhasedMethodError, EvaluationFailure> Evaluate(
      PhasedBody body, IncomingCells incoming);
  struct Storage;
  explicit PhasedMethod(std::unique_ptr<const Storage> storage);
  std::unique_ptr<const Storage> storage_;
};
}  // namespace abcd::source
#endif
