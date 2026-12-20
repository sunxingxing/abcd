// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "live_binding_boundaries.h"
#include "../phase_arena.h"
#include "flow_definition_index.h"
#include <algorithm>
#include <vector>
#include <stdexcept>
namespace abcd::source {
LiveBindingBoundaries CollectLiveBindingBoundaries(const RecoveryFlow& flow, const FlowLiveness& live) {
  LiveBindingBoundaries result{flow, live, {}};
  result.external.resize(flow.bindings.size());
  for (const auto fact : live.live_in) {
    if (fact.point == flow.entry || flow.ResetsBinding(fact.binding, fact.point))
      result.external[fact.binding.value] = 1;
  }
  for (const auto fact : live.unavailable) result.external[fact.binding.value] = 1;
  return result;
}

std::variant<FlowReadCoverage,TreeStructureError> AnalyzeFlowReadCoverage(
    const RecoveryFlow& flow,const FlowLiveness& live) {
  try {
    return AnalyzeFlowReadCoverage(CollectLiveBindingBoundaries(flow, live));
  } catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}

std::variant<FlowReadCoverage,TreeStructureError> AnalyzeFlowReadCoverage(
    const LiveBindingBoundaries& boundaries) {
  const auto& flow = boundaries.flow;
  const auto& live = boundaries.live;
  try {
    FlowReadCoverage result;
    // No observed definition, exactly one, or multiple. The live bit
    // identifies the unique definition without storing its index again.
    PhaseArena memory;
    std::pmr::vector<std::uint8_t> observed(flow.bindings.size(), &memory);
    result.definitions.resize(flow.definitions.size());
    for (std::size_t i = 0; i < flow.definitions.size(); ++i) {
      if (!live.live_definitions[i]) continue;
      auto& count = observed[flow.definitions[i].binding.value];
      if (count < 2) ++count;
    }
    for (std::size_t i = 0; i < flow.definitions.size(); ++i) {
      const auto b = flow.definitions[i].binding.value;
      result.definitions[i] = !boundaries.external[b] &&
          (!observed[b] || (observed[b] == 1 && live.live_definitions[i]));
    }
    return result;
  } catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
namespace {
std::vector<LiveBinding> CheckedQueries(const RecoveryFlow& flow, const FlowLiveness& live,
                                        std::span<const LiveBinding> queries) {
  std::vector<LiveBinding> result(queries.begin(), queries.end());
  std::sort(result.begin(), result.end());
  for (auto query : result) {
    RequireTree(query.point.value < flow.events.size() && query.binding.value < flow.bindings.size() &&
                live.live_in.Contains(query), TreeStructureError::kOwnership);
  }
  return result;
}

template<class Alloc, class PendingAlloc>
void PropagateDefinition(const RecoveryFlow& flow, const LiveBindingView& facts,
    std::span<const LiveBinding> observed, const FlowDefinitionIndex* batches, FlowDefinitionId id,
    std::vector<FlowOptionalId<FlowDefinitionId>, Alloc>& visited, std::vector<FlowPoint, PendingAlloc>& pending,
    std::vector<ReachingDefinition>& reads) {
  const auto query_less = [](LiveBinding a, LiveBinding b) { return a < b; };
  if (visited.empty()) visited.resize(flow.events.size());
  const auto& definition = flow.definitions[id.value];
  const auto binding = definition.binding;
  const auto transfer_binding = flow.TransferForBinding(binding);
  const auto propagate = [&](const auto& event) {
    for (auto edge = event.outgoing; edge; edge = flow.edges[*edge].outgoing) {
      const auto& transfer = flow.edges[*edge];
      auto& stamp = visited[transfer.to.value];
      if (stamp == id || transfer_binding(transfer) == FlowUnitTransfer::kEnded)
        continue;
      // Liveness is fixed per destination, but an ended edge must not
      // hide a later incoming edge that still carries the binding.
      stamp = id;
      if (facts.Find({transfer.to, binding}, query_less))
        pending.push_back(transfer.to);
    }
  };
  propagate(flow.events[definition.point.value]);
  while (!pending.empty()) {
    const auto point = pending.back();
    pending.pop_back();
    const auto& event = flow.events[point.value];
    // Reads see incoming state, including on a backedge to the write.
    if (event.read == binding || (!observed.empty() &&
        std::binary_search(observed.begin(), observed.end(), LiveBinding{point,binding}, query_less)))
      reads.push_back({point,id});
    const auto write = batches ? FlowOptionalId<FlowDefinitionId>{batches->Find(point,binding)}
                               : event.definition;
    if (!write || flow.definitions[write->value].binding != binding) propagate(event);
  }
}
}  // namespace

FlowDefinitionQueries::FlowDefinitionQueries(const RecoveryFlow& flow, const FlowLiveness& live,
    std::span<const LiveBinding> queries)
    : flow_(flow), live_(live), queries_(CheckedQueries(flow, live, queries)),
      heads_(flow.bindings.size()), next_(flow.definitions.size()), reads_(flow.bindings.size()) {
  for (std::size_t i = 0; i < flow.definitions.size(); ++i) {
    if (!live.live_definitions[i]) continue;
    const auto b = flow.definitions[i].binding.value;
    RequireTree(b < heads_.size(), TreeStructureError::kOwnership);
    next_[i] = heads_[b];
    heads_[b] = FlowDefinitionId{static_cast<std::uint32_t>(i)};
  }
}

std::span<const ReachingDefinition> FlowDefinitionQueries::At(LiveBinding query) {
  const auto b = query.binding.value;
  RequireTree(b < heads_.size(), TreeStructureError::kOwnership);
  auto& rows = reads_[b];
  // Each write propagates only its own binding. Exhaust the list exactly
  // once, including when the requested binding has no reaching write.
  if (auto& head = heads_[b]) {
    const auto facts = live_.live_in.View();
    while (head) {
      const auto id = *head;
      PropagateDefinition(flow_, facts, queries_, nullptr, id, visited_, pending_, rows);
      head = next_[id.value];
    }
    std::sort(rows.begin(), rows.end());
  }
  return std::ranges::equal_range(rows, query.point, {}, &ReachingDefinition::point);
}

static std::variant<FlowDefinitions,TreeStructureError> SolveDefinitions(
    const RecoveryFlow& flow,const FlowLiveness& live,
    std::span<const LiveBinding> queries, const FlowDefinitionIndex* batches) {
  using Error=TreeStructureError;
  try {
    FlowDefinitions result;
    const auto observed = CheckedQueries(flow, live, queries);
    const auto facts = live.live_in.View();
    // Each definition propagates independently until another write kills
    // its binding. Drain one worklist at a time so a single point-indexed
    // stamp replaces the set of all (point, definition) pairs.
    PhaseArena memory;
    std::pmr::vector<FlowOptionalId<FlowDefinitionId>> visited{&memory};
    std::pmr::vector<FlowPoint> pending{&memory};
    for (std::size_t i = 0; i < flow.definitions.size(); ++i) {
      if (!live.live_definitions[i]) continue;
      PropagateDefinition(flow, facts, observed, batches, {static_cast<std::uint32_t>(i)},
                          visited, pending, result.reads);
    }
    std::sort(result.reads.begin(),result.reads.end());
    return result;
  } catch(Error error){return error;}catch(const std::bad_alloc&){return Error::kResourceLimit;}
  catch(const std::length_error&){return Error::kResourceLimit;}
}
std::variant<FlowDefinitions,TreeStructureError> AnalyzeFlowDefinitions(
    const RecoveryFlow& flow,const FlowLiveness& live,
    std::span<const LiveBinding> queries) {
  return SolveDefinitions(flow,live,queries,nullptr);
}
std::variant<FlowDefinitions,TreeStructureError> AnalyzeFlowDefinitions(
    const RecoveryFlow& flow,const FlowLiveness& live,const FlowDefinitionIndex& batches,std::span<const LiveBinding> queries) {
  return SolveDefinitions(flow,live,queries,&batches);
}

}
