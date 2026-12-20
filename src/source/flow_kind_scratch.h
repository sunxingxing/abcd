// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_KIND_SCRATCH_H_
#define ABCD_SOURCE_FLOW_KIND_SCRATCH_H_

#include <algorithm>
#include <array>
#include <bit>
#include <memory>
#include <span>
#include "../phase_arena.h"
#include "recovery_flow.h"
#include "flow_constants.h"
#include "flow_traversal.h"
#include "flow_value_states.h"
#include "point_binding_index.h"
#include "recovery_projection.h"

namespace abcd::source {
// One planner owns this storage. Only detached physical templates and capacity survive.
// No result, tree pointer or candidate-specific proof escapes through it.
struct FlowKindStorage {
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
    decltype(RecoveryFlow::normal_kinds) normal_kinds;
    decltype(RecoveryFlow::normal_truths) truth_prefix;
    decltype(RecoveryFlow::original_actions) original_actions;
    decltype(RecoveryFlow::original_results) original_results;
    decltype(RecoveryFlow::statements) statements;
    decltype(RecoveryFlow::expressions) expressions;
    decltype(RecoveryFlow::value_uses) value_uses;
    decltype(RecoveryFlow::statement_semantics) statement_semantics;
    decltype(RecoveryFlow::statement_order) statement_order;
    decltype(RecoveryFlow::original_effects) original_effects;
    decltype(RecoveryFlow::original_phases) original_phases;
    decltype(RecoveryFlow::original_exceptions) original_exceptions;
    decltype(RecoveryFlow::original_handlers) original_handlers;
    decltype(RecoveryFlow::original_controls) original_controls;
    decltype(RecoveryFlow::bindings) bindings;
    decltype(RecoveryFlow::discarded) discarded;
    decltype(RecoveryFlow::properties) properties;
    decltype(RecoveryFlow::property_initializers) property_initializers;
    decltype(RecoveryFlow::argument_carriers) argument_carriers;
    decltype(RecoveryFlow::aggregates) aggregates;
    decltype(RecoveryFlow::snapshot_slots) snapshot_slots;
    decltype(RecoveryFlow::invocation_values) invocation_values;
    decltype(RecoveryFlow::original_invocations) original_invocations;
    decltype(RecoveryFlow::original_regions) original_regions;
    decltype(RecoveryFlow::original_exception_evaluations) original_exception_evaluations;
    decltype(RecoveryFlow::original_cell_references) original_cell_references;
    decltype(RecoveryFlow::original_cell_units) original_cell_units;
    decltype(RecoveryFlow::expression_transports) expression_transports;
    decltype(RecoveryFlow::loops) loops;
    decltype(RecoveryFlow::enumerations) enumerations;
    decltype(RecoveryFlow::class_initializations) class_initializations;
    decltype(RecoveryFlow::derived_constructions) derived_constructions;
    decltype(RecoveryFlow::derived_bindings) derived_bindings;
    decltype(RecoveryFlow::parameter_defaults) parameter_defaults;
    decltype(RecoveryFlow::parameter_expression_events) parameter_expression_events;
    decltype(RecoveryFlow::parameter_guards) parameter_guards;
    decltype(RecoveryFlow::captured_inputs) captured_inputs;
    decltype(RecoveryFlow::unit_captures) unit_captures;
    decltype(RecoveryFlow::names) names;
    decltype(RecoveryFlow::binding_presence) binding_presence;
    decltype(RecoveryFlow::source_shadows) source_shadows;
    SourceNameIndex source_names;
    decltype(FlowScopes::events) scope_events;
    decltype(FlowScopes::loop_events) loop_scope_events;

    void ForgetTemplates() {
      events.clear();
      edges.clear();
      truth_prefix.clear();
    }
    void Retire(RecoveryFlow& flow) {
      // Neither the lexical forest nor candidate loop membership belongs
      // to the worker. Keep only unpopulated activation columns.
      if (flow.scopes) {
        const auto reclaim = [](auto& buffer, auto& rows) {
          if (rows.capacity() > buffer.capacity()) {
            rows.clear();
            buffer.swap(rows);
          }
        };
        reclaim(scope_events, flow.scopes->events);
        reclaim(loop_scope_events, flow.scopes->loop_events);
        flow.scopes.reset();
      }
      if (flow.source_names) {
        auto& index = *flow.source_names;
        index.ranges.clear();
        index.precision.clear();
        index.enclosing.clear();
        index.scope_peer.clear();
        source_names = std::move(index);
        flow.source_names.reset();
      }
      flow.normal_truths.clear();
      truth_prefix.swap(flow.normal_truths);
      events.swap(flow.events);
      edges.swap(flow.edges);
      Exchange(flow, [](auto& buffer, auto& rows) {
        rows.clear();
        buffer.swap(rows);
      });
    }
    // The builder decides whether there is a native loop after validating
    // the projection. Ordinary graphs leave that column available for a
    // later trial, even when the ordinary graph is still live.
    void SupplyScopes(FlowScopes& fresh, bool native) {
      fresh.events.swap(scope_events);
      if (native) fresh.loop_events.swap(loop_scope_events);
    }
    void Supply(RecoveryFlow& fresh) {
      // The builder consumes these empty columns before publishing names.
      if (source_names.precision.capacity()) fresh.source_names.emplace(std::move(source_names));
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
      swap(normal_kinds, flow.normal_kinds);
      swap(original_actions, flow.original_actions);
      swap(original_results, flow.original_results);
      swap(statements, flow.statements);
      swap(expressions, flow.expressions);
      swap(value_uses, flow.value_uses);
      swap(statement_semantics, flow.statement_semantics);
      swap(statement_order, flow.statement_order);
      swap(original_effects, flow.original_effects);
      swap(original_phases, flow.original_phases);
      swap(original_exceptions, flow.original_exceptions);
      swap(original_handlers, flow.original_handlers);
      swap(original_controls, flow.original_controls);
      swap(bindings, flow.bindings);
      swap(binding_presence, flow.binding_presence);
      swap(source_shadows, flow.source_shadows);
      swap(discarded, flow.discarded);
      swap(properties, flow.properties);
      swap(property_initializers, flow.property_initializers);
      swap(argument_carriers, flow.argument_carriers);
      swap(aggregates, flow.aggregates);
      swap(snapshot_slots, flow.snapshot_slots);
      swap(invocation_values, flow.invocation_values);
      swap(original_invocations, flow.original_invocations);
      swap(original_regions, flow.original_regions);
      swap(original_exception_evaluations, flow.original_exception_evaluations);
      swap(original_cell_references, flow.original_cell_references);
      swap(original_cell_units, flow.original_cell_units);
      swap(expression_transports, flow.expression_transports);
      swap(loops, flow.loops);
      swap(enumerations, flow.enumerations);
      swap(class_initializations, flow.class_initializations);
      swap(derived_constructions, flow.derived_constructions);
      swap(derived_bindings, flow.derived_bindings);
      swap(parameter_defaults, flow.parameter_defaults);
      swap(parameter_expression_events, flow.parameter_expression_events);
      swap(parameter_guards, flow.parameter_guards);
      swap(captured_inputs, flow.captured_inputs);
      swap(unit_captures, flow.unit_captures);
      swap(names, flow.names);
    }
  } graph;

