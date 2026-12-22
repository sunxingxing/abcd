// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXCEPTION_TOPOLOGY_H_
#define ABCD_SOURCE_EXCEPTION_TOPOLOGY_H_

#include "control_skeleton.h"
#include "exception_control.h"

namespace abcd::source {
struct TryControlPort {
  analysis::WorkBlockId target;
  ControlNodeId destination;
  std::array<std::optional<ControlNodeId>, 2> normal_exits;
};
// Private projection owner. Scratch/result grants cover both this topology and
// its mapping while the shared skeleton is discovered or independently checked.
struct ExceptionTopology {
  std::vector<ControlVertex> blocks;
  std::vector<ControlLink> edges;
  std::vector<ControlId> entries;
  std::vector<std::optional<analysis::TryId>> owners;
  std::vector<std::vector<TryControlPort>> ports;
  std::vector<ScopedControlEntry> scoped_entries;
  std::vector<NestedForwardTransfer> nested_transfers;
  std::vector<LoopExitConstraint> loop_exit_constraints;
  // Only protocols with a retained post-close continuation need an anchor.
  // The original iteration header is independent of the action's lexical loop.
  std::vector<std::optional<ControlNodeId>> close_headers;
  ControlLoopLayout loops;
  ExceptionControl mapping;
};
// The projection owns these live buffers. Shared iterator receipts are
// borrowed from the caller's grant and are excluded.
std::vector<std::optional<analysis::CatchScope>> ProjectExceptionScopes(
    const analysis::ValueProgram&, const ExceptionPlan&,
    std::span<const std::uint8_t> retained);
// Preserve source statement boundaries shared by both phase projections.
void ProjectPhasePrefix(const analysis::ValueProgram&, analysis::WorkBlockId, ControlVertex&);
ExceptionTopology ProjectExceptionControl(const analysis::ValueProgram& graph,
    const ExceptionPlan& regions, TryExitMode,
    std::optional<ControlLoopScopeDemand> loop_scope = {});
ExceptionTopology ProjectProtocolControl(const analysis::ValueProgram&, const ExceptionPlan&,
    const analysis::PhasedValueInput&, const VerifiedProtocolRegionOwnership&, std::shared_ptr<const IteratorContinuationProof> = {},
    std::optional<ControlLoopScopeDemand> loop_scope = {});
ControlNodeId ProjectedPhaseUnit(const ExceptionControl&, analysis::WorkBlockId);
void VerifyLoopScopeDemand(const ExceptionTopology&);
ExceptionTopology ComposeOrdinaryEnclosures(ExceptionTopology, const ExceptionPlan&,
    const analysis::ValueProgram&, std::span<const CloseIterationBoundary>,
    const CompletionPorts*, const ProtocolForwarding&,
    std::vector<std::optional<ControlId>> protected_entries = {});
// Borrowed lexical wrapper layout, not an ExceptionPlan or dispatch proof.
// Original TryIds/ranges remain stable; parents may skip sealed dispatch units.
struct TryLoopLayout {
  std::span<const analysis::TryId> order;
  std::span<const analysis::CatchRegion> regions;
  const CompletionPorts* completion_ports = nullptr;
  const ProtocolForwarding* forwarding = nullptr;
  std::span<const std::optional<analysis::CatchScope>> scopes = {};
};
void ComposeExceptionLoops(ExceptionTopology& topology, TryLoopLayout regions,
    const analysis::ValueProgram& graph, TryExitMode);
}  // namespace abcd::source
#endif
