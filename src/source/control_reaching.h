// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONTROL_REACHING_H_
#define ABCD_SOURCE_CONTROL_REACHING_H_

#include <memory_resource>
#include <optional>
#include <span>
#include <vector>

#include "abcd/analysis/normal_flow.h"
#include "control_view.h"

namespace abcd::source {

// One immutable normal or projected graph and one set of virtual entries.
// The scope owns the namespace for all derived vertex ids. Rebuild it for
// any change to projection storage, phase boundaries, entries or reachability.
// roots is the planner's existing bitmap, including all handler/body entries.
class ControlAnalysisDomain final {
 public:
  ControlAnalysisDomain(ControlGraphView graph, std::span<const std::uint8_t> roots)
      : graph_(graph), roots_(roots), revision_(graph.Revision()), cfg_(graph.CfgRevision()) {}
  ControlAnalysisDomain(const ControlAnalysisDomain&) = delete;
  ControlAnalysisDomain& operator=(const ControlAnalysisDomain&) = delete;
  bool Current() const {
    return graph_.Revision() == revision_ && graph_.CfgRevision() == cfg_ &&
        graph_.NodeCount() == roots_.size();
  }
  bool Entry(ControlNodeId id) const { return roots_[id.value] != 0; }
  const ControlGraphView& Graph() const { return graph_; }

 private:
  ControlGraphView graph_;
  std::span<const std::uint8_t> roots_;
  analysis::IrRevision revision_;
  analysis::CfgRevision cfg_;
};

// A backward query for one disputed continuation in a verified DAG.
// R(target) = true, R(abrupt bypass) = false, R(test) selects its two
// successor conditions. The original arcs are the predicate DAG. Only
// the possible outcomes are memoized; this is not a truth-value proof
// and never licenses replaying a predicate or removing its evaluation.
class ReachingConditions final {
 public:
  // The caller separately proves single entry, closure under dominance,
  // and lexical ownership. Never expose a partially resolved candidate.
  static std::optional<ReachingConditions> Analyze(const ControlAnalysisDomain& domain,
      ControlNodeId header, ControlNodeId target, std::pmr::memory_resource* memory) {
    ReachingConditions result(domain, memory);
    if (!result.Extend(header, target)) return {};
    return result;
  }

  // Commit only non-overlapping contributions. Every successful extension
  // consumes a new header, so a repeated ownership conflict terminates
  // without an iteration limit. The original graph and entry set are fixed.
  bool Extend(ControlNodeId header, ControlNodeId target) {
    if (!domain_.Current() || header == target || header.value >= graph_.NodeCount() ||
        target.value >= graph_.NodeCount() || domain_.Entry(target) ||
        graph_.Node(header).arc_count != analysis::kMaxNormalSuccessors ||
        (!bindings_.empty() && bindings_[header.value].role != Role::kNone)) return false;
    header_ = header;
    target_ = target;
    support_.clear();
    stack_.clear();
    outcomes_.resize(graph_.NodeCount());
    if (!Resolve()) {
      // A refused walk may leave unfinished frames in addition to the
      // completed postorder. Published follows never borrow these rows.
      for (const auto& frame : stack_) outcomes_[frame.id.value] = 0;
      for (const auto id : support_) outcomes_[id.value] = 0;
      outcomes_[target.value] = 0;
      return false;
    }
    outcomes_[target.value] = 0;
    if (bindings_.empty()) bindings_.resize(graph_.NodeCount());
    affected_.swap(support_);
    first_affected_ = first_guard_;
    for (const auto id : Affected())
      bindings_[id.value] = {target.value, id == header ? Role::kHeader : Role::kGuard};
    return true;
  }

  bool AppliesTo(const ControlAnalysisDomain& domain) const {
    return &domain_ == &domain && domain.Current();
  }

  // Only the latest accepted contribution changes the layout. Task
  // bounds still decide whether a conditional contribution is active.
  std::span<const ControlNodeId> Affected() const {
    return std::span{affected_}.subspan(first_affected_);
  }

