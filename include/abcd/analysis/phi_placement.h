// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_PHI_PLACEMENT_H_
#define ABCD_ANALYSIS_PHI_PLACEMENT_H_

#include <cstddef>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>

#include "abcd/analysis/normal_flow.h"

namespace abcd::graph { struct DominatorTree; }
namespace abcd::analysis {
namespace detail {
class IdfMarks;
class RegisterFlow;
}
using graph::DominatorTree;
enum class IdfError {
  kEmptyGraph,
  kInvalidEntry,
  kInvalidEdge,
  kResumeEdge,
  kInvalidBlock,
  kWorkLimit,
  kResourceLimit
};
class BindingLiveness {
 public:
  BindingLiveness(BindingLiveness&&) noexcept = default;
  BindingLiveness& operator=(BindingLiveness&&) noexcept = default;
  [[nodiscard]] std::span<const BlockId> Blocks() const {
    return {blocks_.get(), blocks_ ? count_ : 0};
  }
  [[nodiscard]] std::size_t AllocatedBytes() const {
    return Blocks().size_bytes();
  }

 private:
  friend class IdfIndex;
  BindingLiveness() = default;
  std::unique_ptr<BlockId[]> blocks_;
  std::size_t count_ = 0;
};
class PhiPlacement {
 public:
  PhiPlacement(PhiPlacement&&) noexcept = default;
  PhiPlacement& operator=(PhiPlacement&&) noexcept = default;
  [[nodiscard]] std::span<const BlockId> Blocks() const {
    return {blocks_.get(), blocks_ ? count_ : 0};
  }
  [[nodiscard]] std::size_t AllocatedBytes() const {
    return Blocks().size_bytes();
  }
  std::size_t marked_blocks = 0;

 private:
  friend class IdfIndex;
  PhiPlacement() = default;
  std::unique_ptr<BlockId[]> blocks_;
  std::size_t count_ = 0;
};

// Owned normal-CFG/dominator snapshot. Build once per unchanged graph; supports
// independent concurrent Place calls without shared mutable scratch. No handler
// edges are inferred; resumes are rejected. This is not a function task
// service.
class IdfIndex {
 public:
  IdfIndex(IdfIndex&&) noexcept = default;
  IdfIndex& operator=(IdfIndex&&) noexcept = default;
  [[nodiscard]] static std::variant<IdfIndex, IdfError> Build(
      const NormalFlow& graph, BlockId entry = {});
  // Upward uses read the old value BEFORE any definition in that block.
  // A block in both spans is live-in. Later reads after a first definition are
  // NOT seeds. Normal-reachable input only; invalid IDs fail, duplicates and
  // unreachable IDs are ignored. O((D+U+L+E_L) log(2+D+U+L)), sparse storage;
  // each live block and incoming edge visited once. Does not derive def/use or
  // model closure aliasing.
  [[nodiscard]] std::variant<BindingLiveness, IdfError> LiveIn(
      std::span<const BlockId> definitions,
      std::span<const BlockId> upward_uses) const;
  // One binding's IDF, optionally pruned by caller-proven live-in blocks.
  // nullopt is unpruned; empty span prunes all. Duplicates are accepted;
  // unreachable IDs are ignored, invalid IDs fail. Result is sorted and owned.
  // No B-sized query reset or unfiltered subtree walk. Range-minimum reporting
  // and disjoint subtree coverage give O((D+L+M+F) log(2+B+D+L)) work: D/L
  // supplied IDs, M candidate source blocks, F placed blocks. Degree is at most
  // two; each source is inspected at most once per query. Cross-variable
  // revisits and liveness/renaming remain separate; see phi-placement.md.
  [[nodiscard]] std::variant<PhiPlacement, IdfError> Place(
      std::span<const BlockId> definitions, std::optional<std::span<const BlockId>> live_in = {}) const;
  [[nodiscard]] std::size_t AllocatedBytes() const;

 private:
  friend class RegisterSsa;
  // The public entry owns a sorted result. SSA consumes the unsorted
  // sites immediately and orders all bindings together before renaming.
  std::variant<std::size_t, IdfError> PlaceInto(
      std::span<const BlockId> definitions,
      std::optional<std::span<const BlockId>> live_in,
      std::optional<std::span<const BlockId>> upward_uses, detail::IdfMarks*,
      std::pmr::vector<BlockId>& placed) const;
  void TraceLiveIn(std::span<const BlockId> definitions,
      std::span<const BlockId> upward_uses, detail::IdfMarks&,
      std::pmr::vector<BlockId>&) const;
  // SSA renaming can consume the exact tree used to index Phi placement.
  // A standalone placement index retains only the data needed by its queries.
  static std::variant<IdfIndex, IdfError> Build(
      const detail::RegisterFlow&, BlockId, DominatorTree*);
  IdfIndex() = default;
  static constexpr std::uint32_t kNoDepth = UINT32_MAX;
  struct Node {
    std::array<BlockId, kMaxNormalSuccessors> successors{};
    std::uint32_t depth = 0;
    std::uint32_t preorder = 0;
    std::uint32_t end = 0;
    std::uint32_t pred_begin = 0;
    std::uint32_t pred_count = 0;
    std::uint8_t successor_count = 0;
  };
  std::unique_ptr<Node[]> nodes_;
  std::unique_ptr<BlockId[]> preorder_;
  std::unique_ptr<std::uint32_t[]> min_depth_;
  std::unique_ptr<BlockId[]> predecessors_;
  std::size_t count_ = 0;
  std::size_t edges_ = 0;
  std::size_t leaves_ = 0;
};
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_PHI_PLACEMENT_H_
