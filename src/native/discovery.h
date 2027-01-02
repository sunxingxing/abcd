// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <map>
#include <utility>

#include "abcd/native/recover.h"

namespace abcd::native::detail {
using artifact::RelativeTarget;

// Install a taken-only boundary after physical discovery and any implicit
// fallthrough sentinel. The source index can be compacted, the PC cannot.
inline void AppendTakenBoundary(Flow& flow, std::size_t source,
    const artifact::RecoveryEvidence::InstructionBoundary& stop) {
  flow.graph[source].target = flow.graph.size();
  auto& boundary = flow.graph.emplace_back();
  boundary.leader = flow.leaders++;
  auto& exit = boundary.operation.emplace(Op::kRegionExit);
  exit.immediate = true;
  exit.value = stop.offset;
  exit.displacement = *stop.taken_displacement;
}

// The execution window bounds addresses, not allocation. Map nodes keep
// references to the current instruction stable across late edge expansion.
class DiscoveryGraph {
 public:
  std::size_t size() const { return limit_; }
  void SetLimit(std::size_t limit) { limit_ = limit; }
  Point& operator[](std::size_t i) { return points_[i]; }
  const Point& operator[](std::size_t i) const { return points_.at(i); }
  std::size_t extent() const {
    return points_.empty() ? 0 : points_.rbegin()->first + 1;
  }

  bool DecodedInstruction(std::size_t word) const {
    const auto found = points_.find(word);
    return found != points_.end() && found->second.operation &&
           found->second.operation->op != Op::kRegionExit;
  }

  bool InertSpan() const {
    if (!limit_ || points_.size() != limit_ || extent() != limit_) return false;
    for (const auto& [_, point] : points_) {
      const auto& op = point.operation;
      if (!op || op->op != Op::kNop || op->identity_write) return false;
    }
    return true;
  }

  // Collapse each gap to one empty layout delimiter. No edge can fall
  // through a gap, and all address calculations retain physical word IDs.
  void Compact(Flow& output, std::vector<std::size_t>& calls) {
    Compact(output, calls, [](std::size_t, const Point&) {});
  }

  // Observe each physical location exactly once, before remapping edges.
  template <class Observe>
  void Compact(Flow& output, std::vector<std::size_t>& calls, Observe observe) {
    std::size_t previous = 0;
    auto& dense = output.graph;
    std::size_t slots = points_.size();
    for (const auto& [word, point] : points_) {
      if (word > previous + 1) ++slots;
      previous = word;
    }
    // A multi-entry projection may already own a virtual dispatch prefix.
    // A selector prefix owns blocks [0, prefix). In a projection whose
    // physical roots are nonzero, discovery reserves zero but never uses it.
    const auto leader_bias = dense.empty() ? 0 : dense.size() - 1;
    dense.reserve(dense.size() + slots);
    previous = 0;
    for (auto& [word, point] : points_) {
      if (word > previous + 1) dense.emplace_back();
      previous = word;
      observe(word, std::as_const(point));
      point.original_word = word;
      if (point.leader) point.leader += leader_bias;
      dense.push_back(std::move(point));
      // The source node is no longer used by propagation. Reuse its
      // target field for the old-to-new index without another map.
      point.target = dense.size() - 1;
    }
    for (auto& point : dense)
      if (point.operation && Branch(point.operation->op))
        point.target = points_.at(point.target).target;
    for (auto& site : calls) site = points_.at(site).target;
    output.calls = std::move(calls);
  }

 private:
  std::size_t limit_ = 0;
  std::map<std::size_t, Point> points_;
};
using SparseFlow = FlowStorage<DiscoveryGraph>;
std::optional<Failure> DecodeSparse(artifact::Bytes code, std::uint64_t address,
                                    const CodeBase& base, const Target& target,
                                    SparseFlow& flow);
}  // namespace abcd::native::detail
