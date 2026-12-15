// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLOSE_LOOP_BODY_H_
#define ABCD_SOURCE_CLOSE_LOOP_BODY_H_
#include "close_completion.h"
#include "abcd/analysis/dominators.h"
namespace abcd::source {
struct ExceptionForwarding;
// Borrowed, method-owned indexes. The owner holds their charge and lifetime;
// verification constructs them again from the original flow.
struct CloseBodyPort {
  IteratorProtocolId protocol;
  analysis::CompletionEdge edge;
  auto operator<=>(const CloseBodyPort&) const = default;
};
struct CloseCatchExit {
  CloseBodyPort entry;
  analysis::ExceptionNodeId target;
  auto operator<=>(const CloseCatchExit&) const = default;
};
struct CloseBodyMember {
  IteratorProtocolId protocol;
  analysis::ExceptionNodeId node;
  auto operator<=>(const CloseBodyMember&) const = default;
};
struct ClosedBodyLanding {
  IteratorProtocolId protocol;
  std::uint32_t begin, end;
  auto operator<=>(const ClosedBodyLanding&) const = default;
};
struct CloseBodyIndex {
  const analysis::ExceptionFlow* flow;
  std::span<const std::optional<analysis::ExceptionNodeId>> before, commit;
  const analysis::DominatorTree* dominance;
  // Other close copies are certified event forests, never ordinary body ops.
  // Ports retain ORIGINAL edge identity. Empty spans preserve the old proof.
  std::span<const CloseBodyPort> ports;
  std::span<const CloseBodyMember> members;
  const CompletionPorts* completion_ports = nullptr;
  analysis::CompletionReplay replay=analysis::CompletionReplay::kAwaits;
  // Every node of any certified close copy, sorted. Implementation code of an
  // enclosing close may read a slot this close restores; the source has neither.
  std::span<const analysis::ExceptionNodeId> member_nodes = {};
  const ExceptionForwarding* forwarding = nullptr;
  std::span<const analysis::ValueId> canonical = {};
  const MixedIteratorAdvance* mixed_advance = nullptr;
  std::span<const ClosedBodyLanding> closed_landings{};
  std::span<const CloseCatchExit> catch_exits{};
};
// No language effect, catch entry, or explicit completion at this phase.
[[nodiscard]] bool IsInertCloseEvent(const analysis::ExceptionFlow&, analysis::ExceptionNodeId);
// Inert event with one ordinary successor. Register reads and writes remain
// subject to the caller's transport proof.
[[nodiscard]] bool IsCloseTransport(const analysis::ExceptionFlow&, analysis::ExceptionNodeId);
// Original control only; source ranges are checked AFTER the body is derived.
// Return protection stays close code; only the body wrapper receives this role.
[[nodiscard]] std::variant<CloseProtectedRange, CloseCompletionFailure> ProveCloseLoopBody(
    const analysis::ExceptionFlow&, const ExceptionPlan&, const DerivedClose&,
    analysis::TryId, bool reverse,
    const CloseBodyIndex* index = nullptr);
}
#endif
