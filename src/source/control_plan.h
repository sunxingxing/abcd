// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONTROL_PLAN_H_
#define ABCD_SOURCE_CONTROL_PLAN_H_

#include "abcd/analysis/value_ir.h"
#include "loop_forest.h"
#include <memory>
#include "abcd/source/control_failure.h"

#include "abcd/source/source_ids.h"

namespace abcd::source {
struct ControlArms {
  std::optional<ControlId> taken;
  std::optional<ControlId> fallthrough;
  bool operator==(const ControlArms&) const = default;
};
enum class LoopTransferKind : std::uint8_t { kBreak, kContinue };
struct LoopControl { LoopId loop; bool operator==(const LoopControl&) const = default; };
using ControlTransferSource = std::variant<analysis::EdgeId, LoopId>;
struct LoopTransfer {
  LoopId loop;
  LoopTransferKind kind;
  // A real CFG edge, or the normal exit of a nested loop wrapper.
  ControlTransferSource source;
  bool operator==(const LoopTransfer&) const = default;
};
// No operation/definition is emitted at this epsilon port. Its source edge
// still enters the original inert block; verification proves the bypass has
// no input, output, exceptional or lexical-activation observation.
struct ControlForward {
  analysis::WorkBlockId block;
  analysis::EdgeId incoming;
  auto operator<=>(const ControlForward&) const = default;
};
struct IteratorScopeControl { IteratorProtocolId protocol; auto operator<=>(const IteratorScopeControl&) const = default; };
struct SwitchPort { std::uint32_t port; auto operator<=>(const SwitchPort&) const = default; };
struct ForwardScopeId { std::uint32_t value; bool operator==(const ForwardScopeId&) const = default; };
struct RegionControl { ForwardScopeId scope; bool operator==(const RegionControl&) const = default; };
// An edge exit executes that original edge's transfers before leaving. A block
// exit is a normal terminal port, never a replacement for return or throw.
// LoopId identifies a nested wrapper continuation, never an original edge.
using RegionTransferSource=std::variant<analysis::EdgeId,analysis::WorkBlockId,LoopId>;
struct RegionTransfer {
  ForwardScopeId scope;
  RegionTransferSource source;
  bool operator==(const RegionTransfer&) const = default;
};
using ControlSynthetic = std::variant<std::monostate, LoopControl, LoopTransfer, ControlForward, SwitchPort, IteratorScopeControl, RegionControl, RegionTransfer>;
struct SwitchRegions;
struct ForwardRegions;
// An original single-entry evaluation path and its ending condition, entered
// only when the current test misses the shared arm. Original arcs remain in
// PlacedEdge; a final private fallback stays in the last condition's other arm.
// This is control ownership, not permission to inline its effects/phi copies.
enum class DecisionPrefix : std::uint8_t { kLinear, kRegion };
struct ControlDecision {
  ControlId evaluate;
  bool evaluate_on_taken;
  bool shared_on_taken;
  ControlId join;
  // Absent for an adjacent predicate; otherwise the end of a single-entry
  // evaluation prefix. A region prefix can contain nested arms, with its
  // top-level continuation explicitly pointing to this predicate boundary.
  std::optional<ControlId> predicate;
  DecisionPrefix prefix = DecisionPrefix::kLinear;
  // The checked suffix contains a lexical initializer on a predicate's miss
  // path. Its evaluation statements share a lexical scope with the fallback.
  bool declaration = false;
  bool operator==(const ControlDecision&) const = default;
};
struct ControlNode {
  analysis::WorkBlockId block;
  std::optional<ControlArms> arms;
  std::optional<ControlId> next;
  ControlSynthetic synthetic;
  std::optional<ControlDecision> decision;
  bool operator==(const ControlNode&) const = default;
};
// A one-sided branch may guard another test only if the skipped edge
// reaches the very same physical continuation. For a disjunction this
// is the last miss, not the edge that evaluates the next operand.
struct DecisionEnd {
  const ControlNode* last;
  bool taken;
  std::optional<ControlId> Fallback() const {
    return taken ? last->arms->fallthrough : last->arms->taken;
  }
};

inline std::optional<ControlId> GuardBody(const ControlNode& node) {
  if (!node.arms || !std::holds_alternative<std::monostate>(node.synthetic) ||
      node.arms->taken.has_value() == node.arms->fallthrough.has_value()) return {};
  return node.arms->taken ? node.arms->taken : node.arms->fallthrough;
}

struct ControlLoop {
  analysis::WorkBlockId header;
  std::optional<LoopId> parent;
  ControlId body;
  ControlId wrapper;
  std::optional<analysis::WorkBlockId> exit;
  bool operator==(const ControlLoop&) const = default;
};
enum class EdgePlacement : std::uint8_t { kNext, kTaken, kFallthrough, kJoin };
struct PlacedEdge {
  analysis::EdgeId edge;
  ControlId owner;
  EdgePlacement placement;
  bool operator==(const PlacedEdge&) const = default;
};
struct ControlPlan {
  ControlViewKind view = ControlViewKind::kNormal;
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  ControlId entry;
  std::vector<ControlNode> nodes;
  std::vector<PlacedEdge> edges;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  std::vector<ControlLoop> loops;
  std::vector<ControlForward> forwarding;
  std::shared_ptr<const SwitchRegions> switches;
  std::shared_ptr<const ForwardRegions> forward_regions;
};
enum class ControlError : std::uint8_t {
  kInvalidGraph, kRevision, kCycle, kCrossEntry, kUncoveredBlock, kWorkLimit, kResourceLimit,
  kIrreducible, kLoopExits
};
struct ControlFailure {
  ControlError kind;
  std::variant<ControlOwnershipError, DecisionContinuationError> cause;
  ControlOwnershipEvidence control;
};
using ControlResult = std::variant<ControlPlan, ControlError, ControlFailure>;
// The original first store and an earlier closure creation that must resolve
// that declaration. These are layout requirements, not CFG edges or permission
// to move either operation or to remove lexical initialization.
struct ControlScopeDemand {
  analysis::WorkBlockId declaration, capture;
};
// Forward ordering must enclose every escaping capture of this declaration.
// The sites are placement constraints and do not add executable transfers.
struct ForwardCaptureScopeDemand {
  analysis::WorkBlockId declaration;
  std::span<const analysis::WorkBlockId> captures;
};
// A checked cell access needs the activation containing its declaration.
// The header identifies a loop in this projection. The access is a physical
// phase, which must be mapped back through the selected protocol projection.
struct ControlLoopScopeDemand {
  ControlNodeId header;
  analysis::WorkBlockId access;
  // An allocation on an elective exit prefix must stay outside this loop.
  bool outside = false;
};
using LexicalScopeDemand = std::variant<ForwardCaptureScopeDemand, ControlLoopScopeDemand>;
inline ControlError ControlResultError(const ControlResult& result) {
  if (const auto* error = std::get_if<ControlError>(&result)) return *error;
  return std::get<ControlFailure>(result).kind;
}
// Requires the verified normal ValueProgram, not old SemanticRegionTree/AST.
// A natural loop has at most one ordinary continuation. Other recoverable
// exits in normal control use original-edge transfers to forward labels.
// Early function exits and single-entry shared-arm decision chains are allowed.
// Acyclic shared suffixes can use labelled forward regions. Irreducible loops
// and unsupported loop exits remain typed refusals, never duplicated subgraphs.
[[nodiscard]] ControlResult BuildControlPlan(
    const analysis::ValueProgram& graph);
[[nodiscard]] ControlResult BuildControlPlan(const analysis::ValueProgram& graph, std::span<const ControlScopeDemand> scopes);
// Independent original-edge/region ownership check. Forward loop plans replay
// their original-edge projection before checking the supplied layout.
[[nodiscard]] std::variant<std::uint64_t, ControlError> VerifyControlPlan(
    const analysis::ValueProgram& graph, const ControlPlan& plan);
}  // namespace abcd::source
#endif
