// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_ENVIRONMENT_FRAMES_H_
#define ABCD_ANALYSIS_ENVIRONMENT_FRAMES_H_

#include "abcd/analysis/environment_index.h"
#include "abcd/analysis/exception_flow.h"

namespace abcd::analysis {
struct EnvironmentFrameId {
  std::uint32_t value;
  auto operator<=>(const EnvironmentFrameId&) const = default;
};
struct EnvironmentFrameEntry {
  auto operator<=>(const EnvironmentFrameEntry&) const = default;
};
struct EnvironmentFramePush {
  ExceptionNodeId phase;
  EnvironmentFrameId parent;
  std::uint16_t slots;
};
struct EnvironmentFramePop {
  ExceptionNodeId phase;
  EnvironmentFrameId frame;
};
struct EnvironmentFramePhi {
  ExceptionNodeId phase;
  std::uint32_t first_input = 0;
  std::uint32_t input_count = 0;
};
using EnvironmentFrameDefinition = std::variant<EnvironmentFrameEntry,
    EnvironmentFramePush, EnvironmentFramePop, EnvironmentFramePhi>;
struct EnvironmentFrameEdge {
  ExceptionNodeId source;
  std::uint8_t ordinal;
  ExceptionArcKind kind;
  auto operator<=>(const EnvironmentFrameEdge&) const = default;
};
struct EnvironmentFramePartition {
  std::vector<EnvironmentFrameEdge> nested;
  std::uint64_t work = 0;
};
struct EnvironmentFrameInput {
  std::variant<EnvironmentFrameEntry, EnvironmentFrameEdge> edge;
  EnvironmentFrameId value;
};
struct EnvironmentFrameAncestor {
  EnvironmentFrameId frame;
  CapturedDepth depth;
  auto operator<=>(const EnvironmentFrameAncestor&) const = default;
};
struct EnvironmentFrameSelectionPair {
  EnvironmentFrameAncestor original;
  EnvironmentFrameAncestor projected;
};
struct EnvironmentFrameAllocationPair {
  ExceptionNodeId original;
  ExceptionNodeId projected;
};
struct EnvironmentFrameJoinPair {
  EnvironmentFrameId original;
  EnvironmentFrameId projected;
  std::uint32_t case_count;
  // One entry per Inputs() row. The caller has proved that corresponding
  // executions enter the same case, even if the physical edges were split.
  std::span<const std::uint32_t> original_cases;
  std::span<const std::uint32_t> projected_cases;
};
struct EnvironmentFrameSelectionAlignment {
  // Sorted by original identity, with no duplicate original identities.
  std::span<const EnvironmentFrameAllocationPair> allocations;
  std::span<const EnvironmentFrameJoinPair> joins;
};
// Private-name operations read their name cell even when mutating an object.
// They are separate from ordinary lexical values and source binding reads.
enum class EnvironmentFrameAccessKind { kRead, kWrite, kPrivateName };
struct EnvironmentFrameCellAccess {
  EnvironmentFrameAccessKind kind;
  LexicalAddress address;
  bool operator==(const EnvironmentFrameCellAccess& other) const {
    return kind == other.kind && address.depth.value == other.address.depth.value &&
        address.slot.value == other.address.slot.value;
  }
};
enum class EnvironmentFrameObserver {
  kCreateFunction, kCreateClass, kCreateObject, kCreateArray, kAwait, kYield,
  kCurrentEnvironment, kDebugger, kCreatePrivateNames
};
// A Sendable class read selects an ancestor without addressing a lexical slot.
using EnvironmentFrameOperation = std::variant<EnvironmentFrameCellAccess, EnvironmentFrameObserver,
    SendableClassLoad>;
struct EnvironmentFrameObservation {
  ExceptionNodeId phase;
  EnvironmentFrameOperation operation;
  // The normalized selector may still depend on a runtime phi. A local
  // allocation value denotes the instance selected by the original SSA use.
  // A Sendable class read still needs an invocation owner for its SFunctionEnv.
  EnvironmentFrameAncestor ancestor;
};
enum class EnvironmentFrameError { kInput, kCorrespondence, kResourceLimit, kWorkLimit, kBinding };

// The current frame is one SSA value, independent of absolute lexical depth.
// Push defines a fresh frame over its input on Commit. Pop selects the actual
// parent of its input. A phi retains each original successor ordinal, including
// a backedge whose frame is selected by another phi. No path unfolding or
// physical allocation-site equivalence is implied. Binding addresses and source
// syntax require separate proofs.
class EnvironmentFrames {
 public:
  EnvironmentFrames(EnvironmentFrames&&) noexcept = default;
  EnvironmentFrames& operator=(EnvironmentFrames&&) noexcept = default;
  [[nodiscard]] static std::variant<EnvironmentFrames, EnvironmentFrameError>
  Build(const ExceptionFlow&);
  [[nodiscard]] std::variant<std::uint64_t, EnvironmentFrameError>
  Verify(const ExceptionFlow&) const;

