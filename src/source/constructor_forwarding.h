// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONSTRUCTOR_FORWARDING_H_
#define ABCD_SOURCE_CONSTRUCTOR_FORWARDING_H_

#include "derived_projection.h"
#include "abcd/analysis/capture_effect.h"

namespace abcd::analysis {
struct ExceptionFlow;
class ExceptionSsa;
}
namespace abcd::source {
struct ConstructorForwardingProof {
  RouteInputIdentity identity;
  abc::EntityOffset method;
  abc::FrameLayout frame;
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  // Original instruction order; no static limit on mutually exclusive sites.
  std::vector<analysis::OpId> calls;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
struct InvocationFrameWrites {
  // Original phase-node indexed. Before and Catch do not write these slots.
  std::vector<bool> changes;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
[[nodiscard]] std::variant<InvocationFrameWrites, DerivedProjectionError>
InspectInvocationFrame(const analysis::ExceptionFlow&, const analysis::ExceptionSsa&,
    std::span<const std::optional<analysis::ExceptionNodeId>> before,
    const analysis::ValueProgram&, const FunctionContext&, analysis::SemanticBudget);
// Explicit source projection only. Unlike whole-body implicit elision, effects
// and non-forwarding cycles remain in the body. Original frame writes are not
// visible in ordinary ValueSuperCall operands and must be proved separately.
[[nodiscard]] std::variant<ConstructorForwardingProof, DerivedProjectionError>
ProveConstructorForwarding(const FileFunction&, const FunctionContext&,
    analysis::SemanticBudget = {}, std::span<const analysis::CapturePreservation> = {});
[[nodiscard]] std::optional<DerivedProjectionError> VerifyConstructorForwarding(
    const FileFunction&, const FunctionContext&, const ConstructorForwardingProof&,
    analysis::SemanticBudget = {}, std::span<const analysis::CapturePreservation> = {});
}
#endif
