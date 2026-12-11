// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_LOOP_STEP_PLACEMENT_H_
#define ABCD_SOURCE_LOOP_STEP_PLACEMENT_H_

#include "evaluation_aliases.h"
#include "exception_copy_emission.h"
#include "loop_step_stages.h"
#include "abcd/analysis/dominators.h"
#include "../analysis/value_flow.h"
#include <algorithm>
#include <memory_resource>
#include <stdexcept>

namespace abcd::source {
struct LoopStepSite {
  std::uint32_t loop;
  ThrowCopies placement;
  CatchSlotId slot;
  analysis::ValueOperand source;
  std::optional<ControlId> close;
};
struct LoopStepSetup {
  analysis::WorkBlockId header, handler;
  analysis::OpId acquisition;
  std::span<const StageAssignment> assignments;
  std::uint32_t first;
  LoopStepSave kind = LoopStepSave::kStage;
};

// A value available before acquisition can retain its identical setup save.
// Loop-header phis instead refresh after ordinary copies on each repeat edge.
// Every original entry must agree with the setup save before a demand is owned.
template<class Quota, class Setup, class Normalize, class Eligible>
LoopStepStages PlaceLoopStepStages(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
    const PhiCopies& phis,
    std::span<const PhiBundle* const> bundles, const analysis::DominatorTree& dominators,
    std::span<LoopStepSite> sites,
    Setup setup, Normalize normalize, Eligible eligible, Quota& quota) {
  using namespace analysis;
  LoopStepStages result;
  if (sites.empty()) return result;
  std::sort(sites.begin(), sites.end(), [&](const auto& a, const auto& b) {
    quota.Step(); return std::pair{a.loop, a.slot} < std::pair{b.loop, b.slot};
  });
  std::pmr::vector<std::optional<EdgeId>> first(graph.blocks.size(), {}, &quota.memory),
      next(graph.edges.size(), {}, &quota.memory);
  for (std::uint32_t i = 0; i < graph.edges.size(); ++i) {
    quota.Step(); const auto target = graph.edges[i].target.value;
    next[i] = first[target]; first[target] = EdgeId{i};
  }
  struct PendingSlot { LoopStepSlot proof; std::uint32_t index = 0; };
  std::pmr::vector<LoopStepSlot> slots(&quota.memory);
  std::pmr::vector<PendingSlot> pending(&quota.memory);
  std::pmr::vector<LoopStepDemand> demands(&quota.memory);
  std::pmr::vector<EdgeId> repeats(&quota.memory);
  std::pmr::vector<std::pair<CatchSlotId, std::uint32_t>> setup_slots(&quota.memory);
  std::pmr::vector<std::uint32_t> contributions(&quota.memory);
  for (std::size_t begin = 0; begin < sites.size();) {
    quota.Step(); const auto loop = sites[begin].loop;
    auto end = begin + 1;
    while (end < sites.size() && sites[end].loop == loop) { quota.Step(); ++end; }
    const auto group = sites.subspan(begin, end - begin);
    begin = end;
    const auto saved = setup(loop);
    if (!saved) continue;
    setup_slots.clear();
    for (std::uint32_t a = 0; a < saved->assignments.size(); ++a) {
      quota.Step(); setup_slots.push_back({saved->assignments[a].slot, a});
    }
    std::sort(setup_slots.begin(), setup_slots.end(), [&](const auto& a, const auto& b) {
      quota.Step(); return a.first < b.first;
    });
    pending.clear(); repeats.clear();
    bool valid = true;
    const LoopStepSite* previous = nullptr;
    const auto& acquisition = graph.ops[saved->acquisition.value];
    std::size_t repeated = 0;
    for (auto& site : group) {
      quota.Step();
      if (site.placement.handler != saved->handler) { valid = false; break; }
      // This exceptional use can preserve the header phi through a retained
      // copy. Compare only the exact input available to this activation.
      if (const auto* snapshot = std::get_if<ValueId>(&site.source)) {
        const auto input = CatchSnapshotInputAt(graph, evaluation, *snapshot, saved->header, 0, dominators);
        const auto* phi = input ? std::get_if<PhiDefinition>(&graph.values[input->value].origin) : nullptr;
        if (phi && phi->block == saved->header) {
          const auto& action = graph.ops[site.placement.operation.value];
          if (ValueAvailableAt(graph, dominators, *snapshot, action.block, action.order)) site.source = *input;
        }
      }
      if (previous && previous->slot == site.slot) {
        if (!SameStageOperand(previous->source, site.source)) { valid = false; break; }
        continue;
      }
      previous = &site;
      const auto at = std::lower_bound(setup_slots.begin(), setup_slots.end(), site.slot,
          [&](const auto& row, auto slot) { quota.Step(); return row.first < slot; });
      if (at == setup_slots.end() || at->first != site.slot) { valid = false; break; }
      const auto* value = std::get_if<ValueId>(&site.source);
      const auto* phi = value ? std::get_if<PhiDefinition>(&graph.values[value->value].origin) : nullptr;
      const bool refresh = phi && phi->block == saved->header;
      if (!refresh && (!SameStageOperand(site.source, normalize(saved->assignments[at->second].source)) ||
          (value && !ValueAvailableAt(graph, dominators, *value, acquisition.block, acquisition.order)))) {
        valid = false;
        break;
      }
      repeated += refresh;
      pending.push_back({{site.slot, refresh ? std::optional{*value} : std::nullopt,
          saved->first + at->second, saved->kind}});
    }
    bool entry = false;
    const auto header = saved->header;
    for (auto edge = first[header.value]; valid && edge; edge = next[edge->value]) {
      quota.Step(); const auto& original = graph.edges[edge->value];
      const auto* bundle = bundles[edge->value];
      if ((repeated && !bundle) || original.kind == FlowEdgeKind::kException || !eligible(*edge)) {
        valid = false;
        break;
      }
      if (dominators.Dominates({header.value}, {original.source.value})) { repeats.push_back(*edge); continue; }
      entry = true;
      if (!repeated) continue;
      contributions.clear();
      for (std::uint32_t j = 0; j < bundle->count; ++j) {
        quota.Step(); contributions.push_back(bundle->first + j);
      }
      std::sort(contributions.begin(), contributions.end(), [&](auto a, auto b) {
        quota.Step(); return phis.copies[a].destination < phis.copies[b].destination;
      });
      for (const auto& row : pending) {
        quota.Step();
        const auto& slot = row.proof;
        if (!slot.repeat_value) continue;
        const auto at = std::lower_bound(contributions.begin(), contributions.end(), *slot.repeat_value,
            [&](auto row, auto value) { quota.Step(); return phis.copies[row].destination < value; });
        if (at == contributions.end() || phis.copies[*at].destination != *slot.repeat_value) {
          valid = false;
          break;
        }
        const auto initial = normalize(saved->assignments[slot.setup_assignment - saved->first].source);
        const auto incoming = normalize(phis.copies[*at].source);
        if (SameStageOperand(initial, incoming)) continue;
        // The acquisition save must execute again on any new input
        // activation that reaches this original entry edge.
        const auto* snapshot = std::get_if<ValueId>(&initial);
        const auto input = snapshot && dominators.Dominates({acquisition.block.value}, {original.source.value})
            ? CatchSnapshotInputAt(graph, evaluation, *snapshot, acquisition.block, acquisition.order,
                                  dominators, SnapshotRead::kCurrent) : std::nullopt;
        if (!input || !SameStageOperand(normalize(*input), incoming)) {
          valid = false;
          break;
        }
      }
    }
    if (!valid || !entry || repeats.empty()) continue;
    if (pending.size() > UINT32_MAX - slots.size()) throw std::length_error("loop step slots");
    const auto first_slot = static_cast<std::uint32_t>(slots.size());
    // Each edge stores only the contiguous prefix of slots it refreshes.
    for (const bool refresh : {true, false}) for (auto& row : pending) {
      quota.Step(); if (row.proof.repeat_value.has_value() != refresh) continue;
      row.index = static_cast<std::uint32_t>(slots.size());
      slots.push_back(row.proof);
    }
    if (const auto count = static_cast<std::uint32_t>(repeated)) {
      if (result.edges.empty()) quota.Array(result.edges, graph.edges.size());
      for (const auto edge : repeats) {
        quota.Step(); quota.Require(!result.edges[edge.value].count);
        if (count > UINT32_MAX - result.assignment_count) throw std::length_error("loop step assignments");
        result.edges[edge.value] = {first_slot, count, result.assignment_count};
        result.assignment_count += count;
      }
    }
    std::size_t slot = 0;
    for (const auto& site : group) {
      quota.Step(); if (pending[slot].proof.slot != site.slot) ++slot;
      demands.push_back({site.placement, pending[slot].index, site.close});
    }
  }
  quota.Array(result.slots, slots.size()); std::copy(slots.begin(), slots.end(), result.slots.begin());
  quota.Array(result.demands, demands.size()); std::copy(demands.begin(), demands.end(), result.demands.begin());
  return result;
}
}  // namespace abcd::source
#endif