  [[nodiscard]] static std::optional<EnvironmentFrameOperation> Observe(const SemanticOperation&);
  [[nodiscard]] std::optional<EnvironmentFrameId> Before(ExceptionNodeId phase) const;
  [[nodiscard]] std::optional<EnvironmentFrameId> After(ExceptionNodeId phase) const;
  // Check all reaching operands, including loop-carried phis, after
  // normalizing consumed locals. Does not identify the actual entry object.
  [[nodiscard]] std::variant<std::uint64_t, EnvironmentFrameError> VerifyEntryFrames(
      std::span<const ExceptionNodeId>) const;
  // Verify one invocation-relative ancestor for every reaching selector.
  // The caller still establishes the actual entry frame supplied at invocation.
  [[nodiscard]] std::variant<std::uint64_t, EnvironmentFrameError> VerifyEntryAncestors(
      std::span<const EnvironmentFrameAncestor>, CapturedDepth) const;
  // Identity of a known local frame at this use, after normalizing earlier
  // pops. A phi or caller-owned ancestor supplies no allocation witness.
  [[nodiscard]] std::optional<ExceptionNodeId> AllocationBefore(ExceptionNodeId phase) const;
  // A creator can capture the installation frame through a known local
  // prefix. An unknown join or entry-relative tail supplies no distance.
  // The caller still matches dynamic visits to the allocation and creation.
  [[nodiscard]] std::optional<CapturedDepth> DistanceToAllocation(
      ExceptionNodeId before, ExceptionNodeId allocation) const;
  [[nodiscard]] const EnvironmentFrameDefinition& Definition(EnvironmentFrameId id) const {
    return definitions_[id.value];
  }
  [[nodiscard]] std::span<const EnvironmentFrameInput> Inputs(EnvironmentFrameId) const;
  // Compare incoming depths relative to their common tail, or solve exact
  // depth equations back to the invocation entry if tails differ. The
  // partition requires independent replay of each observation and binding.
  [[nodiscard]] std::variant<EnvironmentFramePartition, EnvironmentFrameError>
  NestedExceptionArrivals(const ExceptionFlow&, ExceptionNodeId) const;
  [[nodiscard]] std::size_t Size() const { return definitions_.size(); }
  [[nodiscard]] std::span<const EnvironmentFrameObservation> Observations() const { return observations_; }
  // Rebase an encoded slot address or a callee's entry-relative capture
  // over an observed creator frame. Returns a selector, not a value kind
  // or a proof that a runtime-selected frame contains an initialized slot.
  [[nodiscard]] std::variant<EnvironmentFrameAncestor, EnvironmentFrameError>
  ResolveCell(EnvironmentFrameAncestor, CapturedDepth, LexicalSlot) const;
  // Prove that the selected frames and all their parents exclude every
  // instance of one local allocation in this invocation. The walk normalizes
  // known pushes/pops and proves the remaining phi equations by induction.
  // A shallower cyclic obligation refuses the proof. This is an absence
  // result, independent of whether a particular environment access is valid.
  [[nodiscard]] std::variant<std::uint64_t, EnvironmentFrameError>
  VerifyAllocationAbsent(ExceptionNodeId allocation, std::span<const EnvironmentFrameAncestor>) const;
  // The caller establishes corresponding dynamic visits to the numbered
  // phases and edges, and a shared invocation entry environment. Each pair
  // then denotes the same allocation instance or entry-relative ancestor.
  // This proves selection when defined. Slot contents, frame effect coverage
  // and definedness of intervening operations require their own proofs.
  [[nodiscard]] std::variant<std::uint64_t, EnvironmentFrameError>
  VerifySelectionProjection(const EnvironmentFrames& projected,
      std::span<const EnvironmentFrameSelectionPair>) const;
  // Same physical graph as VerifySelectionProjection, including the parents
  // and slot capacity of every selected frame.
  [[nodiscard]] std::variant<std::uint64_t, EnvironmentFrameError>
  VerifyAncestorChainProjection(const EnvironmentFrames& projected,
      std::span<const EnvironmentFrameSelectionPair>) const;
  // For independently aligned layouts. Each visited join must cover all its
  // inputs on both sides. The solver checks that each case selects one ancestor
  // on each side, then compares those ancestors under the supplied alignment.
  [[nodiscard]] std::variant<std::uint64_t, EnvironmentFrameError>
  VerifyAlignedSelections(const EnvironmentFrames& projected,
      std::span<const EnvironmentFrameSelectionPair>, const EnvironmentFrameSelectionAlignment&) const;
  // Compare each selected frame and every parent, including slot capacity.
  // A creator can use this when a descendant selects deeper ancestors on
  // reentry. The caller owns slot values and the shared ambient environment.
  [[nodiscard]] std::variant<std::uint64_t, EnvironmentFrameError>
  VerifyAlignedAncestorChains(const EnvironmentFrames& projected,
      std::span<const EnvironmentFrameSelectionPair>, const EnvironmentFrameSelectionAlignment&) const;
  [[nodiscard]] std::size_t AllocatedBytes() const;

