// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_READ_VERSIONS_H_
#define ABCD_SOURCE_FLOW_READ_VERSIONS_H_

#include <memory>
#include "flow_dominance.h"
#include "recovery_scratch.h"

namespace abcd::source {
// Dominance in the graph of incoming binding values. A value-changing write or a
// lifetime reset starts a new path at the root, even inside a cycle. A read
// dominating another read here sees the same dynamic binding version on
// every path. Ordinary execution dominance alone cannot prove that property.
// With cycle information, follow current-value copies between bindings.
// This changes the predecessor relation: compare only common nonrepeating
// ancestors, never ordinary dominance through a copy from a prior iteration.
class FlowReadVersions {
 public:
  FlowReadVersions(const RecoveryFlow& flow, const FlowLiveness& live,
      std::span<const std::uint8_t> bindings, std::span<const std::uint8_t> cyclic = {}) {
    using namespace analysis;
    using Error = TreeStructureError;
    RequireTree(cyclic.empty() || cyclic.size() == flow.events.size(), Error::kOwnership);
    std::size_t count = 0;
    for (const auto fact : live.live_in) {
      count += bindings[fact.binding.value] && live.reachable[fact.point.value];
    }
    RequireTree(count < UINT32_MAX - 1, Error::kResourceLimit);
    facts_.resize(count);
    std::size_t used = 0;
    for (const auto fact : live.live_in) {
      if (bindings[fact.binding.value] && live.reachable[fact.point.value]) facts_[used++] = fact;
    }
    Build(flow, live, cyclic);
  }

  FlowReadVersions(const RecoveryFlow& flow, const FlowLiveness& live,
                   SymbolId binding, std::span<const FlowPoint> points) {
    facts_.reserve(points.size());
    for (auto point : points) facts_.push_back({point, binding});
    Build(flow, live, {});
  }

 private:
  void Build(const RecoveryFlow& flow, const FlowLiveness& live, std::span<const std::uint8_t> cyclic) {
    using namespace analysis;
    using Error = TreeStructureError;
    const auto count = facts_.size();
    RequireTree(count < UINT32_MAX - 1, Error::kResourceLimit);
    auto& memory = *std::pmr::new_delete_resource();
    std::pmr::vector<std::pair<BlockId, BlockId>> edges(&memory);
    for (std::uint32_t i = 0; i < facts_.size(); ++i) {
      const auto [point, binding] = facts_[i];
      const BlockId destination{i + 1};
      bool root = point == flow.entry;
      for (auto edge = flow.events[point.value].incoming; edge; edge = flow.edges[*edge].incoming) {
        const auto& arc = flow.edges[*edge];
        if (!live.reachable[arc.from.value]) continue;
        const auto write = flow.events[arc.from.value].definition;
        const auto* definition = write ? &flow.definitions[write->value] : nullptr;
        // A direct assignment of the current private value preserves the
        // version at commit. A captured iteration input may be older.
        const bool writes = definition && definition->binding == binding;
        const bool copy = writes && (definition->kind == FlowDefinitionKind::kAssignment ||
            (!cyclic.empty() && definition->kind == FlowDefinitionKind::kInitializer)) &&
            definition->copy && !definition->input &&
            (*definition->copy == binding || (!cyclic.empty() &&
              !flow.bindings[definition->copy->value].MayBeChangedByUserCode())) &&
            !flow.bindings[binding.value].MayBeChangedByUserCode();
        const auto& event = flow.events[arc.from.value];
        // A binding visible outside this frame can change without a local write.
        const bool exposed = flow.bindings[binding.value].MayBeChangedByUserCode() &&
            (arc.completion != FlowCompletion::kNormal || event.kind == FlowEventKind::kSuspend ||
             event.kind == FlowEventKind::kConcurrentNotification || event.MayInvokeUserCode(arc.completion) ||
             (event.effects && (ObservesCurrentEnvironment(event.effects->normal) ||
                 HasLanguageEffect(event.effects->normal, LanguageEffect::kConcurrentNotification))));
        if (exposed || flow.TransferBinding(binding, arc) != FlowUnitTransfer::kPreserved ||
            (writes && !copy)) {
          root = true;
          continue;
        }
        if (const auto from = Find({arc.from, copy ? *definition->copy : binding})) edges.push_back({*from, destination});
        else root = true;
      }
      if (root) edges.push_back({BlockId{}, destination});
    }
    RequireTree(edges.size() < UINT32_MAX, Error::kResourceLimit);
    std::sort(edges.begin(), edges.end(), [&](const auto& a, const auto& b) { return a < b; });
    std::pmr::vector<std::uint32_t> offsets(count + 2, 0, &memory);
    std::uint32_t at = 0;
    for (std::uint32_t i = 0; i <= count; ++i) {
      offsets[i] = at;
      while (at < edges.size() && edges[at].first.value == i) {
        ++at;
      }
    }
    offsets.back() = at;

    auto built = BuildGroupedArcDominators(offsets, edges, BlockId{});
    if (const auto* error = std::get_if<DominatorError>(&built))
      throw *error == DominatorError::kResourceLimit ? Error::kResourceLimit :
          *error == DominatorError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    versions_ = std::get<DominatorTree>(std::move(built));
    if (!cyclic.empty()) {
      // A copy can outlive a later assignment to its source. Only a common
      // version that executes at most once identifies both dynamic values.
      anchors_.resize(count + 1);
      std::vector<BlockId> preorder(count + 1);
      for (std::uint32_t i = 1; i <= count; ++i) {
        const auto begin = versions_.nodes[i].begin;
        RequireTree(begin <= preorder.size(), Error::kOwnership);
        if (begin) preorder[begin - 1] = BlockId{i};
      }
      for (auto id : preorder) {
        if (!id.value) continue;
        const auto parent = versions_.nodes[id.value].parent;
        if (parent) anchors_[id.value] = anchors_[parent->value];
        if (!anchors_[id.value].value && !cyclic[facts_[id.value - 1].point.value])
          anchors_[id.value] = id;
      }
      versions_ = {};
    }
  }