  // A committed projection and a speculative one can be live together.
  // Allocate the second set only on a double return. It holds empty
  // columns, never an alternate physical template or a candidate proof.
  struct SpareColumns {
    GraphStorage graph;
    RecoveryExpressionFacts expressions;
    std::vector<std::uint8_t> initialized;
  };
  std::unique_ptr<SpareColumns> spare;

  // Detach only after all consumers of the old projection have retired.
  // A rejected trial may carry more rows than the next proposal.
  RecoveryExpressionFacts expression_storage;
  std::vector<std::uint8_t> work_reached, work_initialized;
  // The two liveness results can coexist. Their roots and validity differ.
  std::vector<std::uint8_t> live_definitions, demanded_definitions, retained_regions;
  FlowTraversal traversal;
  FlowValueStorage binding_storage;
  BindingWorkBuffers binding_buffers;
  std::vector<analysis::ValueKinds> work_values;
  std::vector<TruthDomains> work_truths;
  std::vector<std::uint8_t> work_edges;

  struct NodeId { std::uint32_t value; };
  // Sparse reverse subscriptions. Most binding and initialization nodes
  // already carry withdrawal on their value edges. Only allocate a page
  // for a real proof-only subscriber, never just for an inactive guard.
  class ProofUsers {
   public:
    explicit ProofUsers(std::pmr::memory_resource* memory)
        : heads_(memory), arcs_(memory) {}
    void Reset(std::size_t count) {
      count_ = count;
      heads_.Clear();
      arcs_.clear();
    }
    FlowLink First(NodeId source) const {
      return heads_.First(source.value);
    }
    void Subscribe(NodeId source, NodeId target) { Append(Head(source), target); }
    // Each dormant list is keyed by a physical completion whose emitting
    // event is the source. Different execution guards cannot be combined.
    void Append(FlowLink& head, NodeId target) {
      if (Same(head, target)) return;
      const FlowLink id{arcs_.size()};
      arcs_.push_back({target, head});
      head = id;
    }
    template<class SlotFor>
    void BindCommit(FlowTraversal& traversal, std::size_t point, FlowLink guard,
                    const SlotFor& slot_for, NodeId target) {
      if (traversal.BindDirectCommit(point, guard)) {
        slot_for(*guard) = FlowLink{target.value};
        return;
      }
      if (const auto prior = traversal.DirectCommit(point)) {
        // Two guards must remain separate, even for the same target.
        // Promote before requesting a new input row: it may move the
        // backing vector. Both lists will activate in execution order.
        auto& slot = slot_for(*prior);
        if (prior == guard && *slot == target.value) return;
        const NodeId first{*slot};
        traversal.PromoteCommit(point);
        slot.reset();
        Append(slot, first);
      }
      Append(slot_for(*guard), target);
    }
    template<class Invalidate>
    void ActivateCommit(FlowTraversal& traversal, std::size_t point, FlowLink& slot,
                        NodeId source, bool revoked, const Invalidate& invalidate) {
      if (!slot) return;
      if (!traversal[point].HasDirectCommit()) {
        Activate(slot, source, revoked, invalidate);
        return;
      }
      if (revoked) invalidate(NodeId{*slot});
      else traversal.ActivateCommit(point);
    }
    template<class Invalidate>
    void Activate(FlowLink& dormant, NodeId source, bool revoked, const Invalidate& invalidate) {
      if (!dormant) return;
      auto* head = revoked ? nullptr : &Head(source);
      while (dormant) {
        const auto item = dormant;
        auto& arc = arcs_[*item];
        dormant = arc.next;
        if (revoked) invalidate(arc.target);
        else {
          // Keep independently guarded observations separate. Only
          // Append can prove the original guard is identical.
          arc.next = *head;
          *head = item;
        }
      }
    }
    template<class Invalidate>
    void Withdraw(NodeId source, const Invalidate& invalidate) const {
      for (auto link = First(source); link; link = arcs_[*link].next)
        invalidate(arcs_[*link].target);
    }
   private:
    struct Arc { NodeId target; FlowLink next; };
    bool Same(FlowLink head, NodeId target) const {
      return head && arcs_[*head].target.value == target.value;
    }
    FlowLink& Head(NodeId source) { return heads_.Head(source.value, count_); }
    std::size_t count_ = 0;
    FlowTraversal::SparseHeads heads_;
    std::pmr::vector<Arc> arcs_;
  };
  ProofUsers worker_proofs{std::pmr::new_delete_resource()};
  enum class DependencyKind : std::uint8_t { kValue, kNumeric, kProvenance, kReadiness, kEffects, kControl };
  struct Dependency {
    NodeId source, target;
    FlowLink definition, next, guarded_next;
    FlowLink edge;
    DependencyKind kind;
  };
  // The worker retains storage but never a live link. Begin discards all
  // payloads, including after an exact replay of the physical traversal.
  // commits names a target when the emitting event has a direct route,
  // otherwise it heads a list of guarded proof arcs.
  struct EdgeInputs { FlowLink dependencies, constants, invalidations, forwards, callbacks, commits; };
  // One live edge in a page needs only its row ID. A second distinct
  // edge promotes that page to a direct map. The mask certifies every
  // lookup, including after reuse of a page by another physical range.
  class EdgeRowIndex {
    static constexpr std::size_t kWidth = 32;
    struct Entry {
      std::uint32_t revision = 0, mask = 0, slot = 0;
    };
    using Page = std::array<std::uint32_t, kWidth>;
   public:
    explicit EdgeRowIndex(std::pmr::memory_resource* memory)
        : directory_(memory), pages_(memory), inputs_(memory) {}
    void Begin(std::size_t count, std::size_t facts) {
      inputs_.clear();
      count_ = count;
      // Limit only the initial reservation to one page. Grow from actual
      // subscriptions, retaining the worker's capacity across methods.
      hint_ = std::min({facts, count / 4, kWidth});
      used_ = 0;
      if (++revision_ == 0) {
        directory_.clear();
        first_ = {};
        ++revision_;
      }
    }
    std::size_t size() const { return inputs_.size(); }
    EdgeInputs& operator[](std::size_t row) { return inputs_[row]; }
    FlowLink Find(std::uint32_t edge) const {
      if (inputs_.empty() || edge >= count_) return {};
      const auto page = edge / kWidth;
      if (page >= directory_.size() && page != first_page_) return {};
      const auto& entry = page < directory_.size() ? directory_[page] : first_;
      if (entry.revision != revision_ || !(entry.mask & Bit(edge))) return {};
      return FlowLink{Index(entry, edge)};
    }
    EdgeInputs& Bind(std::uint32_t edge) {
      if (edge >= count_) throw TreeStructureError::kOwnership;
      auto& entry = Ensure(edge / kWidth);
      const auto bit = Bit(edge);
      const bool fresh = entry.revision != revision_;
      if (!fresh && (entry.mask & bit)) return inputs_[Index(entry, edge)];

      const FlowLink id{inputs_.size()};
      const bool promote = !fresh && std::has_single_bit(entry.mask);
      if (promote && used_ == pages_.size()) pages_.emplace_back();
      if (!inputs_.capacity()) inputs_.reserve(hint_);
      auto& row = inputs_.emplace_back();
      // Publish only after both allocations succeed. Never copy a prior
      // candidate's guard payload, even on an exact ordinal match.
      if (fresh) {
        entry = {revision_, bit, *id};
      } else {
        if (promote) {
          pages_[used_][static_cast<unsigned>(std::countr_zero(entry.mask))] = entry.slot;
          entry.slot = used_++;
        }
        pages_[entry.slot][edge % kWidth] = *id;
        entry.mask |= bit;
      }
      return row;
    }
   private:
    Entry& Ensure(std::size_t page) {
      if (page < directory_.size()) return directory_[page];
      // Keep one outlying page inline even if a previous, smaller
      // candidate already left a directory. Only the second outlier
      // requires growing that directory and migrating the first entry.
      if (first_.revision != revision_) first_page_ = page;
      if (page == first_page_) return first_;
      directory_.resize(1 + (count_ - 1) / kWidth);
      directory_[first_page_] = first_;
      return directory_[page];
    }
    std::uint32_t Index(const Entry& entry, std::uint32_t edge) const {
      return std::has_single_bit(entry.mask) ? entry.slot : pages_[entry.slot][edge % kWidth];
    }
    static std::uint32_t Bit(std::uint32_t edge) { return std::uint32_t{1} << (edge % kWidth); }
    std::pmr::vector<Entry> directory_;
    std::pmr::vector<Page> pages_;
    std::pmr::vector<EdgeInputs> inputs_;
    Entry first_;
    std::uint32_t revision_ = 0, used_ = 0;
    std::size_t count_ = 0, hint_ = 0, first_page_ = 0;
  };
  EdgeRowIndex worker_edge_rows{std::pmr::new_delete_resource()};
  // Only blocks with independent storage may cross the arena rewind.
  using Blocks = std::pmr::vector<std::pmr::vector<Dependency>>;
  Blocks worker_blocks{std::pmr::new_delete_resource()};
  std::pmr::vector<NodeId> worker_pending{std::pmr::new_delete_resource()};
};

