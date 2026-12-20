// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONTROL_REACHING_H_
#define ABCD_SOURCE_CONTROL_REACHING_H_

#include <memory_resource>
#include <optional>
#include <vector>

#include "abcd/analysis/normal_flow.h"
#include "control_view.h"

namespace abcd::source {

// A backward query for one disputed continuation in a verified DAG.
// R(target) = true, R(abrupt bypass) = false, R(test) selects its two
// successor conditions. The original arcs are the predicate DAG. Only
// the possible outcomes are memoized; this is not a truth-value proof
// and never licenses replaying a predicate or removing its evaluation.
class ReachingConditions final {
 public:
  // The caller separately proves single entry, closure under dominance,
  // and lexical ownership. Never expose a partially resolved candidate.
  static std::optional<ReachingConditions> Analyze(ControlGraphView graph,
      ControlNodeId header, ControlNodeId target, std::pmr::memory_resource* memory) {
    if (header == target || header.value >= graph.NodeCount() || target.value >= graph.NodeCount() ||
        graph.Node(header).arc_count != analysis::kMaxNormalSuccessors) return {};
    ReachingConditions result(graph, header, target, memory);
    if (!result.Resolve()) return {};
    return result;
  }

  std::optional<std::uint32_t> Follow(std::uint32_t id, std::uint32_t stop) const {
    if (id == header_.value) return target_.value;
    if (stop != target_.value || outcomes_[id] != (kHit | kBypass)) return {};
    const auto node = graph_.Node({id});
    if (node.arc_count != analysis::kMaxNormalSuccessors) return {};
    // Only open a guard at a direct link to this region's boundary.
    // Earlier private joins and factored subdecisions keep their owners.
    if (graph_.Arc(node.first_arc).target == target_ ||
        graph_.Arc({node.first_arc.value + 1}).target == target_) return target_.value;
    return {};
  }

 private:
  ReachingConditions(ControlGraphView graph, ControlNodeId header, ControlNodeId target,
                     std::pmr::memory_resource* memory)
      : graph_(graph), header_(header), target_(target), outcomes_(memory) {}

  bool Resolve() {
    outcomes_.resize(graph_.NodeCount());
    outcomes_[target_.value] = kHit;
    struct Frame {
      ControlNodeId id;
      std::uint8_t next = 0;
      std::uint8_t result = 0;
    };
    std::pmr::vector<Frame> stack{outcomes_.get_allocator().resource()};
    stack.push_back({header_});
    while (!stack.empty()) {
      auto& frame = stack.back();
      const auto node = graph_.Node(frame.id);
      if (!frame.next) {
        const ControlCompletions local(node);
        if (local.Protected() || node.prefix != ControlPrefixPlacement::kLinear ||
            node.lexical_store || node.yield_return_test) return false;
        outcomes_[frame.id.value] = kPending;
        if (!node.arc_count) {
          // Keep the actual transfer and its target. Unknown ports and
          // exitless wrappers cannot prove bypass of a normal continuation.
          if (!local.AllAbrupt() || local.Contains(AbruptKind::kOpaque)) return false;
          frame.result = kBypass;
        }
      }
      if (frame.next < node.arc_count) {
        const auto child = graph_.Arc({node.first_arc.value + frame.next++}).target;
        const auto cached = outcomes_[child.value];
        if (cached == kPending) return false;
        if (cached) frame.result |= cached;
        else stack.push_back({child});
        continue;
      }
      const auto result = frame.result;
      outcomes_[frame.id.value] = result;
      stack.pop_back();
      if (!stack.empty()) stack.back().result |= result;
    }
    // A mandatory join already belongs to the real postdominator tree.
    // A useful alternative needs two paths to the continuation and at
    // least one earlier completion that does not execute the continuation.
    const auto first = graph_.Node(header_).first_arc;
    return outcomes_[header_.value] == (kHit | kBypass) &&
        (outcomes_[graph_.Arc(first).target.value] & kHit) &&
        (outcomes_[graph_.Arc({first.value + 1}).target.value] & kHit);
  }
  static constexpr std::uint8_t kHit = 1, kBypass = 2, kPending = 4;
  ControlGraphView graph_;
  ControlNodeId header_, target_;
  std::pmr::vector<std::uint8_t> outcomes_;
};
}  // namespace abcd::source
#endif
