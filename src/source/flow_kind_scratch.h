// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_KIND_SCRATCH_H_
#define ABCD_SOURCE_FLOW_KIND_SCRATCH_H_

#include "../phase_arena.h"
#include "recovery_flow.h"
#include "flow_constants.h"

namespace abcd::source {
// One planner owns this storage. Only capacity survives between solves.
// No result, tree pointer or candidate-specific proof escapes through it.
struct FlowKindScratch {
  // Only detached, empty arenas can cross a revision. In particular the
  // graph owner, links, activity counters and scope proofs never move here.
  struct GraphStorage {
    decltype(RecoveryFlow::events) events;
    decltype(RecoveryFlow::edges) edges;
    decltype(RecoveryFlow::definitions) definitions;
    decltype(RecoveryFlow::references) references;
    decltype(RecoveryFlow::actions) actions;
    decltype(RecoveryFlow::normal_exits) normal_exits;
    decltype(RecoveryFlow::original_actions) original_actions;
    decltype(RecoveryFlow::original_results) original_results;

    void Retire(RecoveryFlow& flow) {
      const auto take = [](auto& buffer, auto& rows) {
        rows.clear();
        buffer.swap(rows);
      };
      take(events, flow.events);
      take(edges, flow.edges);
      take(definitions, flow.definitions);
      take(references, flow.references);
      take(actions, flow.actions);
      take(normal_exits, flow.normal_exits);
      take(original_actions, flow.original_actions);
      take(original_results, flow.original_results);
    }
    void Supply(RecoveryFlow& fresh) {
      fresh.events.swap(events);
      fresh.edges.swap(edges);
      fresh.definitions.swap(definitions);
      fresh.references.swap(references);
      fresh.actions.swap(actions);
      fresh.normal_exits.swap(normal_exits);
      fresh.original_actions.swap(original_actions);
      fresh.original_results.swap(original_results);
    }
  } graph;
  // Only the allocation survives. Resolve every row for each proposal.
  std::vector<FlowValueEquation> equations;
  // This planner never leaves its worker. Only private scratch rows use
  // the arena. Graph storage and published solver products keep ownership.
  PhaseArena arena;
  struct NodeId { std::uint32_t value; };
  enum class DependencyKind : std::uint8_t { kValue, kNumeric, kProvenance, kReadiness, kEffects, kControl };
  struct Guard { FlowLink edge; bool user_code = false; };
  struct Constant { NodeId target; NormalValueDomain value; Guard guard; FlowLink next; };
  struct Invalidation { NodeId target; Guard guard; FlowLink next; };
  std::pmr::vector<Constant> constants{&arena};
  std::pmr::vector<Invalidation> invalidations{&arena};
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
    explicit Dependencies(PhaseArena& memory) : blocks_(&memory) {}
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
    std::pmr::vector<std::pmr::vector<Dependency>> blocks_;
    std::size_t size_ = 0;
  };

  enum class ValueOccurrence : std::uint8_t { kUnmodeled, kRead, kNumeric };
  struct EdgeInputs { FlowLink dependencies, constants, invalidations; };
  // Reconstruct every element, including after an interrupted solve. Nothing
  // moved into FlowNormalKinds may borrow these arrays.
  template<class T>
  static std::pmr::vector<T>& Fresh(std::pmr::vector<T>& rows, std::size_t count = 0) {
    rows.clear();
    rows.resize(count);
    return rows;
  }
  std::pmr::vector<analysis::ValueKinds> entries{&arena}, original_results{&arena};
  std::pmr::vector<ValueOccurrence> occurrences{&arena};
  std::pmr::vector<std::uint8_t> original_entries{&arena}, resolved{&arena}, effect_demand{&arena}, normal_stores{&arena};
  std::pmr::vector<FlowOptionalId<ExprId>> value_operands{&arena};
  std::pmr::vector<EdgeInputs> edge_inputs{&arena};
  std::pmr::vector<FlowLink> incoming{&arena}, observer_next{&arena};
  std::pmr::vector<std::size_t> missing{&arena};
  std::pmr::vector<FlowEventEffects> effects{&arena};
  std::pmr::vector<ExpressionEvaluation> assignments{&arena};
  std::pmr::vector<std::optional<NodeId>> captured_nodes{&arena}, catch_values{&arena}, catch_entries{&arena};
  std::pmr::vector<FlowDefinitionId> catch_roots{&arena};
  enum class InitializationState : std::uint8_t {kUnreachable=0,kUninitialized=1,kInitialized=2,kMixed=3};
  enum class StoreRetention : std::uint8_t {kObservable,kPrivateAssignment,kInitialization};
  struct InitializationLink {FlowLink source_next,completion_next;};
  std::pmr::vector<InitializationState> initialization_states{&arena};
  std::pmr::vector<StoreRetention> store_retention{&arena};
  std::pmr::vector<InitializationLink> initialization_links{&arena};
  std::pmr::vector<FlowLink> initialization_heads{&arena}, initialization_edges{&arena}, observers{&arena};

  void Reset(std::size_t count) {
    dependencies.Reset();
    nodes.clear();
    nodes.resize(count);
    heads.clear();
    heads.resize(count);
    pending.clear();
    pending.reserve(count);
  }
  std::pmr::vector<NodeState> nodes{&arena};
  std::pmr::vector<FlowLink> heads{&arena};
  std::pmr::vector<NodeId> pending{&arena};
  Dependencies dependencies{arena};
};
}  // namespace abcd::source
#endif