// Only the planner opts into cross-method reuse. Moving out of the slot
// gives a reentrant planner separate buffers. An exception destroys the
// checked-out rows with the planner instead of publishing a partial result.
struct FlowKindScratch : FlowKindStorage {
  void Acquire(FlowKindStorage& worker) {
    static_cast<FlowKindStorage&>(*this) = std::move(worker);
    dependencies.Use(worker_blocks);
    borrowed_ = true;
  }
  void Release(FlowKindStorage& worker) {
    ++solve_revision_;
    // Templates are meaningful only inside one method. All other graph
    // columns and expression rows were emptied by Retire before detaching.
    graph.ForgetTemplates();
    expression_storage.roots.clear();
    expression_storage.lexical.clear();
    expression_storage.evaluations.clear();
    work_reached.clear();
    work_initialized.clear();
    work_values.clear();
    work_truths.clear();
    work_edges.clear();
    binding_storage.Clear();
    traversal.Clear();
    dependencies.Detach();
    // Retire every edge binding before handing back the worker pages.
    worker_edge_rows.Begin(0, 0);
    worker_pending.clear();
    next_pending.value = UINT32_MAX;
    worker_proofs.Reset(0);
    aliases.DiscardPlan();
    borrowed_ = false;
    worker = std::move(static_cast<FlowKindStorage&>(*this));
  }
  void RetirePaths(std::optional<BindingPathIndex>& paths) {
    if (!paths) return;
    std::move(*paths).Retire(binding_buffers.paths);
    paths.reset();
  }
  void Supply(RecoveryProjection& fresh) {
    // A built graph always has an entry event. Supply takes that buffer
    // exclusively until Retire, including across worker handoff.
    if (!graph.events.capacity() && spare && spare->graph.events.capacity()) {
      spare->graph.Supply(fresh.flow);
      // Truths and scopes are borrowed later by the solver and builder.
      graph.truth_prefix.swap(spare->graph.truth_prefix);
      graph.scope_events.swap(spare->graph.scope_events);
      if (spare->graph.loop_scope_events.capacity() > graph.loop_scope_events.capacity())
        graph.loop_scope_events.swap(spare->graph.loop_scope_events);
      fresh.expressions = std::move(spare->expressions);
      work_initialized.swap(spare->initialized);
    } else {
      graph.Supply(fresh.flow);
      fresh.expressions = std::move(expression_storage);
    }
  }
  void Retire(RecoveryProjection& projection) {
    auto reached = projection.TakeReachability();
    if (reached.capacity() > work_reached.capacity()) work_reached.swap(reached);
    work_reached.clear();
    projection.initialized_reads.clear();
    const bool overlap = borrowed_ && graph.events.capacity();
    if (overlap && !spare) spare = std::make_unique<SpareColumns>();
    auto& initialized = overlap ? spare->initialized : work_initialized;
    initialized.swap(projection.initialized_reads);
    if (projection.binding_actions) {
      std::move(*projection.binding_actions).Retire(binding_buffers.actions);
      projection.binding_actions.reset();
    }
    RetirePaths(projection.paths_);
    auto& buffers = overlap ? spare->graph : graph;
    buffers.Retire(projection.flow);
    auto& rows = projection.expressions;
    rows.bindings.clear();
    rows.literals.clear();
    rows.normal_stores.clear();
    if (overlap) {
      // Preserve the latest physical template exactly as a single slot
      // would. All other columns are just independently owned capacity.
      graph.events.swap(buffers.events);
      graph.edges.swap(buffers.edges);
      if (buffers.loop_scope_events.capacity() > graph.loop_scope_events.capacity())
        graph.loop_scope_events.swap(buffers.loop_scope_events);
      buffers.ForgetTemplates();
      rows.roots.clear();
      rows.lexical.clear();
      rows.evaluations.clear();
      spare->expressions = std::move(rows);
    } else {
      // A complete canonical schedule overwrites every retained root,
      // lexical dependency and evaluation. Other schedules reset them.
      expression_storage = std::move(rows);
    }
  }
  // Only the allocation survives. Resolve every row for each proposal.
  std::vector<FlowValueEquation> equations;
  std::vector<ExprId> rebuilt_order;
  // This planner never leaves its worker. Only private scratch rows use
  // the arena. Graph storage and published solver products keep ownership.
  PhaseArena arena;
  struct Constant { NodeId target; NormalValueDomain value; FlowLink next; };
  struct Invalidation { NodeId target; FlowLink next; };
  std::pmr::vector<Constant> constants{&arena};
  std::pmr::vector<Invalidation> invalidations{&arena};
  ProofUsers local_proofs{&arena};
  ProofUsers& Proofs() { return borrowed_ ? worker_proofs : local_proofs; }
  // Keep hot scheduling flags together. The worklist is worker-private.
  struct NodeState {
    bool queued : 1 = false;
    bool changed : 1 = false;
    bool propagated : 1 = false;
    bool kinds_dirty : 1 = false;
    bool truth_dirty : 1 = false;
    bool resolved : 1 = false;
    // Only a dynamic equation can have lost part of its domain to an
    // original proof. Fixed rows are certified against the unrestricted value.
    enum class Result : std::uint8_t { kDynamic, kRestricted, kFixed, kCanonical };
    Result result : 2 = Result::kDynamic;
    bool Settled() const { return result == Result::kFixed || result == Result::kCanonical; }
    bool Canonical() const { return result == Result::kCanonical; }
  };

