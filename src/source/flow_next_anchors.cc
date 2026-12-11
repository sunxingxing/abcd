// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "flow_next_anchors.h"

#include <limits>
#include <new>
#include <stdexcept>
namespace abcd::source {
std::variant<FlowNextAnchors, TreeStructureError> AnalyzeFlowNextAnchors(
    const RecoveryFlow& flow, std::span<const ExecutionAnchor> anchors,
    analysis::SemanticBudget limit) {
  try {
    TreeCheckBudget budget(limit);
    const auto count = flow.events.size();
    RequireTree(anchors.size() == count &&
                    count < std::numeric_limits<std::uint32_t>::max(),
                TreeStructureError::kTarget);
    FlowNextAnchors result;
    budget.Array(result.first, count);
    std::vector<std::size_t> offsets, pending;
    budget.Array(pending, count);
    std::vector<FlowPoint> predecessors, queue;
    budget.Array(queue, count);
    std::vector<std::uint8_t> resolved, conflict;
    budget.Array(resolved, count);
    budget.Array(conflict, count);
    for (const auto& edge : flow.edges) {
      budget.Step();
      if (!edge.active) continue;
      RequireTree(edge.from.value < count && edge.to.value < count, TreeStructureError::kTarget);
      ++pending[edge.from.value];
    }
    const bool linked = [&] {
      std::size_t covered = 0;
      for (std::size_t node = 0; node < count; ++node) {
        budget.Step();
        for (auto edge = flow.events[node].incoming; edge;) {
          budget.Step();
          if (*edge >= flow.edges.size()) return false;
          const auto& arc = flow.edges[*edge];
          if (!arc.active || arc.to.value != node || (arc.incoming && *arc.incoming >= *edge))
            return false;
          ++covered;
          edge = arc.incoming;
        }
      }
      return covered == flow.ActiveEdgeCount();
    }();
    // Edge-only fixtures and adapters can omit the incoming links. The
    // ordinary RecoveryFlow already owns the complete linked index.
    if (!linked) {
      budget.Array(offsets, count + 1);
      budget.Array(predecessors, flow.ActiveEdgeCount());
      for (const auto& edge : flow.edges) {
        budget.Step();
        if (edge.active) ++offsets[edge.to.value + 1];
      }
      for (std::size_t i = 1; i <= count; ++i) { budget.Step(); offsets[i] += offsets[i - 1]; }
      for (const auto& edge : flow.edges) {
        budget.Step();
        if (edge.active) predecessors[offsets[edge.to.value]++] = edge.from;
      }
      for (std::size_t i = count; i; --i) { budget.Step(); offsets[i] = offsets[i - 1]; }
      offsets[0] = 0;
    }
    std::size_t first = 0, last = 0;
    for (std::size_t i = 0; i < count; ++i) {
      budget.Step();
      RequireTree(anchors[i] == ExecutionAnchor::kNone ||
                      anchors[i] == ExecutionAnchor::kRequired,
                  TreeStructureError::kTarget);
      if (anchors[i] == ExecutionAnchor::kRequired || pending[i] == 0) {
        resolved[i] = 1;
        if (anchors[i] == ExecutionAnchor::kRequired)
          result.first[i] = FlowPoint{static_cast<std::uint32_t>(i)};
        queue[last++] = FlowPoint{static_cast<std::uint32_t>(i)};
      }
    }
    while (first != last) {
      budget.Step();
      const auto current = queue[first++];
      const auto visit = [&](FlowPoint before) {
        budget.Step();
        if (resolved[before.value]) return;
        const auto next = result.first[current.value];
        auto& candidate = result.first[before.value];
        if (!next || (candidate && candidate != next)) conflict[before.value] = 1;
        else if (!candidate) candidate = next;
        if (--pending[before.value] == 0) {
          resolved[before.value] = 1;
          if (conflict[before.value]) candidate.reset();
          queue[last++] = before;
        }
      };
      if (linked) {
        for (auto p = flow.events[current.value].incoming; p; p = flow.edges[*p].incoming)
          visit(flow.edges[*p].from);
      } else {
        for (auto p = offsets[current.value]; p < offsets[current.value + 1]; ++p)
          visit(predecessors[p]);
      }
    }
    // Unresolved dependency cycles can diverge forever even when they have
    // exits. Do not confuse a reachable anchor with inevitable execution.
    for (std::size_t i = 0; i < count; ++i) {
      budget.Step();
      if (!resolved[i]) result.first[i].reset();
    }
    result.allocated_bytes = budget.Bytes();
    result.work = budget.Work();
    return result;
  } catch (TreeStructureError error) {
    return error;
  } catch (const std::bad_alloc&) {
    return TreeStructureError::kResourceLimit;
  } catch (const std::length_error&) {
    return TreeStructureError::kResourceLimit;
  }
}
}  // namespace abcd::source
