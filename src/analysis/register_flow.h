// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_REGISTER_FLOW_H_
#define ABCD_ANALYSIS_REGISTER_FLOW_H_

#include "abcd/analysis/exception_flow.h"
#include "abcd/analysis/raw_event_graph.h"
#include "abcd/analysis/register_uses.h"

namespace abcd::analysis::detail {
// SSA owns its effect sites and results independently of the CFG. A phased
// client can assign multiple ordered effects to a node without copying arcs
// or changing the original successor ordinals used by Phi inputs.
class RegisterFlow {
 public:
  struct SiteRange {
    std::uint32_t first;
    std::uint32_t count;
  };
  explicit RegisterFlow(const NormalFlow& graph) : normal_(&graph) {}
  RegisterFlow(const ExceptionFlow& graph, std::span<const std::uint32_t> site_offsets)
      : phases_(&graph), site_offsets_(site_offsets) {}

  explicit RegisterFlow(const RawEventGraph& graph) : raw_(&graph), events_(graph.Nodes()) {}

  std::size_t Size() const {
    if (normal_) return normal_->blocks.size();
    return phases_ ? phases_->nodes.size() : events_.size();
  }
  std::size_t EffectCount(std::span<const RegisterSite> sites) const {
    return raw_ ? events_.size() : sites.size();
  }
  abc::CodeOffset EffectPc(std::span<const RegisterSite> sites, std::size_t index) const {
    return raw_ ? Begin(index) : sites[index].pc;
  }
  const RegisterEffect& Effect(std::span<const RegisterSite> sites, std::size_t index) const {
    return raw_ ? events_[index].registers : sites[index].effect;
  }
  bool ValidRanges() const {
    return site_offsets_.empty() || (site_offsets_.size() - 1 == Size() && site_offsets_.front() == 0);
  }
  SiteRange Sites(std::size_t block) const {
    if (normal_) {
      const auto& node = normal_->blocks[block];
      return {node.first_instruction, node.instruction_count};
    }
    if (site_offsets_.empty()) return {static_cast<std::uint32_t>(block), 1};
    return {site_offsets_[block], site_offsets_[block + 1] - site_offsets_[block]};
  }
  abc::CodeOffset Begin(std::size_t block) const {
    if (normal_) return normal_->blocks[block].begin;
    if (raw_) return raw_->Pc(static_cast<std::uint32_t>(block));
    const auto index = phases_->nodes[block].instruction.value;
    return index < phases_->instructions.size() ? phases_->instructions[index].pc : abc::CodeOffset{};
  }
  bool Valid(std::size_t block) const {
    if (normal_) {
      const auto& node = normal_->blocks[block];
      return node.successor_count <= node.successors.size();
    }
    if (raw_) return events_[block].count <= kMaxNormalSuccessors;
    const auto& node = phases_->nodes[block];
    return node.instruction.value < phases_->instructions.size() &&
        node.successor_count <= node.successors.size();
  }
  std::size_t Count(std::size_t block) const {
    if (normal_) return normal_->blocks[block].successor_count;
    return phases_ ? phases_->nodes[block].successor_count : events_[block].count;
  }
  FlowEdge Edge(std::size_t block, std::size_t ordinal) const {
    if (normal_) return normal_->blocks[block].successors[ordinal];
    // Every raw arc is already owned by its event. SSA needs the physical
    // successor ordinal, which must match the old staged edge program.
    if (raw_) return {{events_[block].next[ordinal]}, FlowEdgeKind::kTaken};
    const auto& arc = phases_->nodes[block].successors[ordinal];
    auto kind = FlowEdgeKind::kException;
    switch (arc.kind) {
      case ExceptionArcKind::kNormal:
      case ExceptionArcKind::kTaken:
      case ExceptionArcKind::kException:
        kind = FlowEdgeKind::kTaken;
        break;
      case ExceptionArcKind::kFallthrough:
        kind = FlowEdgeKind::kFallthrough;
        break;
    }
    return {{arc.target.value}, kind};
  }
  BlockId Target(std::size_t block, std::size_t ordinal) const {
    if (normal_) return normal_->blocks[block].successors[ordinal].target;
    return {phases_ ? phases_->nodes[block].successors[ordinal].target.value : events_[block].next[ordinal]};
  }
  DominatorResult Dominators(BlockId entry, IdfBudget budget) const {
    if (normal_) return BuildNormalDominators(*normal_, entry, {budget.bytes});
    return phases_ ? BuildExceptionDominators(*phases_, entry, {budget.bytes}) : RawDominators(entry, budget);
  }

 private:
  DominatorResult RawDominators(BlockId, IdfBudget) const;
  const NormalFlow* normal_ = nullptr;
  const ExceptionFlow* phases_ = nullptr;
  std::span<const std::uint32_t> site_offsets_;
  const RawEventGraph* raw_ = nullptr;
  std::span<const RawEventNode> events_;
};
}  // namespace abcd::analysis::detail
#endif