 public:
  bool Preserved(LiveBinding earlier, LiveBinding later) const {
    const auto start = Find(earlier), end = Find(later);
    if (!start || !end) return false;
    if (anchors_.empty()) return versions_.Dominates(*start, *end);
    return anchors_[start->value].value && anchors_[start->value] == anchors_[end->value];
  }
 private:
  std::optional<analysis::BlockId> Find(LiveBinding fact) const {
    const auto at = std::lower_bound(facts_.begin(), facts_.end(), fact,
        [&](const auto& a, const auto& b) { return a < b; });
    if (at == facts_.end() || *at != fact) return {};
    return analysis::BlockId{static_cast<std::uint32_t>(at - facts_.begin() + 1)};
  }
  std::vector<LiveBinding> facts_;
  analysis::DominatorTree versions_;
  std::vector<analysis::BlockId> anchors_;
};

// Without cross-binding copies every path except the synthetic root stays
// in one binding. Group live points once, preserving point order, and only
// construct dominance for components that a snapshot actually compares.
// Both borrowed inputs belong to this unchanged recovery projection.
class SnapshotReadVersions {
 public:
  SnapshotReadVersions(const RecoveryFlow& flow, const FlowLiveness& live,
                       std::span<const std::uint8_t> tracked)
      : flow_(flow), live_(live), offsets_(tracked.size() + 1), versions_(tracked.size()) {
    for (auto [point, binding] : live.live_in) {
      if (tracked[binding.value] && live.reachable[point.value]) ++offsets_[binding.value + 1];
    }
    for (std::size_t i = 1; i < offsets_.size(); ++i) offsets_[i] += offsets_[i - 1];
    points_.resize(offsets_.back());
    // Consume starts as cursors, then restore them from the preceding ends.
    for (auto [point, binding] : live.live_in) {
      if (tracked[binding.value] && live.reachable[point.value])
        points_[offsets_[binding.value]++] = point;
    }
    std::move_backward(offsets_.begin(), offsets_.end() - 1, offsets_.end());
    offsets_.front() = 0;
  }

  bool Preserved(LiveBinding from, LiveBinding to) {
    if (from.binding != to.binding) return false;
    const auto b = from.binding.value;
    if (offsets_[b] == offsets_[b + 1]) return false;
    auto& graph = versions_[b];
    if (!graph) {
      const auto points = std::span(points_).subspan(offsets_[b], offsets_[b + 1] - offsets_[b]);
      graph = std::make_unique<FlowReadVersions>(flow_, live_, from.binding, points);
    }
    return graph->Preserved(from, to);
  }

 private:
  const RecoveryFlow& flow_;
  const FlowLiveness& live_;
  std::vector<std::size_t> offsets_;
  std::vector<FlowPoint> points_;
  std::vector<std::unique_ptr<FlowReadVersions>> versions_;
};
}  // namespace abcd::source
#endif
