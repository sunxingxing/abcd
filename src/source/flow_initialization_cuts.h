// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_INITIALIZATION_CUTS_H_
#define ABCD_SOURCE_FLOW_INITIALIZATION_CUTS_H_
#include "flow_dominance.h"
namespace abcd::source {
enum class InitializationCensus { kNone, kReachableIncoming };
struct FlowInitializationCertificates {
  // Populated only when the certificate proof already walks the edge arena.
  // Transfer to the value-state solver after any block contraction queries.
  std::vector<SoleFlowEdge> incoming;
  std::vector<std::uint8_t> clear;
};
// A sufficient gen/kill certificate on the SAME immutable completion/unit
// graph. Absence requests full must solving, never rejects source recovery.
// No graph per variable, scope-ancestor walk per edge, or plan mutation.
[[nodiscard]] std::variant<FlowInitializationCertificates,TreeStructureError> FindFlowInitializationCertificates(
    const RecoveryFlow&,const FlowDominance&,std::span<const std::optional<FlowPoint>>,
    InitializationCensus = InitializationCensus::kNone, FlowInitializationBuffers* = nullptr);
}
#endif