  // Preserve stable row IDs and never relocate a completed block. When a
  // smaller proposal follows a large one, reset only blocks actually used.
  class Dependencies {
   public:
    explicit Dependencies(PhaseArena& memory) : local_(&memory) {}
    void Use(Blocks& blocks) { blocks_ = &blocks; }
    void Detach() {
      for (std::size_t i = 0; i < used_; ++i) (*blocks_)[i].clear();
      size_ = used_ = 0;
      blocks_ = &local_;
    }
    std::size_t size() const { return size_; }
    void Reset() { size_ = 0; }
    Dependency& Append(Dependency row) {
      const auto index = size_ / kRows;
      if (size_ % kRows == 0) {
        if (index == blocks_->size()) blocks_->emplace_back();
        auto& block = (*blocks_)[index];
        block.clear();
        block.reserve(kRows);
        used_ = std::max(used_, index + 1);
      }
      ++size_;
      return (*blocks_)[index].emplace_back(std::move(row));
    }
    const Dependency& operator[](std::size_t index) const {
      return (*blocks_)[index / kRows][index % kRows];
    }

   private:
    static constexpr std::size_t kRows = 128;
    Blocks local_;
    Blocks* blocks_ = &local_;
    std::size_t used_ = 0;
    std::size_t size_ = 0;
  };

