// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "method_performance.h"
#include "effect_order.h"
#include "cell_evaluation.h"
#include "recovery_scratch.h"
#include "../analysis/phased_availability_scope.h"
#include "../analysis/method_analysis_context.h"
#include <algorithm>
#include <new>
#include <stdexcept>
namespace abcd::source {
bool HasOrderedEffect(const analysis::ValueOp& op) {
  using namespace analysis;
  return op.life == ValueLife::kLive && (op.normal != LanguageEffect::kNone ||
      op.before_throw != LanguageEffect::kNone || op.exceptional != ExceptionalCompletion::kImpossible ||
      IsEnvironmentState(op.operation) || std::holds_alternative<ValueDebugger>(op.operation));
}
bool EffectOrderFacts::Before(const analysis::ValueProgram& graph, analysis::OpId id,
    analysis::WorkBlockId block, std::uint32_t order) const {
  const auto& op = graph.ops[id.value];
  if (op.block == block) return op.order < order;
  const auto completed = completions.empty() ? std::optional{op.block} : completions[id.value];
  return completed && Dominators().Dominates({completed->value}, {block.value});
}
namespace {

enum class OrderedDomain { kLanguageEffects, kSelectedEvents };
std::variant<EffectOrderFacts, analysis::ValueAvailabilityError> BuildOrder(
    const analysis::ValueProgram& graph,
    std::span<const analysis::OpId> execution_owners,
    std::span<const ExecutionAnchor> anchors, OrderedDomain domain,
    std::span<const analysis::OpId> receiver_guards = {}) {
  using namespace analysis;
  using Error = ValueAvailabilityError;
  MethodPerformanceScope performance(MethodPhase::kEffectOrder, true);
  try {
    const auto require = [](bool ok) { if (!ok) throw Error::kInvalidGraph; };
    PhaseArena scratch;
    const auto size = [&](auto& v, std::size_t n) {
      v.resize(n);
    };
    const auto retire = [&]<class... T>(T&... columns) {
      (T{columns.get_allocator()}.swap(columns), ...);
    };
    require(execution_owners.empty() || execution_owners.size() == graph.ops.size());
    require(anchors.empty() || anchors.size() == graph.ops.size());
    for (const auto anchor : anchors) {
      require(anchor == ExecutionAnchor::kNone || anchor == ExecutionAnchor::kRequired);
    }
    for (const auto owner : execution_owners) {
      require(owner.value < graph.ops.size() && execution_owners[owner.value] == owner);
    }
    std::pmr::vector<std::uint8_t> discharged{&scratch};
    if (!receiver_guards.empty()) {
      size(discharged, graph.ops.size());
      for (std::size_t i = 0; i < receiver_guards.size(); ++i) {
        const auto site = receiver_guards[i];
        require(site.value < graph.ops.size() &&
            (!i || receiver_guards[i - 1] < site) &&
            std::holds_alternative<ValueSuperCheck>(graph.ops[site.value].operation));
        discharged[site.value] = 1;
      }
    }
    const bool language_effects = domain == OrderedDomain::kLanguageEffects;
    const auto ordered = [&](OpId id) {
      return ((language_effects && HasOrderedEffect(graph.ops[id.value]) &&
               (discharged.empty() || !discharged[id.value])) ||
          (!anchors.empty() && anchors[id.value] == ExecutionAnchor::kRequired)) &&
          (execution_owners.empty() || execution_owners[id.value] == id);
    };
    EffectOrderFacts result;
    const bool phased = !graph.phases.empty();
    if (phased) {
      if (language_effects) {
        result.shared_dominators = PhasedAvailabilityScope::ShareDominators(graph);
      }
      const bool verified_in_scope = language_effects ? bool(result.shared_dominators) :
          PhasedAvailabilityScope::Verified(graph);
      if (!verified_in_scope) {
        auto verified = VerifyPhasedValueFlow(graph);
        if (const auto* error = std::get_if<Error>(&verified)) return *error;
        auto& flow = std::get<PhasedValueFlowProof>(verified);

        if (language_effects) result.owned_dominators = std::move(flow.dominators);
      }
      if (language_effects) size(result.completions, graph.ops.size());
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        const auto& op = graph.ops[i]; const auto& phase = graph.phases[op.block.value];
        if (phase.phase != ExceptionPhase::kBefore || phase.operation != OpId{static_cast<std::uint32_t>(i)}) {
          if (language_effects) result.completions[i] = op.block;
          continue;
        }
        std::optional<WorkBlockId> completion;
        const auto& block = graph.blocks[op.block.value];
        for (std::uint32_t e = 0; e < block.edge_count; ++e) {
          const auto& edge = graph.edges[block.first_edge.value + e];
          if (edge.kind == FlowEdgeKind::kException) continue;
          const auto& target = graph.phases[edge.target.value];
          require(!completion && target.phase == ExceptionPhase::kCommit && target.operation == phase.operation);
          completion = edge.target;
        }
        if (language_effects) result.completions[i] = completion;
      }
    } else if (MethodAnalysisContext::ActiveFor(graph)) {
      if (const auto error = CheckNormalValueFlow(graph)) return *error;
      if (language_effects)
        result.shared_dominators = MethodAnalysisContext::ShareNormalDominators(graph);
    } else {
      auto verified = VerifyValueFlow(graph);
      if (const auto* error = std::get_if<Error>(&verified)) return *error;
      auto& flow = std::get<ValueFlowProof>(verified);

      if (language_effects) result.owned_dominators = std::move(flow.dominators);
    }
    const auto count = graph.blocks.size();
    require(count <= UINT32_MAX && graph.ops.size() <= UINT32_MAX && graph.edges.size() <= UINT32_MAX);
    std::pmr::vector<std::optional<OpId>> tails{&scratch};
    std::pmr::vector<std::uint32_t> incoming_heads{&scratch}, incoming_links{&scratch}, stack{&scratch};
    if (language_effects) size(tails, count);
    size(incoming_heads, count); size(incoming_links, graph.edges.size()); size(stack, count);
    size(result.after, graph.ops.size());
    std::pmr::vector<std::uint8_t> pending{&scratch};
    size(pending, count);
    // The value graph owns the edges. Index their normal incoming occurrences
    // once for both equations, in physical order, without copying endpoints.
    // A link stores the original edge ID plus one, with zero denoting absence.
    for (auto link = graph.edges.size(); link != 0; --link) {
      const auto& edge = graph.edges[link - 1];
      if (edge.kind == FlowEdgeKind::kException) continue;
      incoming_links[link - 1] = incoming_heads[edge.target.value];
      incoming_heads[edge.target.value] = static_cast<std::uint32_t>(link);
      ++pending[edge.source.value];  // Verified WorkBlock degree fits in a byte.
    }
    // The projection is fixed for this query. Classify each occurrence once
    // for the forward and backward equations.
    enum class Event : std::uint8_t { kInert, kOrdered, kReturn };
    std::pmr::vector<Event> events{&scratch};
    size(events, graph.ops.size());
    for (std::size_t b = 0; b < count; ++b) {
      const auto& block = graph.blocks[b];
      for (std::uint32_t p = 0; p < block.op_count; ++p) {
        const OpId id{block.first_op.value + p};
        if (ordered(id)) {
          if (language_effects) tails[b] = id;
          events[id.value] = Event::kOrdered;
        } else {
          const auto& op = graph.ops[id.value];
          if (op.life == ValueLife::kLive && std::holds_alternative<ValueReturn>(op.operation))
            events[id.value] = Event::kReturn;
        }
      }
    }
    // Selected anchors only ask which event must follow. The validated
    // graph's normal components enter through the method or catch roots.
    if (language_effects) {
      std::pmr::vector<std::uint32_t> finish{&scratch}, components{&scratch};
      std::pmr::vector<std::uint8_t> next{&scratch};
      size(finish, count); size(next, count); size(components, count);
      size(result.before, graph.ops.size()); size(result.position, graph.ops.size());
      size(result.normal_return, graph.ops.size());
      // Serialize each normal component in reverse postorder. Catch entries are
      // separate roots; this ordering never proves cross-phase effect movement.
      const auto traverse = [&](bool pure_dependencies) {
        std::size_t finished = 0;
        std::fill(components.begin(), components.end(), 0);
        for (std::uint32_t root = 0; root < count; ++root) {
          if (components[root]) continue;
          std::size_t depth = 1; stack[0] = root; next[0] = 0; components[root] = 1;
          while (depth) {
            const auto b = stack[depth - 1]; const auto& block = graph.blocks[b];
            if ((!pure_dependencies || !tails[b]) && next[depth - 1] < block.edge_count) {
              const auto& edge = graph.edges[block.first_edge.value + next[depth - 1]++];
              if (edge.kind == FlowEdgeKind::kException) continue;
              const auto target = edge.target.value;
              if (!components[target]) { components[target] = 1; stack[depth] = target; next[depth++] = 0; }
            } else { finish[finished++] = b; --depth; }
          }
        }
        require(finished == count);
      };
      traverse(false);
      std::uint32_t position = 0;
      for (std::size_t n = count; n; --n) {
        const auto& block = graph.blocks[finish[n - 1]];
        for (std::uint32_t p = 0; p < block.op_count; ++p) { result.position[block.first_op.value + p] = position++; }
      }
      traverse(true);
      // The DFS marks have expired. The same column now owns one-based SCC IDs.
      std::fill(components.begin(), components.end(), 0);
      std::uint32_t component_count = 0;
      for (std::size_t n = count; n; --n) {
        const auto root = finish[n - 1]; if (components[root]) continue;
        const auto component = ++component_count;
        std::size_t depth = 1; stack[0] = root; components[root] = component;
        while (depth) {
          const auto b = stack[--depth];
          for (auto link = incoming_heads[b]; link; link = incoming_links[link - 1]) {
            const auto source = graph.edges[link - 1].source.value;
            if (tails[source] || components[source]) continue;
            components[source] = component; stack[depth++] = source;
          }
        }
      }
      // Overwrite the consumed finish order with component members. Scatter
      // backward from each end offset so members still appear in block order.
      retire(next);
      auto& members = finish;
      std::pmr::vector<std::uint32_t> member_offsets{&scratch};
      size(member_offsets, static_cast<std::size_t>(component_count) + 1);
      for (const auto id : components) { ++member_offsets[id - 1]; }
      for (std::size_t c = 0; c < component_count; ++c) { member_offsets[c + 1] += member_offsets[c]; }
      for (auto b = count; b != 0; --b) {
        members[--member_offsets[components[b - 1] - 1]] = static_cast<std::uint32_t>(b - 1);
      }
      std::pmr::vector<EffectPredecessor> entries{&scratch}; size(entries, component_count);
      for (std::uint32_t c = 0; c < component_count; ++c) {
        std::optional<EffectPredecessor> unique; bool differs = false;
        const auto merge = [&](EffectPredecessor input) { if (!unique) unique = input; else if (*unique != input) differs = true; };
        for (auto m = member_offsets[c]; m < member_offsets[c + 1]; ++m) {
          const auto b = members[m];
          // Method and catch entries start an effect history even when a normal
          // backedge also reaches them. Root identity does not come from indegree.
          if (!b || (phased && graph.phases[b].phase == ExceptionPhase::kCatch) ||
              !incoming_heads[b]) merge(EntryEffect{});
          for (auto link = incoming_heads[b]; link; link = incoming_links[link - 1]) {
            const auto source = graph.edges[link - 1].source.value;
            if (tails[source]) merge(*tails[source]);
            else if (const auto source_component = components[source] - 1; source_component != c) {
              // Kosaraju emits condensation components in dependency order.
              require(source_component < c); merge(entries[source_component]);
            }
          }
        }
        require(unique.has_value());
        entries[c] = differs ? EffectPredecessor{EffectJoin{{members[member_offsets[c]]}}} : *unique;
      }
      for (std::size_t b = 0; b < count; ++b) {
        auto previous = entries[components[b] - 1]; const auto& block = graph.blocks[b];
        for (std::uint32_t p = 0; p < block.op_count; ++p) {
          const OpId id{block.first_op.value + p}; result.before[id.value] = previous;
          if (events[id.value] == Event::kOrdered) previous = id;
        }
      }
      retire(components, members, member_offsets, entries);
    }
    // The backward equations use the same predecessor index and walk stack.
    retire(tails);
    // Backwards must-reach equations stop at each block's first real effect.
    // Every successor must agree on one endpoint. Real normal returns agree on
    // completion; unresolved pure cycles fail because termination cannot be
    // inferred from a CFG SCC. Return operands remain separately checked.
    // This complements before[] (past identity), rather than comparing counts.
    struct NormalReturn { bool operator==(const NormalReturn&) const = default; };
    using Endpoint = std::variant<std::monostate, OpId, NormalReturn>;
    std::pmr::vector<Endpoint> endpoints{&scratch};
    std::pmr::vector<std::uint8_t> failed{&scratch}, queued{&scratch};
    size(endpoints, count);
    size(failed, count); size(queued, count);
    std::size_t queue_size = 0;
    for (std::uint32_t b = 0; b < count; ++b) {
      const auto& block = graph.blocks[b];
      std::optional<OpId> head;
      for (std::uint32_t p = 0; p < block.op_count; ++p) {
        const OpId id{block.first_op.value + p};
        if (events[id.value] == Event::kOrdered) { head = id; break; }
        // Semantic return ends normal source execution. Phased IR may still
        // retain its valueless Commit; that synthetic successor is not a
        // missing source return or permission to execute another language event.
        if (events[id.value] == Event::kReturn) {
          endpoints[b] = NormalReturn{}; break;
        }
      }
      if (head || std::holds_alternative<NormalReturn>(endpoints[b]) || !pending[b]) {
        if (head) endpoints[b] = *head;
        queued[b] = 1; stack[queue_size++] = b;
      }
    }
    for (std::size_t first = 0; first < queue_size; ++first) {
      const auto b = stack[first];
      for (auto link = incoming_heads[b]; link; link = incoming_links[link - 1]) {
        const auto parent = graph.edges[link - 1].source.value; if (queued[parent]) continue;
        if (std::holds_alternative<std::monostate>(endpoints[b]) ||
            (!std::holds_alternative<std::monostate>(endpoints[parent]) && endpoints[parent] != endpoints[b])) failed[parent] = 1;
        else endpoints[parent] = endpoints[b];
        require(pending[parent] != 0); --pending[parent];
        if (!pending[parent] || failed[parent]) {
          if (failed[parent]) endpoints[parent] = std::monostate{};
          queued[parent] = 1; stack[queue_size++] = parent;
        }
      }
    }
    if (language_effects && queued[0]) {
      if (const auto* first = std::get_if<OpId>(&endpoints[0])) result.first = *first;
    }
    for (std::size_t b = 0; b < count; ++b) {
      const auto& block = graph.blocks[b];
      Endpoint following; bool agrees = true;
      for (std::uint32_t e = 0; e < block.edge_count; ++e) {
        const auto& edge = graph.edges[block.first_edge.value + e];
        if (edge.kind == FlowEdgeKind::kException) continue;
        const auto target = edge.target.value;
        if (!queued[target] || std::holds_alternative<std::monostate>(endpoints[target]) ||
            (!std::holds_alternative<std::monostate>(following) && following != endpoints[target])) agrees = false;
        else following = endpoints[target];
      }
      if (!agrees) following = std::monostate{};
      for (auto p = block.op_count; p; --p) {
        const OpId id{block.first_op.value + p - 1};
        if (const auto* next_effect = std::get_if<OpId>(&following)) result.after[id.value] = *next_effect;
        if (language_effects) result.normal_return[id.value] = std::holds_alternative<NormalReturn>(following);
        if (events[id.value] == Event::kOrdered) following = id;
        else if (events[id.value] == Event::kReturn) following = NormalReturn{};
      }
    }
    return result;
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace
ScopedEffectOrder::ScopedEffectOrder(const analysis::ValueProgram& graph)
    : graph_(graph), revision_(graph.revision), cfg_revision_(graph.cfg_revision),
      previous_(active_) {
  active_ = this;
}
ScopedEffectOrder::~ScopedEffectOrder() { active_ = previous_; }
bool ScopedEffectOrder::Matches(const analysis::ValueProgram& graph) const {
  return &graph_ == &graph &&
      graph.revision == revision_ && graph.cfg_revision == cfg_revision_;
}
ScopedEffectOrder::Entry& ScopedEffectOrder::Select(Projection projection) {
  return entries_[static_cast<std::size_t>(projection)];
}

std::variant<EffectOrder, analysis::ValueAvailabilityError> BuildEffectOrder(
    const analysis::ValueProgram& graph,
    std::span<const analysis::OpId> owners,
    std::span<const ExecutionAnchor> anchors,
    std::span<const analysis::OpId> receiver_guards) {
  using Error = analysis::ValueAvailabilityError;
  using Projection = ScopedEffectOrder::Projection;
  const auto projection = !owners.empty() ? Projection::kOwners :
      !anchors.empty() ? Projection::kAnchors : Projection::kRaw;
  auto* cache = ScopedEffectOrder::active_;
  auto* entry = cache && cache->Matches(graph) && receiver_guards.empty() ? &cache->Select(projection) : nullptr;
  const bool comparable = entry && entry->order && entry->owners.size() == owners.size() &&
      entry->anchors.size() == anchors.size();
  if (entry && comparable && std::ranges::equal(entry->owners, owners) &&
      std::ranges::equal(entry->anchors, anchors)) {
    MethodPerformanceScope performance(MethodPhase::kEffectOrder, true);
    return EffectOrder(entry->order);
  }
  auto built = BuildOrder(graph, owners, anchors, OrderedDomain::kLanguageEffects,
                          receiver_guards);
  if (const auto* error = std::get_if<Error>(&built)) return *error;
  auto& result = std::get<EffectOrderFacts>(built);
  if (entry) {
    *entry = {};
    try {
      entry->owners.assign(owners.begin(), owners.end());
      entry->anchors.assign(anchors.begin(), anchors.end());
      entry->order = std::make_shared<EffectOrderFacts>(std::move(result));
      return EffectOrder(entry->order);
    } catch (const std::bad_alloc&) {
    } catch (TreeStructureError error) {
      if (error != TreeStructureError::kResourceLimit) return Error::kInvalidGraph;
    }
    *entry = {};
  }
  return EffectOrder(std::move(result));
}
std::variant<ExecutionAnchorOrder, analysis::ValueAvailabilityError>
BuildExecutionAnchorOrder(const analysis::ValueProgram& graph,
    std::span<const ExecutionAnchor> anchors) {
  if (anchors.size() != graph.ops.size())
    return analysis::ValueAvailabilityError::kInvalidGraph;
  auto built = BuildOrder(graph, {}, anchors, OrderedDomain::kSelectedEvents);
  if (const auto* error = std::get_if<analysis::ValueAvailabilityError>(&built)) return *error;
  auto& order = std::get<EffectOrderFacts>(built);
  return ExecutionAnchorOrder{std::move(order.after)};
}

}
