// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace abcd::ir {
// Identities are local to the graph revision and edge projection.
struct BlockId {
  std::uint32_t value = 0;
  auto operator<=>(const BlockId&) const = default;
};

enum class FlowEdgeKind : std::uint8_t { kTaken, kFallthrough, kResume, kException };

struct FlowEdge {
  BlockId target;
  FlowEdgeKind kind = FlowEdgeKind::kFallthrough;
};

inline constexpr std::size_t kMaxNormalSuccessors = 2;

template<class Offset, class Transfer, class Index = std::uint32_t>
struct BasicBlock {
  Offset begin;
  Offset end;
  Index first_instruction = 0;
  Index instruction_count = 0;
  Transfer transfer = Transfer::kFallthrough;
  std::uint8_t successor_count = 0;
  std::array<FlowEdge, kMaxNormalSuccessors> successors{};
};

// Normal projection only. Resuming a suspended computation has a successor.
// Resuming exception unwinding leaves the function and is terminal here.
enum class NormalPath : std::uint8_t {
  kFallthrough,
  kJump,
  kBranch,
  kTerminal,
  kSuspend
};

constexpr bool HasTaken(NormalPath path) {
  return path == NormalPath::kJump || path == NormalPath::kBranch;
}
constexpr bool HasNext(NormalPath path) {
  return path != NormalPath::kJump && path != NormalPath::kTerminal;
}

// The source ordinal belongs to the path, independent of target identity.
// An instruction view may omit intra-block steps without renumbering edges.
template <class Visit>
constexpr void VisitNormalEdges(NormalPath path, Visit visit) {
  if (HasTaken(path)) visit(0u, FlowEdgeKind::kTaken);
  if (HasNext(path)) {
    const auto kind = path == NormalPath::kSuspend ? FlowEdgeKind::kResume
                                                  : FlowEdgeKind::kFallthrough;
    visit(HasTaken(path) ? 1u : 0u, kind);
  }
}

// Resolve only real edges and publish no partial row on resolution failure.
template <class Block, class Resolve>
[[nodiscard]] std::optional<FlowEdgeKind> ConnectNormal(Block& block,
                                                        NormalPath path,
                                                        Resolve resolve) {
  // Only the taken edge can precede another resolution. Defer that write.
  std::optional<BlockId> taken;
  std::uint8_t count = 0;
  std::optional<FlowEdgeKind> failure;
  VisitNormalEdges(path, [&](unsigned ordinal, FlowEdgeKind kind) {
    if (failure) return;
    const auto target = resolve(kind);
    if (!target) {
      failure = kind;
      return;
    }
    if (kind == FlowEdgeKind::kTaken)
      taken = *target;
    else
      block.successors[ordinal] = {*target, kind};
    ++count;
  });
  if (failure) return failure;
  if (taken) block.successors[0] = {*taken, FlowEdgeKind::kTaken};
  block.successor_count = count;
  return std::nullopt;
}

// Preserve source ordinals even when both edges have the same destination.
// Normal binary blocks do not bound exception or computed-jump fanout.
struct EdgeId {
  BlockId source;
  std::uint32_t ordinal;
  auto operator<=>(const EdgeId&) const = default;
};

template<class Block>
struct ControlFlow {
  std::span<const Block> blocks;
  std::size_t Size() const { return blocks.size(); }
  bool Valid(std::size_t node) const {
    return blocks[node].successor_count <= blocks[node].successors.size();
  }
  std::size_t Count(std::size_t node) const { return blocks[node].successor_count; }
  const FlowEdge& Edge(EdgeId id) const { return blocks[id.source.value].successors[id.ordinal]; }
  BlockId Target(std::uint32_t node, std::size_t edge) const {
    return Edge({{node}, static_cast<std::uint32_t>(edge)}).target;
  }
};
}  // namespace abcd::ir