  // A candidate alias or literal may settle locally but must never
  // publish a fixed value into the method's immutable expression cone.
  enum class ValueOccurrence : std::uint8_t { kUnmodeled, kRead, kNumeric, kOverride };
  // A guarded identity transfer moves to the same use chain as binding
  // reads once its completion activates. The links belong to this solve.
  struct Forward {
    NodeId source, target;
    FlowLink next;
    bool bypass : 1 = false;
    bool common : 1 = false;
    bool mixed : 1 = false;
    bool alias : 1 = false;
    // Only the contiguous head prefix may have sampled a pending delta.
    bool sampled : 1 = false;
    // Only the first arm carries this bit during origin classification.
    bool pending_origin : 1 = false;
    // Valid only at the current head while its producer is queued.
    // Mixed consumers have sampled its value, never its proof state.
    bool closed_mixed : 1 = false;
  };
  // A guarded row is dormant until its completion opens. Only an actual
  // read or active transfer needs a source bucket in this candidate.
  FlowLink& ForwardHead(std::size_t fact, std::size_t facts) {
    if (forward_heads.empty()) forward_heads.resize(facts);
    return forward_heads[fact];
  }
  // Called only after unlinking a guarded identity transfer. Its guard,
  // grounding and first sample belong to the individual activation. Once
  // active, both value changes and proof loss use the same source bucket.
  // Check its head in constant time, never scan a high-fanout list.
  // Return whether an opening must sample its source. A queued source
  // may have changed since the prior activation, even on a duplicate link.
  bool SubscribeForward(FlowLink item, std::size_t expressions, std::size_t facts, bool source_queued) {
    auto& row = forwards[*item];
    if (row.source.value == row.target.value) return false;
    auto& head = ForwardHead(row.source.value - expressions, facts);
    if (head && forwards[*head].target.value == row.target.value) {
      // Only a mark at the current head proves this pending delta has
      // already been sampled. A stale mark deeper in the list cannot.
      return source_queued && !forwards[*head].sampled;
    }
    row.sampled = source_queued;
    row.next = head;
    head = item;
    return true;
  }
  // The list only grows at its head. One unmarked link cuts off every
  // older sample, so widening or revoking a queued fact costs O(1).
  void RefreshForward(std::size_t fact) {
    if (const auto head = forward_heads[fact]) {
      auto& row = forwards[*head];
      row.sampled = row.closed_mixed = false;
    }
  }
  FlowLink TakeForward(std::size_t fact, bool allow_closed = false) {
    auto item = forward_heads[fact];
    const bool closed = item && forwards[*item].closed_mixed;
    if (closed) forwards[*item].closed_mixed = false;
    while (item && forwards[*item].sampled) {
      auto& row = forwards[*item];
      row.sampled = false;
      item = row.next;
    }
    // Do not mark these rows sampled. That could uncover a stale sample
    // behind the old prefix barrier when a new delta arrives.
    if (closed && allow_closed)
      while (item && forwards[*item].mixed) item = forwards[*item].next;
    return item;
  }
  enum class ActionUse : std::uint8_t { kNone, kProof, kReadiness, kEffects };
  struct ExpressionState {
    ValueOccurrence occurrence : 2 = ValueOccurrence::kUnmodeled;
    bool base_equation : 1 = false;
    bool wakes_parent : 1 = false;
    bool dirty_input : 1 = false;
    bool wakes_effect : 1 = false;
    ActionUse action : 2 = ActionUse::kNone;
    bool WakesAction() const { return action == ActionUse::kReadiness || action == ActionUse::kEffects; }
  };
  // The tag prefix is the only column cleared on a warm reset. A root
  // has no payload. Parent and join payloads use the full 32-bit ID range.
  class AliasIndex {
   public:
    explicit AliasIndex(std::pmr::memory_resource* memory) : words_(memory) {}
    std::size_t size() const { return count_; }
    bool empty() const { return !count_; }
    void DiscardPlan() { published_ = false; }
    void PublishPlan() { published_ = true; }
    [[nodiscard]] bool HasPlan() const { return published_; }
    void Reset(std::size_t count) {
      DiscardPlan();
      const auto tags = count / 16 + (count % 16 != 0);
      // Keep constructed slots through shrink/regrowth, even across an
      // alias-free proposal. Resize zeroes any newly constructed suffix.
      const auto old = words_.size();
      if (count + tags > old) words_.resize(count + tags);
      std::fill_n(words_.begin(), std::min(tags, old), std::uint32_t{0});
      count_ = count;
      offset_ = tags;
    }
    void Parent(std::size_t id, std::uint32_t parent) { Set(id, Kind::kParent, parent); }
    void JoinAt(std::size_t id, std::uint32_t join) { Set(id, Kind::kJoin, join); }
    struct Origin { std::uint32_t id; FlowLink join; };
    Origin Resolve(std::uint32_t id) {
      // Check both tags before halving an alias path. An old mixed slot
      // must never supply a parent, even if its number is a valid fact.
      for (;;) {
        const auto kind = Tag(id);
        if (kind == Kind::kRoot) return {id, {}};
        const auto parent = words_[offset_ + id];
        if (kind == Kind::kJoin) return {id, FlowLink{parent}};
        if (parent == id) return {id, {}};
        const auto next_kind = Tag(parent);
        if (next_kind == Kind::kRoot) return {parent, {}};
        const auto next = words_[offset_ + parent];
        if (next_kind == Kind::kJoin) return {parent, FlowLink{next}};
        words_[offset_ + id] = next;
        id = next;
      }
    }
    // After compression only classified join targets access their slots.
    // Common arms retain the join ID, mixed arms use a dense index.
    void SetMixed(std::size_t id, std::uint32_t mixed) { words_[offset_ + id] = mixed; }
    std::uint32_t JoinSlot(std::size_t id) const { return words_[offset_ + id]; }
   private:
    enum class Kind : std::uint32_t { kRoot, kParent, kJoin };
    Kind Tag(std::size_t id) const {
      return static_cast<Kind>((words_[id / 16] >> (2 * (id % 16))) & 3U);
    }
    void Set(std::size_t id, Kind kind, std::uint32_t value) {
      auto& tags = words_[id / 16];
      const auto shift = 2 * (id % 16);
      tags = (tags & ~(std::uint32_t{3} << shift)) | (static_cast<std::uint32_t>(kind) << shift);
      words_[offset_ + id] = value;
    }
    std::pmr::vector<std::uint32_t> words_;
    std::size_t count_ = 0, offset_ = 0;
    bool published_ = false;
  };
  struct Join {
    std::uint32_t first, end;
    // Pure source classification completes before any guard can open.
    // Hold either a direct origin or a pending vertex until admission.
    std::uint32_t origin_or_admission = 0;
    bool Admit() {
      if (origin_or_admission) return false;
      origin_or_admission = 1;
      return true;
    }
  };
  PointBindingOffsets binding_offsets{&arena};
  AliasIndex aliases{&arena};
  std::pmr::vector<Join> joins{&arena};
  std::pmr::vector<Forward> forwards{&arena};
  std::pmr::vector<FlowLink> forward_heads{&arena};

