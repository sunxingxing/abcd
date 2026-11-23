#ifndef ABCD_SOURCE_LOOP_STEP_PLACEMENT_H_
#define ABCD_SOURCE_LOOP_STEP_PLACEMENT_H_

#include "exception_copy_emission.h"
#include "loop_step_stages.h"
#include "abcd/analysis/dominators.h"
#include <algorithm>
#include <memory_resource>
#include <stdexcept>

namespace abcd::source {
struct LoopStepSite {
  std::uint32_t loop;
  ThrowCopies placement;
  CatchSlotId slot;
  analysis::ValueId phi;
};
struct LoopStepSetup {
  analysis::WorkBlockId header, handler;
  std::uint32_t first, count;
};

// For each native step, the catch observes the loop-header phi. Outside
// entries agree with the setup save. Backedges refresh after their ordinary
// parallel copies, including each distinct continue and split edge.
template<class Quota, class Setup, class Normalize, class Eligible>
LoopStepStages PlaceLoopStepStages(const analysis::ValueProgram& graph, const PhiCopies& phis,
    std::span<const PhiBundle* const> bundles, const analysis::DominatorTree& dominators,
    std::span<const StageAssignment> initial, std::span<LoopStepSite> sites,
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
  std::pmr::vector<LoopStepSlot> slots(&quota.memory), pending(&quota.memory);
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
    for (auto a = saved->first; a < saved->first + saved->count; ++a) {
      quota.Step(); setup_slots.push_back({initial[a].slot, a});
    }
    std::sort(setup_slots.begin(), setup_slots.end(), [&](const auto& a, const auto& b) {
      quota.Step(); return a.first < b.first;
    });
    pending.clear(); repeats.clear();
    bool valid = true;
    for (const auto& site : group) {
      quota.Step();
      if (site.placement.handler != saved->handler) { valid = false; break; }
      if (!pending.empty() && pending.back().slot == site.slot) {
        if (pending.back().phi != site.phi) { valid = false; break; }
        continue;
      }
      const auto at = std::lower_bound(setup_slots.begin(), setup_slots.end(), site.slot,
          [&](const auto& row, auto slot) { quota.Step(); return row.first < slot; });
      if (at == setup_slots.end() || at->first != site.slot) { valid = false; break; }
      pending.push_back({site.slot, site.phi, at->second});
    }
    bool entry = false;
    const auto header = saved->header;
    for (auto edge = first[header.value]; valid && edge; edge = next[edge->value]) {
      quota.Step(); const auto& original = graph.edges[edge->value];
      const auto* bundle = bundles[edge->value];
      if (!bundle || original.kind == FlowEdgeKind::kException || !eligible(*edge)) { valid = false; break; }
      if (dominators.Dominates({header.value}, {original.source.value})) { repeats.push_back(*edge); continue; }
      entry = true;
      contributions.clear();
      for (std::uint32_t j = 0; j < bundle->count; ++j) {
        quota.Step(); contributions.push_back(bundle->first + j);
      }
      std::sort(contributions.begin(), contributions.end(), [&](auto a, auto b) {
        quota.Step(); return phis.copies[a].destination < phis.copies[b].destination;
      });
      for (const auto& slot : pending) {
        quota.Step();
        const auto at = std::lower_bound(contributions.begin(), contributions.end(), slot.phi,
            [&](auto row, auto value) { quota.Step(); return phis.copies[row].destination < value; });
        if (at == contributions.end() || phis.copies[*at].destination != slot.phi ||
            !SameStageOperand(normalize(phis.copies[*at].source), normalize(initial[slot.setup_assignment].source))) {
          valid = false;
          break;
        }
      }
    }
    if (!valid || !entry || repeats.empty()) continue;
    if (result.edges.empty()) quota.Array(result.edges, graph.edges.size());
    if (pending.size() > UINT32_MAX - slots.size()) throw std::length_error("loop step slots");
    const auto first_slot = static_cast<std::uint32_t>(slots.size());
    const auto count = static_cast<std::uint32_t>(pending.size());
    quota.Step(count); slots.insert(slots.end(), pending.begin(), pending.end());
    for (const auto edge : repeats) {
      quota.Step(); quota.Require(!result.edges[edge.value].count);
      if (count > UINT32_MAX - result.assignment_count) throw std::length_error("loop step assignments");
      result.edges[edge.value] = {first_slot, count, result.assignment_count};
      result.assignment_count += count;
    }
    std::size_t slot = first_slot;
    for (const auto& site : group) {
      quota.Step(); if (slots[slot].slot != site.slot) ++slot;
      demands.push_back({site.placement, static_cast<std::uint32_t>(slot)});
    }
  }
  quota.Array(result.slots, slots.size()); std::copy(slots.begin(), slots.end(), result.slots.begin());
  quota.Array(result.demands, demands.size()); std::copy(demands.begin(), demands.end(), result.demands.begin());
  return result;
}
}  // namespace abcd::source
#endif