  std::optional<std::uint32_t> Follow(std::uint32_t id, std::uint32_t stop) const {
    const auto& binding = bindings_[id];
    if (binding.role == Role::kHeader) return binding.target;
    // Earlier private joins keep their owners. Only direct, conditional
    // contributors to the boundary disjunction can open a guard here.
    if (binding.role == Role::kGuard && stop == binding.target) return binding.target;
    return {};
  }

 private:
  enum class Role : std::uint8_t { kNone, kHeader, kGuard };
  struct Binding { std::uint32_t target; Role role; };
  struct Frame {
    ControlNodeId id;
    std::uint8_t next = 0;
    std::uint8_t result = 0;
  };
  ReachingConditions(const ControlAnalysisDomain& domain, std::pmr::memory_resource* memory)
      : domain_(domain), graph_(domain.Graph()), outcomes_(memory), affected_(memory),
        support_(memory), bindings_(memory), stack_(memory) {}

  bool Resolve() {
    outcomes_[target_.value] = kHit;
    auto& stack = stack_;
    stack.push_back({header_});
    while (!stack.empty()) {
      auto& frame = stack.back();
      const auto node = graph_.Node(frame.id);
      if (!frame.next) {
        if (frame.id != header_ && domain_.Entry(frame.id)) return false;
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
      support_.push_back(frame.id);
      stack.pop_back();
      if (!stack.empty()) stack.back().result |= result;
    }
    if (outcomes_[header_.value] != (kHit | kBypass)) return false;
    return Propagate();
  }

  // R(header) = true. Each supported arc contributes R(source) AND
  // the original edge event to the OR at its target. Keep that DAG in
  // the borrowed adjacency. Project only the facts used by layout:
  // which entry arms contribute, and where the last guard executes.
  // A reconverged prefix is processed once, irrespective of path count.
  bool Propagate() {
    std::size_t incoming = 0;
    // Compact the consumed end of the DFS order in place. The prefix
    // still waiting to propagate is never overwritten.
    auto first = support_.size();
    bool disjoint = true;
    for (auto index = first; index != 0;) {
      const auto id = support_[--index];
      auto& source = outcomes_[id.value];
      if (!(source & kHit)) {
        source = 0;
        continue;
      }
      const auto node = graph_.Node(id);
      bool guard = false;
      for (std::uint8_t edge = 0; edge < node.arc_count; ++edge) {
        const auto to = graph_.Arc({node.first_arc.value + edge}).target;
        auto& destination = outcomes_[to.value];
        if (!(destination & kHit)) continue;
        destination |= id == header_ ? (kFirstArm << edge) : (source & kBothArms);
        if (to == target_) {
          ++incoming;
          guard = source & kBypass;
        }
      }
      source = 0;
      if (id == header_ || guard) {
        if (!bindings_.empty() && bindings_[id.value].role != Role::kNone) disjoint = false;
        support_[--first] = id;
      }
    }
    first_guard_ = first;
    // Two paths which have already merged into one incoming edge are
    // a different region. Do not displace that nearer join.
    return disjoint && incoming > 1 && (outcomes_[target_.value] & kBothArms) == kBothArms;
  }
  static constexpr std::uint8_t kHit = 1, kBypass = 2, kPending = 4;
  static constexpr std::uint8_t kFirstArm = 8, kBothArms = 24;
  const ControlAnalysisDomain& domain_;
  const ControlGraphView& graph_;
  ControlNodeId header_{}, target_{};
  std::pmr::vector<std::uint8_t> outcomes_;
  std::pmr::vector<ControlNodeId> affected_, support_;
  std::pmr::vector<Binding> bindings_;
  std::pmr::vector<Frame> stack_;
  std::size_t first_affected_ = 0, first_guard_ = 0;
};
}  // namespace abcd::source
#endif
