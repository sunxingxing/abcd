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
    std::vector<std::size_t> offsets, cursor, pending;
    budget.Array(offsets, count + 1);
    budget.Array(cursor, count);
    budget.Array(pending, count);
    std::vector<FlowPoint> predecessors, queue;
    budget.Array(predecessors, flow.edges.size());
    budget.Array(queue, count);
    std::vector<std::uint8_t> resolved, conflict;
    budget.Array(resolved, count);
    budget.Array(conflict, count);
    for (const auto& edge : flow.edges) {
      budget.Step();
      RequireTree(edge.from.value < count && edge.to.value < count,
                  TreeStructureError::kTarget);
      ++offsets[edge.to.value + 1];
      ++pending[edge.from.value];
    }
    for (std::size_t i = 0; i < count; ++i) {
      budget.Step();
      offsets[i + 1] += offsets[i];
      cursor[i] = offsets[i];
    }
    for (const auto& edge : flow.edges) {
      budget.Step();
      predecessors[cursor[edge.to.value]++] = edge.from;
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
      for (auto p = offsets[current.value]; p < offsets[current.value + 1];
           ++p) {
        budget.Step();
        const auto before = predecessors[p];
        if (resolved[before.value]) continue;
        const auto next = result.first[current.value];
        auto& candidate = result.first[before.value];
        if (!next || (candidate && candidate != next))
          conflict[before.value] = 1;
        else if (!candidate)
          candidate = next;
        if (--pending[before.value] == 0) {
          resolved[before.value] = 1;
          if (conflict[before.value]) candidate.reset();
          queue[last++] = before;
        }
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
