// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FOR_IN_EMISSION_H_
#define ABCD_SOURCE_FOR_IN_EMISSION_H_
#include "exception_control.h"
#include "exception_copy_emission.h"
#include "for_in_events.h"
#include "exception_forwarding.h"
#include "loop_step_stages.h"
namespace abcd::source {
struct EvaluationPlan;
struct PhysicalCatch {
  ForInExceptionExitId exit;
  bool operator==(const PhysicalCatch&) const = default;
};
// Per original throwing entry, not a permission to erase a shared handler.
enum class ForwardingOwner : std::uint8_t { kEnumeration, kProtocolProjection };
struct ForwardedExceptionRoute {
  ForInExceptionExitId exit;
  analysis::WorkBlockId handler;
  analysis::ValueId payload;
  std::optional<analysis::ValueHandler> destination;
  ForwardingOwner owner = ForwardingOwner::kEnumeration;
  bool operator==(const ForwardedExceptionRoute&) const = default;
};
using EnumerationException = std::variant<PhysicalCatch, ForwardedExceptionRoute>;
struct ForInEmissionLoop {
  // A single acquisition/advance pair can be recovered at its decision
  // without a physical loop wrapper.
  std::optional<LoopId> loop;
  ControlId decision;
  std::optional<ControlId> body;
  EnumerationException acquisition;
  bool exhaustion_only = true;
  // Control exclusively owned by the exhaustion arm. A native loop executes
  // it after exhausting, before the wrapper's shared continuation.
  std::optional<ControlId> exhaustion;
  [[nodiscard]] bool NeedsExhaustionScope(bool has_copies) const {
    return exhaustion || (!exhaustion_only && has_copies);
  }
  bool operator==(const ForInEmissionLoop&) const = default;
};
// A borrowed control interpretation. Original nodes, arcs and LoopIds stay
// immutable. Handler removal requires a census of ALL original throw entries.
struct EnumerationContinuation {
  std::optional<ControlId> next;
  bool operator==(const EnumerationContinuation&) const = default;
};
struct ForwardedStageSite {
  analysis::EdgeId entry;
  analysis::WorkBlockId handler;
  std::uint32_t first, count;
  bool operator==(const ForwardedStageSite&) const = default;
};
enum class ForInCopyPlacement : std::uint8_t { kOriginal, kForwardedSnapshot, kStepSnapshot, kInertTest };
struct ForwardedStages {
  std::vector<std::optional<ForwardedStageSite>> before;
  std::vector<StageAssignment> assignments;
  bool operator==(const ForwardedStages&) const = default;
};
struct ForInEmissionView {
  std::vector<std::optional<EnumerationContinuation>> continuations;
  std::vector<ForInEmissionLoop> loops;
  std::vector<std::optional<std::uint32_t>> wrappers; // LoopId -> protocol
  std::vector<std::optional<std::uint32_t>> forwarded_regions; // TryId -> protocol
  std::vector<std::optional<std::uint32_t>> forwarded_operations;
  std::vector<std::optional<std::uint32_t>> forwarded_blocks;
  ForwardedStages stages;
  LoopStepStages step_stages;
  std::vector<ForInCopyPlacement> copies;
  bool Suppresses(analysis::EdgeId edge) const {
    return !copies.empty() && copies[edge.value] != ForInCopyPlacement::kOriginal;
  }
  [[nodiscard]] std::size_t RetainedBytes() const;
  // Construction checks its own peak. Only the returned vectors stay live.
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
std::variant<ForInEmissionView, ForInFailure> BuildForInEmissionView(
    const analysis::ValueProgram&, const ExceptionPlan&, const ExceptionControl&,
    const ForInPlan&, const ForInEvents&, analysis::SemanticBudget = {},
    const ProtocolForwarding* projected = nullptr, const EvaluationPlan* evaluation = nullptr);
std::variant<std::uint64_t, ForInFailure> VerifyForInCopyState(
    const analysis::ValueProgram&, const EvaluationPlan&, const ForInEmissionView&,
    analysis::SemanticBudget = {});
std::variant<std::uint64_t, ForInFailure> VerifyForInEmissionView(
    const analysis::ValueProgram&, const ExceptionPlan&, const ExceptionControl&,
    const ForInPlan&, const ForInEvents&, const ForInEmissionView&,
    analysis::SemanticBudget = {}, const ProtocolForwarding* projected = nullptr,
    const EvaluationPlan* evaluation = nullptr);
}
#endif