  // Reuse the actual forward rows as the input certificate for the
  // private-binding equations. No second graph or prior guard list.
  struct BindingPlan {
    std::size_t expressions = 0, reads = 0, groups = 0, mixed = 0;
    // Fact-relative end of the last alias or join. Later rows only
    // subscribe to dynamic changes and cannot affect the origin equations.
    std::size_t origin_end = 0;
  } binding_plan;
  // Only inputs overtaken by the write cursor need staging. Guard links
  // and activation marks never enter this queue.
  struct OriginInput {
    NodeId source, target;
    bool alias, common, mixed;
  };
  std::pmr::vector<OriginInput> displaced_inputs{&arena};
  class BindingReplay {
   public:
    BindingReplay(FlowKindScratch& scratch, std::size_t expressions, std::size_t facts)
        : s_(scratch), expressions_(expressions), facts_(facts) {
      s_.forward_heads.clear();
      s_.displaced_inputs.clear();
      auto& plan = s_.binding_plan;
      // Only matched join targets consult old slots. Unrelated facts may
      // appear or disappear. A miss rebuilds against the new fact count.
      same_ = s_.aliases.HasPlan() &&
          plan.reads <= s_.forwards.size() && plan.origin_end <= s_.forwards.size() - plan.reads &&
          plan.groups == s_.joins.size();
      // No partial input stream can authorize reuse on a later proposal.
      s_.aliases.DiscardPlan();
      if (same_) {
        // Discard the dynamic tail before an expanding read prefix can
        // move it. The candidate must emit every subscription anew.
        s_.forwards.resize(plan.reads + plan.origin_end);
      } else {
        s_.forwards.clear();
        s_.joins.clear();
      }
    }
    // Write every read at its final link ID. An expanding prefix uses
    // the same overtake queue as a newly inserted dynamic subscription.
    FlowLink AppendRead(NodeId source, NodeId target, FlowLink head, bool bypass) {
      if (same_ && used_ >= s_.binding_plan.reads) shifted_ = true;
      return Write({source, target, head, bypass});
    }
    void FinishReads() { reads_ = used_; }
    std::size_t Size() const { return used_; }
    FlowLink Append(NodeId source, NodeId target, FlowLink head, bool bypass) {
      // An alias mark can only be emitted immediately after its sole
      // input. An unconsumed old mark means the new transfer is ineligible.
      Forward next{source, target, head, bypass};
      if (prior_alias_) same_ = false;
      prior_alias_ = false;
      if (same_ && !shifted_ && used_ - reads_ < s_.binding_plan.origin_end) {
        const auto& row = s_.forwards[s_.binding_plan.reads + (used_ - reads_)];
        const auto base = s_.binding_plan.expressions;
        if (row.target.value - base != target.value - expressions_) {
          StartShift();
        } else if (row.source.value - base == source.value - expressions_) {
          prior_alias_ = row.alias;
          next.common = row.common;
          next.mixed = row.mixed;
          prepare_end_ = used_ + 1;
        } else {
          // The next old join has not been overwritten yet. Its interval
          // includes unsupported arms even if neither classification bit
          // was set. A new alias or a new group is checked at publication.
          const auto offset = used_ - reads_;
          const bool in_group = groups_ < s_.joins.size() &&
              offset >= s_.joins[groups_].first - s_.binding_plan.reads;
          if (row.alias || in_group) same_ = false;
        }
      }
      return Write(next);
    }
    void AliasInput() {
      origin_end_ = used_ - reads_;
      if (same_) {
        if (shifted_) same_ = Match(used_ - 1, true);
        else same_ = prior_alias_;
      }
      prior_alias_ = false;
      s_.forwards[used_ - 1].alias = true;
      prepare_end_ = used_;
    }
    void Group(std::size_t first) {
      origin_end_ = used_ - reads_;
      const Join row{static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(used_)};
      if (groups_ == s_.joins.size()) {
        same_ = false;
        s_.joins.push_back(row);
      } else {
        auto& prior = s_.joins[groups_];
        const auto old = s_.binding_plan.reads;
        if (same_ && shifted_) {
          same_ = first >= split_ && prior.end - prior.first == used_ - first;
          for (auto i = first; same_ && i < used_; ++i) same_ = Match(i, false);
          // No cursor may still refer to the interval about to be replaced.
          same_ &= prior_group_ > groups_;
        } else if (same_ && (prior.first - old != first - reads_ || prior.end - old != used_ - reads_)) {
          same_ = false;
        }
        prior = row;  // Admission belongs exclusively to the new solve.
      }
      ++groups_;
    }
    bool NeedsSolve() {
      same_ &= !prior_alias_ && groups_ == s_.joins.size() &&
          (shifted_ ? cursor_ == s_.binding_plan.origin_end && consumed_ == s_.displaced_inputs.size()
                    : origin_end_ == s_.binding_plan.origin_end);
      s_.displaced_inputs.clear();
      s_.forwards.resize(used_);
      s_.joins.resize(groups_);
      if (same_) return false;
      const bool classified = !s_.aliases.empty();
      if (!groups_ && !classified) return false;
      s_.aliases.Reset(groups_ ? facts_ : 0);
      // Fresh rows carry no classification. Revisit only the prefix that
      // could have copied an old arm or registered a parent, even if the
      // last old group has become a dynamic tail. Join targets are indexed
      // separately below, so a cold join-only stream needs no arm scan.
      for (auto i = reads_; i < prepare_end_; ++i) {
        auto& row = s_.forwards[i];
        row.common = row.mixed = false;
        if (groups_ && row.alias) s_.aliases.Parent(row.target.value - expressions_,
            static_cast<std::uint32_t>(row.source.value - expressions_));
      }
      for (std::size_t j = 0; j < groups_; ++j) {
        const auto target = s_.forwards[s_.joins[j].first].target;
        s_.aliases.JoinAt(target.value - expressions_, static_cast<std::uint32_t>(j));
      }
      return groups_ != 0;
    }
    void Publish(std::size_t mixed) {
      s_.binding_plan = {expressions_, reads_, groups_, mixed, origin_end_};
      s_.aliases.PublishPlan();
    }
   private:
    FlowLink Write(Forward next) {
      const FlowLink id{used_};
      if (same_ && shifted_ && cursor_ < s_.binding_plan.origin_end &&
          s_.binding_plan.reads + cursor_ == used_) {
        if (const auto old = ReadPrior()) Stage(*old);
      }
      if (used_ < s_.forwards.size()) s_.forwards[used_] = next;
      else {
        // Seed only the first real stream. A slightly larger trial should
        // grow geometrically rather than move every retained origin row.
        if (!s_.forwards.capacity()) s_.forwards.reserve(facts_);
        s_.forwards.push_back(next);
      }
      ++used_;
      return id;
    }
    void StartShift() {
      const auto& plan = s_.binding_plan;
      cursor_ = used_ - reads_;
      // The arms of a given target are contiguous. A change inside that
      // group is an edit to the equation, not a displaced subscription.
      if (groups_ < s_.joins.size() && s_.joins[groups_].first - plan.reads < cursor_) {
        same_ = false;
        return;
      }
      shifted_ = true;
      split_ = used_;
      prior_group_ = groups_;
    }
    std::optional<OriginInput> ReadPrior() {
      const auto index = s_.binding_plan.reads + cursor_++;
      const auto& row = s_.forwards[index];
      const bool group = prior_group_ < s_.joins.size() && index >= s_.joins[prior_group_].first;
      // Advance before Group can replace this interval with its new offsets.
      if (group && index + 1 == s_.joins[prior_group_].end) ++prior_group_;
      if (!row.alias && !group) return {};
      return OriginInput{row.source, row.target, row.alias, row.common, row.mixed};
    }
    void Stage(OriginInput input) {
      auto& queue = s_.displaced_inputs;
      // Reuse the consumed prefix without moving a growing backlog on
      // every append. Each moved input is paid for by a prior removal.
      if (consumed_ && consumed_ >= queue.size() - consumed_) {
        queue.erase(queue.begin(), queue.begin() + consumed_);
        consumed_ = 0;
      }
      queue.push_back(input);
    }
    bool Match(std::size_t index, bool alias) {
      std::optional<OriginInput> input;
      if (consumed_ < s_.displaced_inputs.size()) {
        input = s_.displaced_inputs[consumed_++];
      } else {
        while (!input && cursor_ < s_.binding_plan.origin_end) input = ReadPrior();
      }
      if (!input) return false;
      const auto& old = *input;
      auto& row = s_.forwards[index];
      const auto base = s_.binding_plan.expressions;
      if (old.alias != alias || old.source.value - base != row.source.value - expressions_ ||
          old.target.value - base != row.target.value - expressions_) return false;
      row.common = old.common;
      row.mixed = old.mixed;
      prepare_end_ = index + 1;
      return true;
    }
    FlowKindScratch& s_;
    std::size_t split_ = 0, cursor_ = 0, prior_group_ = 0, consumed_ = 0;
    bool shifted_ = false;
    std::size_t expressions_, facts_, used_ = 0, reads_ = 0, groups_ = 0, origin_end_ = 0;
    // Absolute cursor, independent of the last current origin equation.
    std::size_t prepare_end_ = 0;
    bool same_ = false, prior_alias_ = false;
  };
  // Reconstruct every element, including after an interrupted solve.
  template<class T, class Allocator>
  static auto& Fresh(std::vector<T, Allocator>& rows, std::size_t count = 0) {
    rows.clear();
    rows.resize(count);
    return rows;
  }
  // A retired expression buffer may already cover all facts and catches.
  // Use that spare capacity in place, but never grow it for transient rows.
  auto& BeginTruths(std::size_t expressions, std::size_t count) {
    auto& prefix = graph.truth_prefix;
    if (count == expressions && prefix.capacity() < count && work_truths.capacity() == count)
      prefix.swap(work_truths);
    return Fresh(count == expressions || prefix.capacity() >= count ? prefix : work_truths, count);
  }
  std::vector<TruthDomains> TakeTruths(std::vector<TruthDomains>& solved, std::size_t expressions) {
    auto& prefix = graph.truth_prefix;
    if (&solved == &prefix) prefix.resize(expressions);
    else prefix.assign(solved.begin(), solved.begin() + expressions);
    std::vector<TruthDomains> result;
    result.swap(prefix);
    return result;
  }
  std::pmr::vector<analysis::ValueKinds> entries{&arena}, original_results{&arena};
  std::pmr::vector<ExpressionState> occurrences{&arena};
  std::pmr::vector<RecoveryFlow::BindingTransfers::Row> binding_units{&arena};
  std::pmr::vector<FlowStoreState> stores{&arena};
  // Independent queries use the phase arena, including during reentry.
  EdgeRowIndex local_edge_rows{&arena};
  auto& EdgeRows() { return borrowed_ ? worker_edge_rows : local_edge_rows; }
  // Each active contribution is monotone within one joint solve. Once a
  // fact loses provenance its entire suspended join becomes admissible.
  // A single restricted definition should not materialize a domain for
  // every live binding. Only pages touched by this solve carry any rows.
  static constexpr std::size_t kFactPage = 64;
  std::pmr::vector<std::pmr::vector<NormalValueDomain>> withheld{&arena};
  std::pmr::vector<std::size_t> touched_pages{&arena};
  void Suspend(std::size_t facts, std::size_t fact, NormalValueDomain contribution) {
    if (contribution.kinds.IsEmpty()) return;
    if (fact >= facts) throw TreeStructureError::kOwnership;
    const auto index = fact / kFactPage;
    if (index >= withheld.size()) withheld.resize(1 + (facts - 1) / kFactPage);
    auto& page = withheld[index];
    const auto slot = fact % kFactPage;
    if (page.empty()) {
      touched_pages.push_back(index);
      page.resize(std::min(kFactPage, facts - index * kFactPage));
    }
    page[slot] = page[slot].Join(contribution);
  }
  const NormalValueDomain* Withheld(std::size_t fact) const {
    const auto index = fact / kFactPage;
    if (index >= withheld.size()) return nullptr;
    const auto& page = withheld[index];
    const auto slot = fact % kFactPage;
    if (slot >= page.size() || page[slot].kinds.IsEmpty()) return nullptr;
    return &page[slot];
  }
  std::pmr::vector<FlowLink> captured_nodes{&arena};
  // One pending exception per distinct handler, in first-definition order.
  // Root IDs are candidate-local. A retained numeric slot is only a hint
  // until the current representative confirms its physical entry.
  class CatchIndex {
   public:
    explicit CatchIndex(std::pmr::memory_resource* memory) : roots_(memory), slots_(memory) {}
    void Begin() { roots_.clear(); }
    std::size_t size() const { return roots_.size(); }
    FlowDefinitionId operator[](std::size_t index) const { return roots_[index]; }