 private:
  EnvironmentFrames() = default;
  using State = std::optional<EnvironmentFrameId>;
  struct Phase {
    State before, after;
  };
  struct Anchor {
    EnvironmentFrameAncestor ancestor;
    std::optional<EnvironmentId> local;
  };
  struct LocalFrame {
    EnvironmentFrameId frame;
    EnvironmentFrameAncestor tail;
  };
  std::vector<Phase> phases_;
  std::vector<EnvironmentFrameDefinition> definitions_;
  std::vector<EnvironmentFrameInput> inputs_;
  std::vector<Anchor> anchors_;
  std::vector<LocalFrame> local_frames_;
  std::optional<EnvironmentIndex> ancestry_;
  std::vector<EnvironmentFrameObservation> observations_;
  [[nodiscard]] std::variant<std::uint64_t, EnvironmentFrameError>
  BuildObservations(const ExceptionFlow&);
  [[nodiscard]] std::variant<EnvironmentFrameAncestor, EnvironmentFrameError>
  SelectAncestor(EnvironmentFrameAncestor, CapturedDepth) const;
  template<class Selections>
  [[nodiscard]] std::variant<std::uint64_t, EnvironmentFrameError>
  VerifyEntryAncestorSelections(const Selections&, CapturedDepth) const;
  enum class SelectionExtent { kFrame, kAncestors };
  [[nodiscard]] std::variant<std::uint64_t, EnvironmentFrameError>
  CompareSelections(const EnvironmentFrames&, std::span<const EnvironmentFrameSelectionPair>,
      const EnvironmentFrameSelectionAlignment*, SelectionExtent) const;
};
}  // namespace abcd::analysis
#endif
