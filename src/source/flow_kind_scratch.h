// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_KIND_SCRATCH_H_
#define ABCD_SOURCE_FLOW_KIND_SCRATCH_H_

#include "../phase_arena.h"
#include "recovery_flow.h"
#include "flow_constants.h"

namespace abcd::source {
// One planner owns this storage. Only detached physical templates and capacity survive.
// No result, tree pointer or candidate-specific proof escapes through it.
struct FlowKindScratch {
  // Detached physical edges are templates, not proof of connectivity.
  // Link checks both endpoints and both new heads before keeping a row.
  // Event templates must match the entire fresh payload before reuse.
  struct GraphStorage {
    decltype(RecoveryFlow::edges) edges;
    decltype(RecoveryFlow::events) events;
    decltype(RecoveryFlow::definitions) definitions;
    decltype(RecoveryFlow::references) references;
    decltype(RecoveryFlow::actions) actions;
    decltype(RecoveryFlow::normal_exits) normal_exits;
    decltype(RecoveryFlow::original_actions) original_actions;
    decltype(RecoveryFlow::original_results) original_results;
    decltype(RecoveryFlow::statements) statements;
    decltype(RecoveryFlow::expressions) expressions;
    decltype(RecoveryFlow::value_uses) value_uses;
    decltype(RecoveryFlow::expression_owners) expression_owners;
    decltype(RecoveryFlow::statement_semantics) statement_semantics;
    decltype(RecoveryFlow::statement_order) statement_order;
    decltype(RecoveryFlow::original_effects) original_effects;
    decltype(RecoveryFlow::original_phases) original_phases;
    decltype(RecoveryFlow::original_exceptions) original_exceptions;
    decltype(RecoveryFlow::original_handlers) original_handlers;
    decltype(RecoveryFlow::original_controls) original_controls;
    decltype(RecoveryFlow::bindings) bindings;
    decltype(RecoveryFlow::discarded) discarded;
    decltype(RecoveryFlow::names) names;

    void Retire(RecoveryFlow& flow) {
      events.swap(flow.events);
      edges.swap(flow.edges);
      Exchange(flow, [](auto& buffer, auto& rows) {
        rows.clear();
        buffer.swap(rows);
      });
    }
    void Supply(RecoveryFlow& fresh) {
      fresh.events.swap(events);
      fresh.edges.swap(edges);
      Exchange(fresh, [](auto& buffer, auto& rows) { buffer.swap(rows); });
    }
   private:
    template<class Swap>
    void Exchange(RecoveryFlow& flow, Swap swap) {
      swap(definitions, flow.definitions);
      swap(references, flow.references);
      swap(actions, flow.actions);
      swap(normal_exits, flow.normal_exits);
      swap(original_actions, flow.original_actions);
      swap(original_results, flow.original_results);
      swap(statements, flow.statements);
      swap(expressions, flow.expressions);
      swap(value_uses, flow.value_uses);
      swap(expression_owners, flow.expression_owners);
      swap(statement_semantics, flow.statement_semantics);
      swap(statement_order, flow.statement_order);
      swap(original_effects, flow.original_effects);
      swap(original_phases, flow.original_phases);
      swap(original_exceptions, flow.original_exceptions);
      swap(original_handlers, flow.original_handlers);
      swap(original_controls, flow.original_controls);
      swap(bindings, flow.bindings);
      swap(discarded, flow.discarded);
      swap(names, flow.names);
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
  struct ProofArc { NodeId target; FlowLink next; };
  std::pmr::vector<ProofArc> proofs{&arena};
  std::pmr::vector<FlowLink> proof_heads{&arena};
  struct Dependency {
    NodeId source, target;
    FlowLink definition, next, guarded_next, input_next;
    FlowLink edge;
    bool user_code;
    DependencyKind kind;
  };
  // Keep hot scheduling flags together. The worklist is worker-private.
  struct NodeState {
    bool queued : 1 = false;
    bool changed : 1 = false;
    bool propagated : 1 = false;
    bool kinds_dirty : 1 = false;
    bool truth_dirty : 1 = false;
    bool settled : 1 = false;
    bool resolved : 1 = false;
    bool canonical : 1 = false;
  };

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
  std::pmr::vector<std::uint8_t> original_entries{&arena}, effect_demand{&arena}, normal_stores{&arena};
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
