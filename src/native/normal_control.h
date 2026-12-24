// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/graph/dominator_builder.h"
#include "abcd/graph/region_tree.h"
#include "abcd/graph/structural_recovery.h"
#include "abcd/native/control_layout.h"

namespace abcd::native::detail {
// An instruction's index in a compacted run differs from its physical
// word offset. Keep both in the projection. Call destinations are functions,
// never local successors. Only resolved transfers reach this stage.
enum class NormalTransfer : unsigned char {
  kFallthrough,
  kJump,
  kBranch,
  kReturn,
  kTailCall,
  kResume
};
using Block = ir::BasicBlock<std::size_t, NormalTransfer, std::size_t>;

class NormalControl {
 public:
  explicit NormalControl(std::span<const Point> points) : points_(points) {}

  // Multiple paths through the first arm may enter its closing jump.
  // Prove it belongs to this decision and rejoins on all exiting paths.
  // The interval checks at the caller still own lexical edge boundaries.
  bool OwnsJoin(std::size_t test, std::size_t delimiter, std::size_t join) {
    if (!built_) Build();
    if (!dominators_ || !postdominators_) return false;
    const auto header = owner_[test];
    return dominators_->Dominates(header, owner_[delimiter]) &&
           postdominators_->Dominates(owner_[join], header);
  }

  // The inner taken edge bypasses a suffix of the first arm. Closing a
  // guard at the outer delimiter must reach exactly the same continuation.
  // A lexical interval alone cannot prove this in a multi-entry graph.
  bool SharesContinuation(std::size_t outer, std::size_t test,
                          std::size_t delimiter, std::size_t join) {
    if (!built_) Build();
    if (!postdominators_) return false;
    if (!indexed_regions_) {
      regions_ = graph::IndexForwardRegions(ir::ControlFlow<Block>{blocks_},
                                            *dominators_, *postdominators_);
      indexed_regions_ = true;
    }
    if (regions_.empty()) return false;
    const auto header = owner_[outer].value;
    const auto inner = owner_[test].value;
    const auto exit = owner_[join];
    return regions_[header].opens_region &&
           regions_[inner].enclosing == header &&
           regions_[owner_[delimiter].value].enclosing == header &&
           postdominators_->nodes[header].parent == exit &&
           postdominators_->nodes[inner].parent == exit;
  }

  std::vector<graph::StructuredBlock> RecoverOrder(
      std::span<const LayoutPoint> layout) {
    if (!built_) Build();
    if (!postdominators_) return {};
    const auto term = [&](std::size_t id) -> const LayoutPoint& {
      const auto& block = blocks_[id];
      return layout[block.first_instruction + block.instruction_count - 1];
    };
    // No computation or embedded data can be skipped between leaves.
    for (std::size_t i = 0; i < blocks_.size(); ++i) {
      if (term(i).after == PredicateJoin::kLeaf) continue;
      if (i + 1 == blocks_.size() || blocks_[i + 1].instruction_count != 1 ||
          blocks_[i + 1].first_instruction !=
              blocks_[i].first_instruction + blocks_[i].instruction_count)
        return {};
    }
    auto plan = graph::RecoverStructured(ir::ControlFlow<Block>{blocks_},
                                         *dominators_, *postdominators_,
                                         {offsets_, predecessors_}, term);
    if (!BindLocalExits(plan)) return {};
    return plan;
  }
  // Reverse DFS starts at a virtual exit connected only to actual
  // terminals. Check every block: a different arm may enter a sink SCC
  // even though the entry itself reaches the runtime.
  bool AllReachResume() {
    if (!built_) Build();
    if (!postdominators_ || blocks_.empty()) return false;
    for (std::size_t i = 0; i < blocks_.size(); ++i) {
      const auto& block = blocks_[i];
      if (!postdominators_->nodes[i].begin ||
          (!block.successor_count && block.transfer != NormalTransfer::kResume))
        return false;
    }
    return true;
  }
  bool LocalScope(std::uint32_t id) const {
    return !local_scopes_.empty() && local_scopes_[id];
  }
  const Block& Original(std::uint32_t id) const { return blocks_[id]; }

 private:
  // A native local return can encode an enclosing-loop exit only if
  // the scope contains no actual function completions, and no return
  // would be captured by another local scope on its way out.
  bool BindLocalExits(std::span<const graph::StructuredBlock> plan) {
    using Action = graph::Structure;
    local_scopes_.clear();
    for (const auto& step : plan) {
      if (step.kind != Action::kLeave) continue;
      if (local_scopes_.empty()) local_scopes_.resize(blocks_.size());
      local_scopes_[step.block] = true;
    }
    if (local_scopes_.empty()) return true;
    std::vector<std::uint32_t> scopes;
    for (const auto& [kind, id] : plan) {
      if (kind == Action::kLoop && LocalScope(id)) scopes.push_back(id);
      if (kind == Action::kLoopEnd && LocalScope(id)) scopes.pop_back();
      if (kind == Action::kLeave && (scopes.empty() || id != scopes.back()))
        return false;
      if (kind == Action::kSequence && !scopes.empty() &&
          !blocks_[id].successor_count)
        return false;
    }
    return scopes.empty();
  }

