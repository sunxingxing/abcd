#include "method_performance.h"
#include "effect_order.h"
#include "cell_evaluation.h"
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
bool EffectOrder::Before(const analysis::ValueProgram& graph, analysis::OpId id,
    analysis::WorkBlockId block, std::uint32_t order) const {
  const auto& op = graph.ops[id.value];
  if (op.block == block) return op.order < order;
  const auto completed = completions.empty() ? std::optional{op.block} : completions[id.value];
  return completed && dominators.Dominates({completed->value}, {block.value});
}
namespace {
constexpr auto kOrderBytesPerOp = sizeof(EffectPredecessor) +
    sizeof(std::optional<analysis::OpId>) + sizeof(std::uint8_t) +
    sizeof(std::uint32_t) + sizeof(std::optional<analysis::WorkBlockId>);

std::uint64_t CopyWork(const EffectOrder& order) {
  return order.dominators.nodes.size() + order.before.size() + order.after.size() +
      order.normal_return.size() + order.position.size() + order.completions.size();
}
std::size_t RetainedBytes(const EffectOrder& order) {
  return order.dominators.nodes.capacity() * sizeof(analysis::DominatorNode) +
      order.before.capacity() * sizeof(EffectPredecessor) +
      order.after.capacity() * sizeof(std::optional<analysis::OpId>) +
      order.normal_return.capacity() * sizeof(std::uint8_t) +
      order.position.capacity() * sizeof(std::uint32_t) +
      order.completions.capacity() * sizeof(std::optional<analysis::WorkBlockId>);
}
enum class OrderedDomain { kLanguageEffects, kSelectedEvents };
std::variant<EffectOrder, analysis::ValueAvailabilityError> BuildOrder(
    const analysis::ValueProgram& graph, analysis::SemanticBudget budget,
    std::span<const analysis::OpId> execution_owners,
    std::span<const ExecutionAnchor> anchors, OrderedDomain domain,
    std::span<const analysis::OpId> receiver_guards = {}) {
  using namespace analysis;
  using Error = ValueAvailabilityError;
  const MethodPerformanceScope performance(MethodPhase::kEffectOrder, true);
  const auto initial = budget;
  try {
    const auto require = [](bool ok) { if (!ok) throw Error::kInvalidGraph; };
    const auto step = [&](std::uint64_t n = 1) {
      if (n > budget.work) throw Error::kWorkLimit;
      budget.work -= n;
    };
    const auto admit = [&](std::size_t n, std::size_t width) {
      if (n > budget.bytes / width) throw Error::kResourceLimit;
      budget.bytes -= n * width;
    };
    const auto size = [&]<class T>(std::vector<T>& v, std::size_t n) {
      admit(n, sizeof(T)); v.resize(n); admit(v.capacity() - n, sizeof(T));
    };
    require(execution_owners.empty() || execution_owners.size() == graph.ops.size());
    require(anchors.empty() || anchors.size() == graph.ops.size());
    for (const auto anchor : anchors) {
      step(); require(anchor == ExecutionAnchor::kNone || anchor == ExecutionAnchor::kRequired);
    }
    for (const auto owner : execution_owners) {
      step(); require(owner.value < graph.ops.size() && execution_owners[owner.value] == owner);
    }
    std::vector<std::uint8_t> discharged;
    if (!receiver_guards.empty()) {
      size(discharged, graph.ops.size());
      for (std::size_t i = 0; i < receiver_guards.size(); ++i) {
        step(); const auto site = receiver_guards[i];
        require(site.value < graph.ops.size() &&
            (!i || receiver_guards[i - 1] < site) &&
            std::holds_alternative<ValueSuperCheck>(graph.ops[site.value].operation));
        discharged[site.value] = 1;
      }
    }
    const auto ordered = [&](OpId id) {
      return ((domain == OrderedDomain::kLanguageEffects && HasOrderedEffect(graph.ops[id.value]) &&
               (discharged.empty() || !discharged[id.value])) ||
          (!anchors.empty() && anchors[id.value] == ExecutionAnchor::kRequired)) &&
          (execution_owners.empty() || execution_owners[id.value] == id);
    };
    EffectOrder result;
    const bool phased = !graph.phases.empty();
    if (phased) {
      auto verified = VerifyPhasedValueFlow(graph, budget);
      if (const auto* error = std::get_if<Error>(&verified)) return *error;
      auto& flow = std::get<PhasedValueFlowProof>(verified);
      step(flow.work); admit(flow.allocated_bytes, 1);
      result.dominators = std::move(flow.dominators);
      size(result.completions, graph.ops.size());
      for (std::size_t i = 0; i < graph.ops.size(); ++i) {
        step(); const auto& op = graph.ops[i]; const auto& phase = graph.phases[op.block.value];
        if (phase.phase != ExceptionPhase::kBefore || phase.operation != OpId{static_cast<std::uint32_t>(i)}) {
          result.completions[i] = op.block; continue;
        }
        const auto& block = graph.blocks[op.block.value];
        for (std::uint32_t e = 0; e < block.edge_count; ++e) {
          step(); const auto& edge = graph.edges[block.first_edge.value + e];
          if (edge.kind == FlowEdgeKind::kException) continue;
          const auto& target = graph.phases[edge.target.value];
          require(!result.completions[i] && target.phase == ExceptionPhase::kCommit && target.operation == phase.operation);
          result.completions[i] = edge.target;
        }
      }
    } else {
      auto verified = VerifyValueFlow(graph, budget);
      if (const auto* error = std::get_if<Error>(&verified)) return *error;
      auto& flow = std::get<ValueFlowProof>(verified);
      step(flow.work); admit(flow.allocated_bytes, 1);
      result.dominators = std::move(flow.dominators);
    }
    const auto count = graph.blocks.size(); require(count <= UINT32_MAX && graph.ops.size() <= UINT32_MAX);
    std::vector<std::optional<OpId>> tails;
    std::vector<std::size_t> offsets, cursor, incoming, finish, stack, next;
    std::vector<std::uint8_t> visited;
    std::vector<std::optional<std::uint32_t>> components;
    size(tails, count); size(offsets, count + 1); size(cursor, count);
    size(finish, count); size(stack, count); size(next, count); size(visited, count); size(components, count);
    size(result.before, graph.ops.size()); size(result.position, graph.ops.size());
    size(result.after, graph.ops.size());
    size(result.normal_return, graph.ops.size());
    std::vector<std::size_t> successors; size(successors, count);
    // The projection is fixed for this query. Classify each occurrence once
    // for the forward and backward equations.
    enum class Event : std::uint8_t { kInert, kOrdered, kReturn };
    std::vector<Event> events;
    size(events, graph.ops.size());
    for (std::size_t b = 0; b < count; ++b) {
      step(); const auto& block = graph.blocks[b];
      for (std::uint32_t p = 0; p < block.op_count; ++p) {
        step(); const OpId id{block.first_op.value + p};
        if (ordered(id)) {
          tails[b] = id;
          events[id.value] = Event::kOrdered;
        } else {
          const auto& op = graph.ops[id.value];
          if (op.life == ValueLife::kLive && std::holds_alternative<ValueReturn>(op.operation))
            events[id.value] = Event::kReturn;
        }
      }
      for (std::uint32_t e = 0; e < block.edge_count; ++e) {
        step(); const auto& edge = graph.edges[block.first_edge.value + e];
        if (edge.kind == FlowEdgeKind::kException) continue;
        ++offsets[edge.target.value + 1]; ++successors[b];
      }
    }
    for (std::size_t b = 0; b < count; ++b) { step(); offsets[b + 1] += offsets[b]; cursor[b] = offsets[b]; }
    size(incoming, graph.edges.size());
    for (const auto& edge : graph.edges) {
      step(); if (edge.kind != FlowEdgeKind::kException) incoming[cursor[edge.target.value]++] = edge.source.value;
    }
    // Serialize each normal component in reverse postorder. Catch entries are
    // separate roots; this ordering never proves cross-phase effect movement.
    const auto traverse = [&](bool pure_dependencies) {
      std::size_t finished = 0;
      std::fill(visited.begin(), visited.end(), 0); step(count);
      for (std::size_t root = 0; root < count; ++root) {
        step(); if (visited[root]) continue;
        std::size_t depth = 1; stack[0] = root; next[0] = 0; visited[root] = 1;
        while (depth) {
          step(); const auto b = stack[depth - 1]; const auto& block = graph.blocks[b];
          if ((!pure_dependencies || !tails[b]) && next[depth - 1] < block.edge_count) {
            const auto& edge = graph.edges[block.first_edge.value + next[depth - 1]++];
            if (edge.kind == FlowEdgeKind::kException) continue;
            const auto target = edge.target.value;
            if (!visited[target]) { visited[target] = 1; stack[depth] = target; next[depth++] = 0; }
          } else { finish[finished++] = b; --depth; }
        }
      }
      require(finished == count);
    };
    traverse(false);
    std::uint32_t position = 0;
    for (std::size_t n = count; n; --n) {
      step(); const auto& block = graph.blocks[finish[n - 1]];
      for (std::uint32_t p = 0; p < block.op_count; ++p) { step(); result.position[block.first_op.value + p] = position++; }
    }
    traverse(true);
    std::uint32_t component_count = 0;
    for (std::size_t n = count; n; --n) {
      step(); const auto root = finish[n - 1]; if (components[root]) continue;
      std::size_t depth = 1; stack[0] = root; components[root] = component_count;
      while (depth) {
        step(); const auto b = stack[--depth];
        for (auto p = offsets[b]; p < offsets[b + 1]; ++p) {
          step(); const auto source = incoming[p];
          if (tails[source] || components[source]) continue;
          components[source] = component_count; stack[depth++] = source;
        }
      }
      ++component_count;
    }
    std::vector<std::size_t> members, member_offsets;
    size(member_offsets, component_count + 1); size(members, count);
    for (const auto id : components) { step(); ++member_offsets[*id + 1]; }
    for (std::size_t c = 0; c < component_count; ++c) { step(); member_offsets[c + 1] += member_offsets[c]; cursor[c] = member_offsets[c]; }
    for (std::size_t b = 0; b < count; ++b) { step(); members[cursor[*components[b]]++] = b; }
    std::vector<EffectPredecessor> entries; size(entries, component_count);
    for (std::uint32_t c = 0; c < component_count; ++c) {
      step(); std::optional<EffectPredecessor> unique; bool differs = false;
      const auto merge = [&](EffectPredecessor input) { if (!unique) unique = input; else if (*unique != input) differs = true; };
      for (auto m = member_offsets[c]; m < member_offsets[c + 1]; ++m) {
        step(); const auto b = members[m];
        // Method and catch entries start an effect history even when a normal
        // backedge also reaches them. Root identity does not come from indegree.
        if (!b || (phased && graph.phases[b].phase == ExceptionPhase::kCatch) ||
            offsets[b] == offsets[b + 1]) merge(EntryEffect{});
        for (auto p = offsets[b]; p < offsets[b + 1]; ++p) {
          step(); const auto source = incoming[p];
          if (tails[source]) merge(*tails[source]);
          else if (*components[source] != c) {
            // Kosaraju emits condensation components in dependency order.
            require(*components[source] < c); merge(entries[*components[source]]);
          }
        }
      }
      require(unique.has_value());
      entries[c] = differs ? EffectPredecessor{EffectJoin{{static_cast<std::uint32_t>(members[member_offsets[c]])}}} : *unique;
    }
    for (std::size_t b = 0; b < count; ++b) {
      step(); auto previous = entries[*components[b]]; const auto& block = graph.blocks[b];
      for (std::uint32_t p = 0; p < block.op_count; ++p) {
        step(); const OpId id{block.first_op.value + p}; result.before[id.value] = previous;
        if (events[id.value] == Event::kOrdered) previous = id;
      }
    }
    // Backwards must-reach equations stop at each block's first real effect.
    // Every successor must agree on one endpoint. Real normal returns agree on
    // completion; unresolved pure cycles fail because termination cannot be
    // inferred from a CFG SCC. Return operands remain separately checked.
    // This complements before[] (past identity), rather than comparing counts.
    struct NormalReturn { bool operator==(const NormalReturn&) const = default; };
    using Endpoint = std::variant<std::monostate, OpId, NormalReturn>;
    std::vector<Endpoint> endpoints;
    std::vector<std::size_t> pending;
    std::vector<std::uint8_t> failed, queued;
    size(endpoints, count); size(pending, count);
    size(failed, count); size(queued, count);
    std::size_t queue_size = 0;
    for (std::size_t b = 0; b < count; ++b) {
      step(); const auto& block = graph.blocks[b];
      std::optional<OpId> head;
      for (std::uint32_t p = 0; p < block.op_count; ++p) {
        step(); const OpId id{block.first_op.value + p};
        if (events[id.value] == Event::kOrdered) { head = id; break; }
        // Semantic return ends normal source execution. Phased IR may still
        // retain its valueless Commit; that synthetic successor is not a
        // missing source return or permission to execute another language event.
        if (events[id.value] == Event::kReturn) {
          endpoints[b] = NormalReturn{}; break;
        }
      }
      if (head || std::holds_alternative<NormalReturn>(endpoints[b]) || !successors[b]) {
        if (head) endpoints[b] = *head;
        else if (!std::holds_alternative<NormalReturn>(endpoints[b])) for (auto p = block.op_count; p; --p) {
          step(); const auto& op = graph.ops[block.first_op.value+p-1];
          if (op.life != ValueLife::kLive) continue;
          if (std::holds_alternative<ValueReturn>(op.operation)) endpoints[b] = NormalReturn{};
          break;
        }
        queued[b] = 1; stack[queue_size++] = b;
      } else pending[b] = successors[b];
    }
    for (std::size_t first = 0; first < queue_size; ++first) {
      step(); const auto b = stack[first];
      for (auto p = offsets[b]; p < offsets[b + 1]; ++p) {
        step(); const auto parent = incoming[p]; if (queued[parent]) continue;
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
    if (queued[0]) if (const auto* first = std::get_if<OpId>(&endpoints[0])) result.first = *first;
    for (std::size_t b = 0; b < count; ++b) {
      step(); const auto& block = graph.blocks[b];
      Endpoint following; bool agrees = successors[b] != 0;
      for (std::uint32_t e = 0; e < block.edge_count; ++e) {
        step(); const auto& edge = graph.edges[block.first_edge.value + e];
        if (edge.kind == FlowEdgeKind::kException) continue;
        const auto target = edge.target.value;
        if (!queued[target] || std::holds_alternative<std::monostate>(endpoints[target]) ||
            (!std::holds_alternative<std::monostate>(following) && following != endpoints[target])) agrees = false;
        else following = endpoints[target];
      }
      if (!agrees) following = std::monostate{};
      for (auto p = block.op_count; p; --p) {
        step(); const OpId id{block.first_op.value + p - 1};
        if (const auto* next_effect = std::get_if<OpId>(&following)) result.after[id.value] = *next_effect;
        result.normal_return[id.value] = std::holds_alternative<NormalReturn>(following);
        if (events[id.value] == Event::kOrdered) following = id;
        else if (events[id.value] == Event::kReturn) following = NormalReturn{};
      }
    }
    result.allocated_bytes = initial.bytes - budget.bytes; result.work = initial.work - budget.work;
    return result;
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace
ScopedEffectOrder::ScopedEffectOrder(const analysis::ValueProgram& graph,
    std::size_t available_bytes)
    : graph_(graph), revision_(graph.revision), cfg_revision_(graph.cfg_revision),
      previous_(active_) {
  using namespace analysis;
  constexpr auto bytes_per_op = kOrderBytesPerOp + sizeof(OpId) + sizeof(ExecutionAnchor);
  if (graph.blocks.size() <= available_bytes / sizeof(DominatorNode)) {
    const auto blocks = graph.blocks.size() * sizeof(DominatorNode);
    if (graph.ops.size() <= (available_bytes - blocks) / bytes_per_op)
      bytes_ = blocks + graph.ops.size() * bytes_per_op;
  }
  active_ = this;
}
ScopedEffectOrder::~ScopedEffectOrder() { active_ = previous_; }
bool ScopedEffectOrder::Matches(const analysis::ValueProgram& graph) const {
  return bytes_ != 0 && &graph_ == &graph &&
      graph.revision == revision_ && graph.cfg_revision == cfg_revision_;
}
void ScopedEffectOrder::Clear() {
  order_.reset();
  std::vector<analysis::OpId>{}.swap(owners_);
  std::vector<ExecutionAnchor>{}.swap(anchors_);
}

std::variant<EffectOrder, analysis::ValueAvailabilityError> BuildEffectOrder(
    const analysis::ValueProgram& graph, analysis::SemanticBudget budget,
    std::span<const analysis::OpId> owners,
    std::span<const ExecutionAnchor> anchors,
    std::span<const analysis::OpId> receiver_guards) {
  auto* cache = ScopedEffectOrder::active_;
  if (!cache || !cache->Matches(graph) || !receiver_guards.empty())
    return BuildOrder(graph, budget, owners, anchors, OrderedDomain::kLanguageEffects, receiver_guards);

  using Error = analysis::ValueAvailabilityError;
  const bool comparable = cache->order_ && cache->owners_.size() == owners.size() &&
      cache->anchors_.size() == anchors.size();
  const auto comparison = comparable ? owners.size() + anchors.size() : 0;
  if (comparison > budget.work)
    return BuildOrder(graph, budget, owners, anchors, OrderedDomain::kLanguageEffects);
  budget.work -= comparison;
  if (comparable && std::ranges::equal(cache->owners_, owners) &&
      std::ranges::equal(cache->anchors_, anchors)) {
    MethodPerformanceScope performance(MethodPhase::kEffectOrder, true);
    const auto work = CopyWork(*cache->order_);
    if (work > budget.work) return Error::kWorkLimit;
    if (RetainedBytes(*cache->order_) > budget.bytes) return Error::kResourceLimit;
    try {
      auto result = *cache->order_;
      result.allocated_bytes = RetainedBytes(result);
      if (result.allocated_bytes > budget.bytes) return Error::kResourceLimit;
      result.work = work + comparison;
      performance.Measure(result.allocated_bytes, cache->bytes_, result.work);
      return result;
    } catch (const std::bad_alloc&) { return Error::kResourceLimit; }
  }
  // Callers that change execution ownership still validate it independently.
  auto built = BuildOrder(graph, budget, owners, anchors, OrderedDomain::kLanguageEffects);
  if (auto* result = std::get_if<EffectOrder>(&built)) {
    const auto available = budget.work - result->work;
    const auto work = CopyWork(*result) + owners.size() + anchors.size();
    if (work <= available) {
      // Release the old entries before copying. Both copies cannot borrow the
      // same cache reservation while they coexist.
      cache->Clear();
      try {
        cache->owners_.assign(owners.begin(), owners.end());
        cache->anchors_.assign(anchors.begin(), anchors.end());
        cache->order_.emplace(*result);
        result->work += work;
        const auto key_bytes = cache->owners_.capacity() * sizeof(analysis::OpId) +
            cache->anchors_.capacity() * sizeof(ExecutionAnchor);
        if (key_bytes > cache->bytes_ ||
            RetainedBytes(*cache->order_) > cache->bytes_ - key_bytes) cache->Clear();
      } catch (const std::bad_alloc&) { cache->Clear(); }
    }
    result->work += comparison;
  }
  return built;
}
std::variant<ExecutionAnchorOrder, analysis::ValueAvailabilityError>
BuildExecutionAnchorOrder(const analysis::ValueProgram& graph,
    std::span<const ExecutionAnchor> anchors, analysis::SemanticBudget budget) {
  if (anchors.size() != graph.ops.size())
    return analysis::ValueAvailabilityError::kInvalidGraph;
  auto built = BuildOrder(graph, budget, {}, anchors, OrderedDomain::kSelectedEvents);
  if (const auto* error = std::get_if<analysis::ValueAvailabilityError>(&built)) return *error;
  auto& order = std::get<EffectOrder>(built);
  return ExecutionAnchorOrder{std::move(order.after), order.allocated_bytes, order.work};
}

}
