// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLOSE_STAGE_ROUTES_H_
#define ABCD_SOURCE_CLOSE_STAGE_ROUTES_H_

#include "completion_ports.h"
#include "exception_forwarding.h"
#include <memory_resource>
#include <span>

namespace abcd::source {
// A retained handler's rethrow starts a fresh close action. Earlier closed
// iterators can give the same action distinct qualified states. Compare every
// hidden transition up to the first retained handler, where the catch slots
// are committed. The rest of that handler still owns its original control.
inline std::pmr::vector<std::optional<std::uint32_t>> MatchCloseStageRoutes(
    const CompletionPorts& ports, const ProtocolForwarding& forwarding,
    std::span<const std::uint8_t> placed, std::pmr::memory_resource& memory) {
  std::pmr::vector<std::optional<std::uint32_t>> matches(&memory);
  const auto arcs = std::span{ports.transitions};
  // Topological order ensures each unplaced state has one consistent
  // counterpart before comparing its outgoing edges, even at shared tails.
  for (const auto id : ports.order) {
    if (id >= ports.ordinary_qualified_count || placed[id]) continue;
    const auto& state = ports.qualified[id];
    const auto* entry = std::get_if<CompletionEntryIndex>(&state.position);
    if (!entry) {
      // A route coming from a retained handler needs its own placed root.
      // It cannot borrow a continuation matched via some other predecessor.
      for (const auto& arc : arcs.subspan(state.first, state.count)) {
        if (!arc.next || placed[*arc.next]) continue;
        const auto* next = std::get_if<CompletionEntryIndex>(&ports.qualified[*arc.next].position);
        if (next && (!ports.roots[next->value] || !placed[*ports.roots[next->value]])) return {};
      }
      continue;
    }
    const auto root = ports.roots[entry->value];
    if (root && placed[*root]) {
      if (matches.empty()) matches.resize(ports.ordinary_qualified_count);
      if (matches[id] && matches[id] != root) return {};
      matches[id] = root;
    }
    if (matches.empty() || !matches[id]) return {};
    const auto& action = ports.qualified[*matches[id]];
    if (state.position != action.position || state.executes != action.executes ||
        state.count != action.count) return {};
    for (std::uint32_t i = 0; i < state.count; ++i) {
      const auto& a = arcs[state.first + i];
      const auto& b = arcs[action.first + i];
      if (a.origin != b.origin) return {};
      if (a.next == b.next) continue;
      if (!a.next || !b.next) return {};
      const auto& next = ports.qualified[*a.next];
      if (next.position != ports.qualified[*b.next].position) return {};
      if (const auto* block = std::get_if<analysis::WorkBlockId>(&next.position)) {
        if (!forwarding.blocks.empty() && forwarding.blocks[block->value]) return {};
        continue;
      }
      if (placed[*a.next] || !placed[*b.next]) return {};
      auto& match = matches[*a.next];
      if (match && match != b.next) return {};
      match = b.next;
    }
  }
  return matches;
}
}  // namespace abcd::source
#endif