    void Bind(const RecoveryFlow& flow, std::size_t id) {
      if (id >= UINT32_MAX) throw TreeStructureError::kResourceLimit;
      const auto entry = flow.definitions[id].catch_entry;
      if (entry) {
        if (entry->value >= flow.events.size()) throw TreeStructureError::kOwnership;
        if (Find(flow, *entry)) return;
        // The first handler needs no event table, even for many aliases.
        if (!roots_.empty()) {
          slots_.Head(entry->value, flow.events.size()) = FlowLink{roots_.size()};
        }
      }
      roots_.push_back(FlowDefinitionId{static_cast<std::uint32_t>(id)});
    }

    std::uint32_t Ordinal(const RecoveryFlow& flow, FlowDefinitionId id) const {
      if (const auto entry = flow.definitions[id.value].catch_entry) {
        if (const auto slot = Find(flow, *entry)) return *slot;
      } else {
        // Unanchored definitions are independent Language contributions.
        const auto it = std::lower_bound(roots_.begin(), roots_.end(), id.value,
            [](FlowDefinitionId root, std::uint32_t value) { return root.value < value; });
        if (it != roots_.end() && it->value == id.value)
          return static_cast<std::uint32_t>(it - roots_.begin());
      }
      throw TreeStructureError::kOwnership;
    }

