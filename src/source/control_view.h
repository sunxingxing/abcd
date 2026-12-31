// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONTROL_VIEW_H_
#define ABCD_SOURCE_CONTROL_VIEW_H_

#include "../analysis/value_operation.h"
#include <algorithm>
#include "abcd/analysis/value_ir.h"

namespace abcd::source {
struct ControlNodeId { std::uint32_t value = 0; auto operator<=>(const ControlNodeId&) const = default; };
struct ControlArcId { std::uint32_t value = 0; auto operator<=>(const ControlArcId&) const = default; };
enum class ControlViewKind : std::uint8_t { kNormal, kProjection };
// kExitless means there is no implicit statement fallthrough. A wrapper can
// still leave its protected body, handler or loop by explicit transfers.
enum class ControlTermination : std::uint8_t { kNormal, kAbrupt, kExitless };
// Source return remains abrupt. A normalized completion owner can additionally
// require its exact terminal to stay outside a cleanup loop, regardless of PCs.
enum class ControlCompletion : std::uint8_t { kOrdinary, kPreserving, kAfterClose };
// A leaf kind never replaces its identity: distinct loop transfers, throws
// or close operations can have identical kinds and different destinations.
enum class AbruptKind : std::uint8_t { kOpaque, kReturn, kThrow, kBreak, kContinue };
// Eligibility of this unit inside a decision's condition prefix. A loop
// summary can be emitted as part of a statement region. Try and protocol
// boundaries retain independent control ownership.
enum class ControlPrefixPlacement : std::uint8_t { kLinear, kLinearDeclaration, kRegion, kExcluded };
inline bool IsLinearPrefix(ControlPrefixPlacement placement) {
  return placement == ControlPrefixPlacement::kLinear ||
      placement == ControlPrefixPlacement::kLinearDeclaration;
}
// Heights include the terminal leaf. A follow stays at the current
// level. The sibling may be more deeply nested under a concrete stop.
struct TerminalLayoutChoice {
  std::uint32_t height;
  bool use_follow;
};
inline TerminalLayoutChoice ChooseTerminalLayout(std::uint32_t taken, std::uint32_t fallthrough,
                                                 std::uint32_t nested_height) {
  const auto deeper = std::max(taken,fallthrough);
  const auto alternative = std::max(deeper,1U + nested_height);
  if (taken != fallthrough && alternative < 1U + deeper) return {alternative,true};
  return {1U + deeper,false};
}

// Zero arcs do not prove source termination: a projected normal try-exit
// port emits no transfer and continues at its wrapper. Only the owning
// projection may mark an actual return/throw/loop transfer as abrupt.
struct ControlVertex {
  ControlArcId first_arc;
  std::uint8_t arc_count;
  ControlTermination termination : 2 = ControlTermination::kNormal;
  ControlCompletion completion : 2 = ControlCompletion::kOrdinary;
  ControlPrefixPlacement prefix : 4 = ControlPrefixPlacement::kLinear;
  // Exit-corridor ownership is independent of decision-prefix placement.
  bool acquires_iterator : 1 = false;
  // Ordering hint only. A store does not prove a source declaration.
  bool lexical_store : 1 = false;
  // Projection facts independent of ordinary prefix and terminal kinds.
  bool try_transfer : 1 = false;
  bool yield_return_test : 1 = false;
  AbruptKind abrupt : 3 = AbruptKind::kOpaque;
  // A phase-local layout hint only. The entry must still prove its declaration.
  bool module_store : 1 = false;

