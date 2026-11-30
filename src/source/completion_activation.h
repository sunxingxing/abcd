#ifndef ABCD_SOURCE_COMPLETION_ACTIVATION_H_
#define ABCD_SOURCE_COMPLETION_ACTIVATION_H_

#include <algorithm>
#include <bit>

#include "completion_ports.h"

namespace abcd::source {
// The caller validates the original normal exit and sorts close entries by
// original edge. A nested ordinary try can exit through scope cleanup before
// entering an abrupt close. Follow its unambiguous original normal flow.
// This activates a query. Intervening code and its effects remain ordinary.
template <class Step>
bool ActivatesAbruptClose(const analysis::ValueProgram& graph, analysis::EdgeId edge,
    std::span<const CompletionPortEntry> entries, Step step) {
  using namespace analysis;
  if (entries.empty()) return false;
  for (std::size_t visited = 0; visited < graph.blocks.size(); ++visited) {
    step(1 + std::bit_width(entries.size()));
    const auto& raw = graph.edges[edge.value];
    if (raw.kind != FlowEdgeKind::kTaken && raw.kind != FlowEdgeKind::kFallthrough) return false;
    const CompletionEdge key{graph.phases[raw.source.value].input, raw.successor};
    const auto found = std::lower_bound(entries.begin(), entries.end(), key,
        [](const auto& entry, CompletionEdge original) { return entry.original.edge < original; });
    if (found != entries.end() && found->original.edge == key) {
      const auto completion = found->original.pending.kind;
      return completion == PendingCompletionKind::kReturn || completion == PendingCompletionKind::kBreak ||
          completion == PendingCompletionKind::kContinue;
    }
    const auto& target = graph.blocks[raw.target.value];
    if (target.edge_count != 1) return false;
    edge = target.first_edge;
  }
  return false;
}
}  // namespace abcd::source
#endif
