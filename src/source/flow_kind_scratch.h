// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_KIND_SCRATCH_H_
#define ABCD_SOURCE_FLOW_KIND_SCRATCH_H_

#include "recovery_flow.h"
#include "flow_constants.h"

namespace abcd::source {
// One planner owns this storage. Only capacity survives between solves.
// No result, tree pointer or candidate-specific proof escapes through it.
struct FlowKindScratch {
  // Only the allocation survives. Resolve every row for each proposal.
  std::vector<FlowValueEquation> equations;
  struct NodeId { std::uint32_t value; };
  enum class DependencyKind : std::uint8_t { kValue, kNumeric, kProvenance, kReadiness, kEffects, kControl };
  struct Guard { FlowLink edge; bool user_code = false; };
  struct Dependency {
    NodeId source, target;
    FlowLink definition, next, guarded_next, input_next;
    Guard guard;
    DependencyKind kind;
  };
  struct NodeState { bool queued = false, changed = false, propagated = false; };

  // Preserve stable row IDs and never relocate a completed block. When a
  // smaller proposal follows a large one, reset only blocks actually used.
  class Dependencies {
   public:
    std::size_t size() const { return size_; }
    void Reset() { size_ = 0; }
    Dependency& Append(Dependency row) {
      const auto index = size_ / kRows;
      if (size_ % kRows == 0) {
        if (index == blocks_.size()) blocks_.emplace_back();
        blocks_[index].clear();
        blocks_[index].reserve(kRows);
      }
      ++size_;
      return blocks_[index].emplace_back(std::move(row));
    }
    const Dependency& operator[](std::size_t index) const {
      return blocks_[index / kRows][index % kRows];
    }

   private:
    static constexpr std::size_t kRows = 128;
    std::vector<std::vector<Dependency>> blocks_;
    std::size_t size_ = 0;
  };

  void Reset(std::size_t count) {
    dependencies.Reset();
    nodes.clear();
    nodes.resize(count);
    heads.clear();
    heads.resize(count);
    pending.clear();
    pending.reserve(count);
  }
  std::vector<NodeState> nodes;
  std::vector<FlowLink> heads;
  std::vector<NodeId> pending;
  Dependencies dependencies;
};
}  // namespace abcd::source
#endif