   private:
    FlowLink Find(const RecoveryFlow& flow, FlowPoint entry) const {
      if (roots_.empty()) return {};
      if (flow.definitions[roots_.front().value].catch_entry == entry) return FlowLink{0};
      const auto slot = slots_.First(entry.value);
      if (slot && *slot < roots_.size() && flow.definitions[roots_[*slot].value].catch_entry == entry)
        return slot;
      return {};
    }
    std::pmr::vector<FlowDefinitionId> roots_;
    FlowTraversal::SparseHeads slots_;
  };
  CatchIndex catches{&arena};
  enum class InitializationState : std::uint8_t {kUnreachable=0,kUninitialized=1,kInitialized=2,kMixed=3};
  std::pmr::vector<InitializationState> initialization_states{&arena};
  std::pmr::vector<FlowLink> initialization_heads{&arena};

  void Reset(std::size_t count, std::size_t value_count) {
    ++solve_revision_;
    dependencies.Reset();
    for (const auto index : touched_pages) withheld[index].clear();
    touched_pages.clear();
    nodes.clear();
    nodes.resize(count);
    heads.clear();
    heads.resize(value_count);
    Pending().clear();
    next_pending.value = UINT32_MAX;
    Proofs().Reset(count);
  }
  std::pmr::vector<NodeState> nodes{&arena};
  std::pmr::vector<FlowLink> heads{&arena};
  std::pmr::vector<NodeId> pending{&arena};
  // A validated graph has at most UINT32_MAX nodes, indexed from zero.
  // Keep the next LIFO item out of the spill buffer across a linear run.
  NodeId next_pending{UINT32_MAX};
  Dependencies dependencies{arena};
  std::pmr::vector<NodeId>& Pending() { return borrowed_ ? worker_pending : pending; }
  // A candidate exclusively borrows the node bits and stack for one solve.
  // Proof loss is monotone, independent of domain changes and latched even
  // while a guard has no live subscribers.
  class DeltaWorklist {
   public:
    explicit DeltaWorklist(FlowKindScratch& scratch)
        : nodes_(scratch.nodes), pending_(scratch.Pending()), next_(scratch.next_pending),
          borrowed_(scratch.borrowed_) {}
    bool Empty() const { return next_.value == UINT32_MAX && pending_.empty(); }
    void Enqueue(NodeId id) {
      auto& state = nodes_[id.value];
      if (state.queued) return;
      if (next_.value != UINT32_MAX) {
        // Independent queries reserve on the first spill. The worker
        // retains the actual high-water mark across methods.
        if (!borrowed_ && !pending_.capacity()) pending_.reserve(nodes_.size());
        pending_.push_back(next_);
      }
      next_ = id;
      state.queued = true;
    }
    bool Revoke(NodeId id) {
      auto& state = nodes_[id.value];
      if (state.changed) return false;
      state.changed = true;
      return true;
    }
    struct Delta {
      NodeId source;
      bool kinds, truth, withdraw;
    };
    template<class Restore>
    Delta Take(Restore&& restore) {
      auto id = next_;
      if (id.value == UINT32_MAX) {
        id = pending_.back();
        pending_.pop_back();
      } else {
        // Do not refill until a pop needs it. A sole successor can run
        // next without pushing or popping the older waiting nodes.
        next_.value = UINT32_MAX;
      }
      auto& state = nodes_[id.value];
      const bool withdraw = state.changed && !state.propagated;
      if (withdraw) {
        state.propagated = true;
        // Restore only this source's suspended contribution. Its publication
        // merges into this wake. No successor has observed the old value yet
        // during this dispatch. Drop queued before walking even a self edge.
        restore(id);
      }
      const Delta delta{id, state.kinds_dirty, state.truth_dirty, withdraw};
      state.queued = state.kinds_dirty = state.truth_dirty = false;
      return delta;
    }
   private:
    std::pmr::vector<NodeState>& nodes_;
    std::pmr::vector<NodeId>& pending_;
    NodeId& next_;
    bool borrowed_;
  };
 private:
  friend struct SolvedEventProofs;
  std::uint64_t solve_revision_ = 0;
  bool borrowed_ = false;
};
// One synchronous projection, from convergence through effect refinement.
// No proof column is copied into a second table or retained by the graph.
struct SolvedEventProofs {
  SolvedEventProofs() = default;
  SolvedEventProofs(const SolvedEventProofs&) = delete;
  SolvedEventProofs& operator=(const SolvedEventProofs&) = delete;

  void Clear() { owner = nullptr; routes = nullptr; scratch = nullptr; }
  void Bind(const RecoveryFlow& flow, const FlowTraversal& traversal,
            const FlowKindScratch& workspace) {
    owner = &flow;
    topology = flow.TopologyStamp();
    routes = &traversal;
    scratch = &workspace;
    solve_revision = workspace.solve_revision_;
    proof_revision = traversal.ProofRevision();
  }
  bool Matches(const RecoveryFlow& flow) const {
    return owner == &flow && topology == flow.TopologyStamp() &&
        scratch->solve_revision_ == solve_revision && routes->ProofRevision() == proof_revision &&
        routes->Size() == topology.events && scratch->nodes.size() >= topology.events;
  }
  FlowReadCompletion Read(std::size_t point) const { return routes->ReadCompletion(point); }
  FlowEventProof Get(std::size_t point) const {
    const auto expression = owner->events[point].expression;
    const auto& nodes = scratch->nodes;
    const auto offset = nodes.size() - topology.events;
    return {Read(point), expression && !nodes[offset + point].changed && !nodes[expression->value].changed};
  }
 private:
  const RecoveryFlow* owner = nullptr;
  FlowTopologyStamp topology{};
  const FlowTraversal* routes = nullptr;
  const FlowKindScratch* scratch = nullptr;
  std::uint64_t solve_revision = 0, proof_revision = 0;
};
}  // namespace abcd::source
#endif
