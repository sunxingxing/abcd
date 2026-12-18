// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_DEFINITIONS_H_
#define ABCD_SOURCE_FLOW_DEFINITIONS_H_
#include "flow_liveness.h"
namespace abcd::source {
struct ReachingDefinition {
  FlowPoint point;
  FlowDefinitionId definition;
  auto operator<=>(const ReachingDefinition&) const = default;
};
struct FlowDefinitions {
  // Sorted def-use edges, not a claim that an empty set is an initialized value.
  // External cells and missing entry definitions require separate identity facts.
  std::vector<ReachingDefinition> reads;
};
// Lazy reaching facts for exception staging. The flow and its all-read
// liveness are borrowed from one unchanged projection. A lookup can trigger
// another binding lookup without invalidating an earlier returned range.
class FlowDefinitionQueries {
 public:
  FlowDefinitionQueries(const RecoveryFlow&, const FlowLiveness&, std::span<const LiveBinding>);
  std::span<const ReachingDefinition> At(LiveBinding);
 private:
  const RecoveryFlow& flow_;
  const FlowLiveness& live_;
  std::vector<LiveBinding> queries_;
  std::vector<FlowOptionalId<FlowDefinitionId>> heads_, next_, visited_;
  std::vector<FlowPoint> pending_;
  std::vector<std::vector<ReachingDefinition>> reads_;
};

struct FlowReadCoverage {
  // Every entry-reachable read of the binding observes this static definition,
  // or no value is read. Unreachable competing definitions may conservatively
  // prevent coverage. This does not equate dynamic executions of
  // the definition, authorize effect removal, or prove binding lifetime.
  std::vector<std::uint8_t> definitions;
};
// Summarize observed origins from shared all-read liveness without building
// the potentially dense read/definition relation. A live entry value prevents
// coverage, as does any competing live definition (including undefined init).
[[nodiscard]] std::variant<FlowReadCoverage,TreeStructureError> AnalyzeFlowReadCoverage(
    const RecoveryFlow&,const FlowLiveness&);
// Forward reaching definitions, pruned by the shared incoming liveness facts.
// Definitions commit only on their graph point; throwing paths cannot acquire
// a later successful write. No syntax, spelling or source layout is inspected.
// The liveness input must come from this exact unchanged graph; original
// CFG/SSA revisions alone do not identify a source projection. The preparation
// owner must discard both products when applying a projection delta.
// Extra queries must also seed liveness; returned facts include them before
// same-point writes. They prove possible definitions, not lifetime/initialization.
[[nodiscard]] std::variant<FlowDefinitions,TreeStructureError> AnalyzeFlowDefinitions(
    const RecoveryFlow&,const FlowLiveness&,
    std::span<const LiveBinding> queries = {});
[[nodiscard]] std::variant<FlowDefinitions,TreeStructureError> AnalyzeFlowDefinitions(
    const RecoveryFlow&, const FlowLiveness&, const FlowDefinitionIndex&, std::span<const LiveBinding> queries = {});
}
#endif