  void Build() {
    built_ = true;
    owner_.resize(points_.size(), ir::BlockId{UINT32_MAX});
    // Pre-mark branch targets in the instruction-to-block map itself.
    for (const auto& p : points_) {
      if (!p.operation || !Branch(p.operation->op)) continue;
      if (p.target >= points_.size() || !points_[p.target].operation) return;
      owner_[p.target] = {};
    }
    auto& blocks = blocks_;
    bool begin = true;
    for (std::size_t i = 0; i < points_.size(); ++i) {
      const auto& p = points_[i];
      if (!p.operation) {
        begin = true;
        continue;
      }
      if (begin || p.leader || owner_[i].value != UINT32_MAX) {
        if (blocks.size() >= UINT32_MAX - 2) return;
        auto& block = blocks.emplace_back();
        block.begin = p.Word(i);
        block.first_instruction = i;
      }
      owner_[i] = {static_cast<std::uint32_t>(blocks.size() - 1)};
      auto& block = blocks.back();
      ++block.instruction_count;
      block.end = p.Word(i) + 1;
      const auto op = p.operation->op;
      if (op == Op::kReturn)
        block.transfer = NormalTransfer::kReturn;
      else if (op == Op::kResume)
        block.transfer = NormalTransfer::kResume;
      else if (op == Op::kTailCall)
        block.transfer = NormalTransfer::kTailCall;
      else if (op == Op::kBranch)
        block.transfer = NormalTransfer::kJump;
      else if (Branch(op))
        block.transfer = NormalTransfer::kBranch;
      begin = block.transfer != NormalTransfer::kFallthrough;
    }
    for (auto& block : blocks) {
      const auto next = block.first_instruction + block.instruction_count;
      const auto kind = block.transfer;
      if (kind == NormalTransfer::kReturn ||
          kind == NormalTransfer::kTailCall || kind == NormalTransfer::kResume)
        continue;
      if (kind != NormalTransfer::kFallthrough) {
        const auto target = points_[next - 1].target;
        block.successors[block.successor_count++] = {owner_[target],
                                                     ir::FlowEdgeKind::kTaken};
        if (kind == NormalTransfer::kJump) continue;
      }
      if (next >= points_.size() || !points_[next].operation) return;
      block.successors[block.successor_count++] = {
          owner_[next], ir::FlowEdgeKind::kFallthrough};
    }
    const ir::ControlFlow<Block> flow{blocks};
    // One inverse index serves forward dominance, the transposed graph
    // and natural loops. The final row is the virtual exit only.
    struct Indexed : ir::ControlFlow<Block> {
      graph::DominatorAdjacency incoming;
      std::size_t PredecessorCount(std::uint32_t node) const {
        return incoming.offsets[node + 1] - incoming.offsets[node];
      }
      std::uint32_t PredecessorAt(std::uint32_t node, std::size_t i) const {
        return incoming.successors[incoming.offsets[node] + i].value;
      }
    };
    try {
      std::vector<std::uint32_t> cursor;
      graph::IndexDominatorPredecessors(
          flow, true, [](auto& items, auto count) { items.resize(count); },
          offsets_, predecessors_, cursor);
    } catch (graph::DominatorError) {
      return;
    }
    const graph::DominatorAdjacency incoming{offsets_, predecessors_};
    auto forward =
        graph::DominatorBuilder(Indexed{flow, incoming}, ir::BlockId{}).Build();
    if (auto* tree = std::get_if<graph::DominatorTree>(&forward))
      dominators_.emplace(std::move(*tree));
    else
      return;
    const graph::TransposedDominatorAdjacency<ir::ControlFlow<Block>> inverse{
        flow, incoming};
    auto reverse =
        graph::DominatorBuilder(
            inverse, ir::BlockId{static_cast<std::uint32_t>(blocks.size())})
            .Build();
    if (auto* tree = std::get_if<graph::DominatorTree>(&reverse))
      postdominators_.emplace(std::move(*tree));
  }

  std::span<const Point> points_;
  std::vector<Block> blocks_;
  std::vector<std::uint8_t> local_scopes_;
  std::vector<ir::BlockId> owner_, predecessors_;
  std::vector<std::uint32_t> offsets_;
  std::vector<graph::RegionSite> regions_;
  bool built_ = false, indexed_regions_ = false;
  std::optional<graph::DominatorTree> dominators_, postdominators_;
};

}  // namespace abcd::native::detail