  bool IsSourceTerminal() const {
    return !arc_count && termination == ControlTermination::kAbrupt &&
        (abrupt == AbruptKind::kReturn || abrupt == AbruptKind::kThrow);
  }
  void MarkAbrupt(AbruptKind kind) {
    termination = ControlTermination::kAbrupt;
    abrupt = kind;
  }
  // An empty Commit may still represent its preceding Before operation.
  // A nonterminal phase must not erase a known source completion.
  void ObserveOperation(const analysis::ValueOperation& op) {
    if (analysis::IsValueOperation<analysis::ValueReturn>(op)) MarkAbrupt(AbruptKind::kReturn);
    else if (analysis::IsValueOperation<analysis::ValueThrow>(op)) MarkAbrupt(AbruptKind::kThrow);
  }
  void ObserveBlock(const analysis::ValueProgram& graph, const analysis::WorkBlock& block) {
    if (block.op_count)
      ObserveOperation(graph.ops[block.first_op.value + block.op_count - 1].operation);
  }
};

// Summary of the reachable exits of an acyclic control view. Union is
// idempotent at joins; no exit lists or duplicated transfer sources.
// Protected describes the path, including a close followed by a normal
// successor. It must survive a union even when all leaves are returns.
class ControlCompletions {
 public:
  explicit ControlCompletions(const ControlVertex& vertex) {
    if (vertex.completion != ControlCompletion::kOrdinary || vertex.try_transfer ||
        vertex.acquires_iterator || vertex.prefix == ControlPrefixPlacement::kExcluded)
      bits_ |= kProtected;
    if (vertex.arc_count) return;
    switch (vertex.termination) {
      case ControlTermination::kNormal: bits_ |= kNormal; break;
      case ControlTermination::kExitless: bits_ |= kExitless; break;
      case ControlTermination::kAbrupt: bits_ |= Bit(vertex.abrupt); break;
    }
  }
  ControlCompletions() = default;
  void Include(ControlCompletions child) { bits_ |= child.bits_; }
  bool HasNormal() const { return bits_ & kNormal; }
  bool OnlyNormal() const { return (bits_ & ~kProtected) == kNormal; }
  bool Contains(AbruptKind kind) const { return bits_ & Bit(kind); }
  bool AllAbrupt() const {
    return !(bits_ & (kNormal | kExitless)) && (bits_ & kAbruptMask);
  }
  bool Protected() const { return bits_ & kProtected; }
  // Use the local completion for a single site, or the accumulated
  // suffix to exclude cleanup anywhere below the proposed region.
  bool AllowsLinearRegion(const ControlVertex& site) const {
    return !Protected() && site.prefix == ControlPrefixPlacement::kLinear &&
        !site.lexical_store && !site.yield_return_test;
  }
 private:
  static constexpr std::uint8_t Bit(AbruptKind kind) {
    return static_cast<std::uint8_t>(1U << static_cast<unsigned>(kind));
  }
  static constexpr std::uint8_t kNormal = 1U << 5;
  static constexpr std::uint8_t kExitless = 1U << 6;
  static constexpr std::uint8_t kProtected = 1U << 7;
  static constexpr std::uint8_t kAbruptMask = kNormal - 1;
  std::uint8_t bits_ = 0;
};
static_assert(sizeof(ControlCompletions) == 1);
// Like the adjacency view, this borrows an already-checked ValueProgram.
inline ControlTermination BlockTermination(const analysis::ValueProgram& graph,
                                           const analysis::WorkBlock& block) {
  ControlVertex vertex{};
  vertex.ObserveBlock(graph, block);
  return vertex.termination;
}
struct ControlLink {
  ControlNodeId source;
  ControlNodeId target;
  analysis::FlowEdgeKind kind;
  std::uint8_t successor;
};
struct ControlProjection {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::span<const ControlVertex> nodes;
  std::span<const ControlLink> arcs;
};
// Borrowed adjacency only. Projection IDs never implicitly become ValueProgram
// IDs; the projection owner retains the mapping back to phases/real edges.
// Both normal and projected loop discovery use this view, without constructing
// a ValueProgram containing synthetic operations or erased exception phases.
class ControlGraphView {
 public:
  explicit ControlGraphView(const analysis::ValueProgram& graph) : source_(&graph) {}
  ControlGraphView(analysis::ValueProgram&&) = delete;
  explicit ControlGraphView(ControlProjection projection) : source_(projection) {}
  ControlViewKind Kind() const {
    return std::holds_alternative<const analysis::ValueProgram*>(source_)
        ? ControlViewKind::kNormal : ControlViewKind::kProjection;
  }
  const analysis::ValueProgram* NormalSource() const {
    if (const auto* source = std::get_if<const analysis::ValueProgram*>(&source_)) return *source;
    return nullptr;
  }
  analysis::IrRevision Revision() const {
    if (const auto* graph = std::get_if<const analysis::ValueProgram*>(&source_)) return (*graph)->revision;
    return std::get<ControlProjection>(source_).revision;
  }
  analysis::CfgRevision CfgRevision() const {
    if (const auto* graph = std::get_if<const analysis::ValueProgram*>(&source_)) return (*graph)->cfg_revision;
    return std::get<ControlProjection>(source_).cfg_revision;
  }
  std::size_t NodeCount() const {
    if (const auto* graph = std::get_if<const analysis::ValueProgram*>(&source_)) return (*graph)->blocks.size();
    return std::get<ControlProjection>(source_).nodes.size();
  }
  std::size_t ArcCount() const {
    if (const auto* graph = std::get_if<const analysis::ValueProgram*>(&source_)) return (*graph)->edges.size();
    return std::get<ControlProjection>(source_).arcs.size();
  }
  // Topology-only consumers need no operation or completion facts.
  // This range borrows the same arc IDs as Node in either view.
  struct ArcRange {
    ControlArcId first_arc;
    std::uint8_t arc_count;
  };
  ArcRange Successors(ControlNodeId id) const {
    if (const auto* graph = NormalSource()) {
      const auto& block = graph->blocks[id.value];
      return {{block.first_edge.value}, block.edge_count};
    }
    const auto& vertex = std::get<ControlProjection>(source_).nodes[id.value];
    return {vertex.first_arc, vertex.arc_count};
  }
  ControlVertex Node(ControlNodeId id) const {
    if (const auto* graph = std::get_if<const analysis::ValueProgram*>(&source_)) {
      const auto& block = (*graph)->blocks[id.value];
      ControlVertex vertex{{block.first_edge.value}, block.edge_count};
      vertex.ObserveBlock(**graph, block);
      return vertex;
    }
    return std::get<ControlProjection>(source_).nodes[id.value];
  }
  // Normal input may retain removed origin-only operations after a return.
  // Consumers inspecting executable completion must skip those records. The
  // projection owns its completion fact and has no borrowed operation range.
  std::span<const analysis::ValueOp> Operations(ControlNodeId id) const {
    if (const auto* graph = std::get_if<const analysis::ValueProgram*>(&source_)) {
      const auto& block = (*graph)->blocks[id.value];
      return std::span{(*graph)->ops}.subspan(block.first_op.value, block.op_count);
    }
    return {};
  }
  ControlLink Arc(ControlArcId id) const {
    if (const auto* graph = std::get_if<const analysis::ValueProgram*>(&source_)) {
      const auto& edge = (*graph)->edges[id.value];
      return {{edge.source.value}, {edge.target.value}, edge.kind, edge.successor};
    }
    return std::get<ControlProjection>(source_).arcs[id.value];
  }
 private:
  std::variant<const analysis::ValueProgram*, ControlProjection> source_;
};
}  // namespace abcd::source
#endif
