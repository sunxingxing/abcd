#include "abcd/analysis/exception_environment.h"
#include "abcd/analysis/exception_binding_view.h"
#include "abcd/analysis/detail/idf_scratch.h"
#include "capture_flow.h"
#include "phase_environment.h"

#include <algorithm>
#include <new>
#include <stdexcept>

namespace abcd::analysis {
namespace {
static_assert(kMaxNormalSuccessors <= std::numeric_limits<std::uint8_t>::digits);

// Iterative Tarjan on the unchanged phased graph. Components finish in
// reverse topological order. Neutral cycles share their exit demand. A cycle
// containing a pop has no finite frame-availability bound. An observer
// requires exact state for both capture writes and source binding.
std::size_t ComputeDemand(std::span<const EnvironmentSite> sites,
                          const NormalFlow& graph, EnvironmentDemand& demand,
                          std::size_t bytes, detail::EnvironmentPopCheck pop_check) {
  struct Visit {
    std::uint32_t number = UINT32_MAX;
    std::uint32_t low = 0;
    std::uint32_t component = UINT32_MAX;
    std::uint8_t edge = 0;
  };
  const auto count = sites.size();
  constexpr auto kNodeBytes = sizeof(Visit) + 2 * sizeof(std::uint32_t) +
      sizeof(std::optional<std::uint32_t>);
  if (count > bytes / kNodeBytes) throw std::bad_alloc{};
  std::vector<Visit> visits(count);
  std::vector<std::uint32_t> active, dfs;
  active.reserve(count);
  dfs.reserve(count);
  demand.local_pops.resize(count);
  if (visits.capacity() > count || active.capacity() > count ||
      dfs.capacity() > count || demand.local_pops.capacity() > count)
    throw std::bad_alloc{};
  std::uint32_t number = 0;
  const auto enter = [&](std::uint32_t n) {
    visits[n].number = visits[n].low = number++;
    active.push_back(n);
    dfs.push_back(n);
  };
  for (std::uint32_t root = 0; root < count; ++root) {
    if (visits[root].number != UINT32_MAX) continue;
    enter(root);
    while (!dfs.empty()) {
      const auto n = dfs.back();
      auto& visit = visits[n];
      const auto& block = graph.blocks[n];
      if (visit.edge < block.successor_count) {
        const auto target = block.successors[visit.edge++].target.value;
        const auto& successor = visits[target];
        if (successor.number == UINT32_MAX) enter(target);
        else if (successor.component == UINT32_MAX)
          visit.low = std::min(visit.low, successor.number);
        continue;
      }
      dfs.pop_back();
      if (!dfs.empty()) {
        auto& parent = visits[dfs.back()];
        parent.low = std::min(parent.low, visit.low);
      }
      if (visit.low != visit.number) continue;

      auto first = active.size();
      do { visits[active[--first]].component = n; } while (active[first] != n);
      bool finite = true;
      std::uint32_t required = 0;
      for (const auto member : std::span(active).subspan(first)) {
        const auto& site = sites[member];
        const bool pop = std::holds_alternative<PopEnvironment>(site.operation);
        const bool consumes_frame = pop && pop_check == detail::EnvironmentPopCheck::kRequireFrame;
        const auto& source = graph.blocks[member];
        if (site.observes_environment ||
            (!pop && !std::holds_alternative<std::monostate>(site.operation))) {
          finite = false;
          break;
        }
        std::uint32_t after = 0;
        for (std::size_t i = 0; i < source.successor_count; ++i) {
          const auto target = source.successors[i].target.value;
          if (visits[target].component == n) {
            if (consumes_frame) finite = false;
          } else if (const auto next = demand.local_pops[target]) {
            after = std::max(after, *next);
          } else {
            finite = false;
          }
        }
        if (!finite) break;
        required = std::max(required, after + consumes_frame);
      }
      if (finite)
        for (const auto member : std::span(active).subspan(first))
          demand.local_pops[member] = required;
      active.resize(first);
    }
  }
  return count * kNodeBytes;
}
}

static std::variant<EnvironmentFlow, EnvironmentFlowFailure>
AnalyzeBindings(const ExceptionFlow& flow, EnvironmentBudget budget,
                ExceptionEnvironmentUse use,
                std::span<const EnvironmentFrameEdge> alternative_arrivals,
                EntryFrameCount entry_frames = {},
                detail::EnvironmentPopCheck pop_check = detail::EnvironmentPopCheck::kRequireFrame,
                std::shared_ptr<const EnvironmentDemand>* unresolved_demand = nullptr) {
  const auto count = flow.nodes.size();
  constexpr auto kSiteBytes = sizeof(EnvironmentSite) + sizeof(FlowBlock);
  if (count > UINT32_MAX || count > budget.bytes / kSiteBytes)
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  try {
    auto pending_arrivals = alternative_arrivals;
    std::vector<EnvironmentSite> sites;
    NormalFlow graph;
    sites.reserve(count);
    graph.blocks.reserve(count);
    if (sites.capacity() > count || graph.blocks.capacity() > count)
      return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
    for (std::size_t i = 0; i < count; ++i) {
      const auto& node = flow.nodes[i];
      if (node.instruction.value >= flow.instructions.size() ||
          node.successor_count > node.successors.size())
        return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, {}};
      const auto& instruction = flow.instructions[node.instruction.value];
      const auto transition = detail::EnvironmentTransition(instruction, node.phase);
      if (!transition)
        return EnvironmentFlowFailure{EnvironmentFlowError::kUnsupportedEffect, instruction.pc};
      EnvironmentOperation operation;
      switch (node.phase) {
        case ExceptionPhase::kBefore:
          if (const auto* load = std::get_if<LexicalLoad>(&instruction.operation))
            operation = *load;
          else if (const auto* store = std::get_if<LexicalStore>(&instruction.operation))
            operation = *store;
          break;
        case ExceptionPhase::kCommit:
          if (*transition == detail::FrameTransition::kPush)
            operation = std::get<PushEnvironment>(instruction.operation);
          else if (*transition == detail::FrameTransition::kPop)
            operation = PopEnvironment{};
          break;
        case ExceptionPhase::kCatch:
          break;
      }
      sites.push_back({instruction.pc, operation});
      FlowBlock block;
      block.begin = instruction.pc;
      block.end = instruction.pc;
      block.first_instruction = static_cast<std::uint32_t>(i);
      block.instruction_count = 1;
      for (std::uint8_t e = 0; e < node.successor_count; ++e) {
        const auto& arc = node.successors[e];
        if (arc.target.value >= count)
          return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, instruction.pc};
        if (!pending_arrivals.empty() && pending_arrivals.front().source.value == i &&
            pending_arrivals.front().ordinal == e) {
          if (arc.kind != ExceptionArcKind::kException ||
              pending_arrivals.front().kind != arc.kind || node.phase != ExceptionPhase::kBefore ||
              flow.nodes[arc.target.value].phase != ExceptionPhase::kCatch)
            return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, instruction.pc};
          pending_arrivals = pending_arrivals.subspan(1);
          continue;
        }
        block.successors[block.successor_count++] = {BlockId{arc.target.value},
            arc.kind == ExceptionArcKind::kFallthrough
                ? FlowEdgeKind::kFallthrough : FlowEdgeKind::kTaken};
      }
      graph.blocks.push_back(block);
    }
    if (!pending_arrivals.empty())
      return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, {}};
    auto retained = sites.capacity() * sizeof(EnvironmentSite) +
        graph.blocks.capacity() * sizeof(FlowBlock);
    std::shared_ptr<EnvironmentDemand> demand;
    const auto init_demand = [&] {
      if (budget.bytes - retained < sizeof(EnvironmentDemand)) throw std::bad_alloc{};
      demand = std::make_shared<EnvironmentDemand>();
      demand->entry_frames = entry_frames;
      retained += sizeof(EnvironmentDemand);
    };
    if (!alternative_arrivals.empty()) {
      init_demand();
      if (count > budget.bytes - retained) throw std::bad_alloc{};
      demand->alternative_arrivals.resize(count);
      if (demand->alternative_arrivals.capacity() > budget.bytes - retained) throw std::bad_alloc{};
      retained += demand->alternative_arrivals.capacity();
      for (const auto& arrival : alternative_arrivals)
        demand->alternative_arrivals[arrival.source.value] |= std::uint8_t{1} << arrival.ordinal;
    }
    auto result = AnalyzeEnvironmentSites(sites, graph, {budget.bytes - retained});
    const auto* failure = std::get_if<EnvironmentFlowFailure>(&result);
    if (use == ExceptionEnvironmentUse::kSource && failure &&
        failure->kind == EnvironmentFlowError::kAmbiguousJoin) {
      if (!demand) init_demand();
      for (std::size_t i = 0; i < count; ++i) {
        const auto& node = flow.nodes[i];
        sites[i].observes_environment = node.phase != ExceptionPhase::kCatch &&
            detail::ObservesEnvironment(flow.instructions[node.instruction.value]);
      }
      const auto bytes = ComputeDemand(sites, graph, *demand, budget.bytes - retained, pop_check);
      const auto remaining = budget.bytes - retained - bytes;
      auto projected = pop_check == detail::EnvironmentPopCheck::kRequireFrame
          ? AnalyzeEnvironmentSites(sites, graph, {remaining}, demand.get())
          : detail::AnalyzeCaptureEnvironmentSites(sites, graph, {remaining}, *demand);
      if (auto* proof = std::get_if<EnvironmentFlow>(&projected)) {
        proof->allocated_bytes += bytes;
        // Each DFS node/edge and each component member is visited a bounded
        // number of times, in addition to the initial exact census.
        constexpr std::uint64_t kDemandVisits = 16;
        proof->instruction_visits += count * kDemandVisits;
        result = std::move(projected);
      } else if (std::get<EnvironmentFlowFailure>(projected).kind ==
                 EnvironmentFlowError::kResourceLimit) {
        return projected;
      } else if (unresolved_demand) {
        *unresolved_demand = std::move(demand);
      }
    }
    if (auto* environments = std::get_if<EnvironmentFlow>(&result)) {
      environments->demand = std::move(demand);
      environments->allocated_bytes += retained;
      environments->instruction_visits += sites.size();
      if (!alternative_arrivals.empty()) environments->instruction_visits += count + alternative_arrivals.size();
    }
    return result;
  } catch (const std::bad_alloc&) {
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  } catch (const std::length_error&) {
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  }
}

std::variant<EnvironmentFlow, EnvironmentFlowFailure>
AnalyzeExceptionEnvironments(const ExceptionFlow& flow, EnvironmentBudget budget,
                             ExceptionEnvironmentUse use, EntryFrameCount entry_frames) {
  return AnalyzeBindings(flow, budget, use, {}, entry_frames);
}

std::variant<EnvironmentFlow, EnvironmentFlowFailure>
AnalyzeExceptionEnvironments(const ExceptionFlow& flow, EnvironmentBudget budget,
                             EntryFrameCount entry_frames,
                             std::shared_ptr<const EnvironmentDemand>& unresolved_demand) {
  unresolved_demand.reset();
  return AnalyzeBindings(flow, budget, ExceptionEnvironmentUse::kSource, {}, entry_frames,
                         detail::EnvironmentPopCheck::kRequireFrame, &unresolved_demand);
}

std::variant<CaptureEnvironmentBindings, EnvironmentFlowFailure>
AnalyzeCaptureEnvironmentBindings(const ExceptionFlow& flow, EnvironmentBudget budget) {
  auto result = AnalyzeBindings(flow, budget, ExceptionEnvironmentUse::kSource, {}, {},
                                detail::EnvironmentPopCheck::kIgnoreUnobservedFrame);
  if (const auto* failure = std::get_if<EnvironmentFlowFailure>(&result)) return *failure;
  auto& bindings = std::get<EnvironmentFlow>(result);
  return CaptureEnvironmentBindings{std::move(bindings.environments), std::move(bindings.before),
      std::move(bindings.bindings), bindings.allocated_bytes, bindings.instruction_visits};
}

namespace {
using CaptureRouteError = EnvironmentFrameError;
using RouteDepth = EnvironmentCaptureObservation;
using DepthState = RouteDepth::State;
struct CaptureRouteQuota {
  explicit CaptureRouteQuota(SemanticBudget limit) : memory(limit.bytes), work(limit.work) {}
  void Step(std::uint64_t count = 1) {
    if (count > work) throw CaptureRouteError::kWorkLimit;
    work -= count;
  }
  detail::IdfScratch memory;
  std::uint64_t work;
};
void IndexRouteEdges(const ExceptionFlow& flow, std::span<const EnvironmentFrameEdge> list,
    std::span<std::uint8_t> mask, std::span<const std::uint8_t> excluded, CaptureRouteQuota& quota) {
  for (const auto& edge : list) {
    quota.Step();
    if (edge.source.value >= flow.nodes.size()) throw CaptureRouteError::kInput;
    const auto& node = flow.nodes[edge.source.value];
    if (edge.ordinal >= node.successors.size() || edge.ordinal >= node.successor_count ||
        node.successors[edge.ordinal].kind != edge.kind) throw CaptureRouteError::kInput;
    const auto bit = static_cast<std::uint8_t>(std::uint8_t{1} << edge.ordinal);
    if ((mask[edge.source.value] & bit) ||
        (!excluded.empty() && (excluded[edge.source.value] & bit))) throw CaptureRouteError::kInput;
    mask[edge.source.value] |= bit;
  }
}
template<class State> struct CaptureRouteTable {
  std::span<State> before_transition;
  std::span<State> after_transition = {};
  std::span<const std::uint8_t> transition_edges = {};
  std::span<const std::uint8_t> blocked_commits = {};
  std::span<const std::uint8_t> inactive_edges = {};
};

template<class State, class Transfer, class Join>
void TraceRoutes(const ExceptionFlow& flow, CaptureRouteTable<State> table, CaptureRouteQuota& quota,
                 State entry, Transfer transfer, Join join) {
  struct Arrival {
    ExceptionNodeId phase;
    bool transitioned;
  };
  std::pmr::vector<Arrival> pending(&quota.memory);
  table.before_transition.front() = entry;
  pending.push_back({{0}, false});
  // A phase changes on its first arrival and at most once on disagreement,
  // within each state. The after state includes repeated transitions. Their
  // physical pushes and pops still update the chain, so a stack-changing
  // backedge degrades to varying rather than being unfolded.
  for (std::size_t i = 0; i < pending.size(); ++i) {
    quota.Step();
    const auto [phase, transitioned] = pending[i];
    const auto& node = flow.nodes[phase.value];
    if (node.instruction.value >= flow.instructions.size() ||
        node.successor_count > node.successors.size()) throw CaptureRouteError::kInput;
    auto outgoing = (transitioned ? table.after_transition : table.before_transition)[phase.value];
    const auto transition = detail::EnvironmentTransition(flow.instructions[node.instruction.value], node.phase);
    if (!transition) throw CaptureRouteError::kInput;
    transfer(phase, *transition, outgoing);
    for (std::size_t j = 0; j < node.successor_count; ++j) {
      quota.Step();
      const auto bit = static_cast<std::uint8_t>(std::uint8_t{1} << j);
      if (!table.inactive_edges.empty() && (table.inactive_edges[phase.value] & bit)) continue;
      const auto target = node.successors[j].target;
      if (target.value >= table.before_transition.size()) throw CaptureRouteError::kInput;
      const bool crosses = !table.transition_edges.empty() && (table.transition_edges[phase.value] & bit);
      const bool next_state = transitioned || crosses;
      if (next_state && !table.blocked_commits.empty() && table.blocked_commits[target.value]) continue;
      auto& incoming = (next_state ? table.after_transition : table.before_transition)[target.value];
      if (!join(incoming, outgoing)) continue;
      pending.push_back({target, next_state});
    }
  }
}

void TraceCaptureRoutes(const ExceptionFlow& flow, CaptureRouteTable<RouteDepth> table, CaptureRouteQuota& quota) {
  using detail::FrameTransition;
  const auto transfer = [](ExceptionNodeId, FrameTransition transition, RouteDepth& outgoing) {
    if (outgoing.hops == UINT32_MAX) throw CaptureRouteError::kResourceLimit;
    ++outgoing.hops;
    // Even a varying state retains a chain from its first incoming path.
    // Keep applying frame effects to that witness as it reaches other phases.
    auto& [local, outer] = outgoing.chain;
    // Pushing after consuming an entry frame cannot restore that frame.
    if (transition == FrameTransition::kPush) {
      if (local == UINT32_MAX) throw CaptureRouteError::kResourceLimit;
      ++local;
    } else if (transition == FrameTransition::kPop) {
      if (local) --local;
      else {
        if (outer.value == UINT32_MAX) throw CaptureRouteError::kResourceLimit;
        ++outer.value;
      }
    }
  };
  const auto join = [](RouteDepth& incoming, const RouteDepth& outgoing) {
    if (incoming.state == DepthState::kUnreached) {
      incoming = outgoing;
    } else if (incoming.state == DepthState::kFixed &&
        (outgoing.state == DepthState::kVarying || incoming.chain.locals != outgoing.chain.locals ||
         incoming.chain.outer != outgoing.chain.outer)) {
      incoming.state = DepthState::kVarying;
    } else {
      return false;
    }
    return true;
  };
  RouteDepth entry;
  entry.state = DepthState::kFixed;
  TraceRoutes(flow, table, quota, entry, transfer, join);
}

}  // namespace

std::variant<EnvironmentCaptureRoutes, EnvironmentFrameError> AnalyzeEnvironmentCaptureRoutes(
    const ExceptionFlow& flow, std::span<const BoundLexicalSite> bindings, SemanticBudget budget) {
  using Error = EnvironmentFrameError;
  try {
    if (bindings.empty()) return EnvironmentCaptureRoutes{EnvironmentCaptureAncestry::kRebaseCells, 0};
    const auto count = flow.nodes.size();
    if (!count || count >= UINT32_MAX) return Error::kInput;
    CaptureRouteQuota quota(budget);
    quota.Step(count);
    std::pmr::vector<RouteDepth> before(count, {}, &quota.memory);
    TraceCaptureRoutes(flow, {before}, quota);

    auto ancestry = EnvironmentCaptureAncestry::kRebaseCells;
    for (const auto& binding : bindings) {
      quota.Step();
      const auto* expected = std::get_if<CapturedDepth>(&binding.binding.environment);
      if (binding.instruction >= count) return Error::kInput;
      const auto& node = flow.nodes[binding.instruction];
      const auto depth = before[binding.instruction];
      if (depth.state == DepthState::kUnreached || node.phase != ExceptionPhase::kBefore) return Error::kInput;
      const auto& operation = flow.instructions[node.instruction.value].operation;
      const auto* load = std::get_if<LexicalLoad>(&operation);
      const auto* store = std::get_if<LexicalStore>(&operation);
      if (!load && !store) return Error::kInput;
      const auto& address = load ? load->address : store->address;
      if (address.slot.value != binding.binding.slot.value) return Error::kBinding;
      const bool selects_local = address.depth.value < depth.chain.locals;
      const bool matches = expected
          ? !selects_local && std::uint64_t{depth.chain.outer.value} + address.depth.value - depth.chain.locals == expected->value
          : selects_local;
      if (depth.state != DepthState::kFixed || !matches)
        ancestry = EnvironmentCaptureAncestry::kPreserveChain;
    }
    return EnvironmentCaptureRoutes{ancestry, budget.work - quota.work};
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<EnvironmentCaptureTransitions, EnvironmentFrameError>
AnalyzeEnvironmentCaptureTransitions(const ExceptionFlow& flow, std::span<const EnvironmentFrameEdge> transitions,
    std::span<const ExceptionNodeId> blocked_commits, std::span<const ExceptionNodeId> observations,
    SemanticBudget budget, std::span<const EnvironmentFrameEdge> inactive) {
  using Error = EnvironmentFrameError;
  try {
    const auto count = flow.nodes.size();
    if (!count || count >= UINT32_MAX || transitions.empty()) return Error::kInput;
    CaptureRouteQuota quota(budget);
    quota.Step(count);
    std::pmr::vector<RouteDepth> before(count, {}, &quota.memory), after(count, {}, &quota.memory);
    std::pmr::vector<std::uint8_t> edges(count, 0, &quota.memory), blocked(count, 0, &quota.memory);
    std::pmr::vector<std::uint8_t> excluded(&quota.memory);
    if (!inactive.empty()) { quota.Step(count); excluded.resize(count); }
    IndexRouteEdges(flow, inactive, excluded, {}, quota);
    IndexRouteEdges(flow, transitions, edges, excluded, quota);
    for (const auto phase : blocked_commits) {
      quota.Step();
      if (phase.value >= count || flow.nodes[phase.value].phase != ExceptionPhase::kCommit ||
          blocked[phase.value]) return Error::kInput;
      blocked[phase.value] = 1;
    }
    TraceCaptureRoutes(flow, {before, after, edges, blocked, excluded}, quota);
    EnvironmentCaptureTransitions result{{}, 0, true};
    if (observations.size() > quota.memory.Available() / sizeof(EnvironmentCaptureTransitionSite))
      return Error::kResourceLimit;
    result.sites.reserve(observations.size());
    if (result.sites.capacity() > quota.memory.Available() / sizeof(EnvironmentCaptureTransitionSite))
      return Error::kResourceLimit;
    for (const auto phase : observations) {
      quota.Step();
      if (phase.value >= count) return Error::kInput;
      const auto& first = before[phase.value];
      const auto& second = after[phase.value];
      result.exact &= first.state != DepthState::kVarying && second.state != DepthState::kVarying;
      result.sites.push_back({phase, first, second});
    }
    result.work = budget.work - quota.work;
    return result;
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<ExceptionBindingView, EnvironmentFlowFailure> ExceptionBindingView::Build(
    const ExceptionFlow& flow, const EnvironmentFrames& frames,
    std::span<const EnvironmentFrameEdge> alternative_arrivals, EnvironmentBudget budget) {
  if (alternative_arrivals.empty())
    return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, {}};
  for (const auto& edge : alternative_arrivals) {
    if (!frames.After(edge.source))
      return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, {}};
  }
  auto result = AnalyzeBindings(flow, budget, ExceptionEnvironmentUse::kSource, alternative_arrivals);
  if (const auto* failure = std::get_if<EnvironmentFlowFailure>(&result)) return *failure;
  auto bindings = std::get<EnvironmentFlow>(std::move(result));
  for (std::uint32_t n = 0; n < bindings.before.size(); ++n) {
    const auto before = frames.Before({n});
    if (before.has_value() != bindings.Reachable(n))
      return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph,
          flow.instructions[flow.nodes[n].instruction.value].pc};
  }
  bindings.instruction_visits += bindings.before.size() + alternative_arrivals.size();
  if (bindings.allocated_bytes > budget.bytes)
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  const auto routes = AnalyzeEnvironmentCaptureRoutes(flow, bindings.bindings,
      {budget.bytes - bindings.allocated_bytes, UINT64_MAX});
  if (const auto* error = std::get_if<EnvironmentFrameError>(&routes))
    return EnvironmentFlowFailure{*error == EnvironmentFrameError::kResourceLimit ?
        EnvironmentFlowError::kResourceLimit : EnvironmentFlowError::kInvalidGraph, {}};
  const auto& capture = std::get<EnvironmentCaptureRoutes>(routes);
  bindings.instruction_visits += capture.work;
  return ExceptionBindingView(std::move(bindings), capture.ancestry);
}

std::variant<EnvironmentBindingTransitions, EnvironmentFrameError>
AnalyzeEnvironmentBindingTransitions(const ExceptionFlow& flow, const ExceptionBindingView& view,
    std::span<const EnvironmentFrameEdge> transitions, std::span<const ExceptionNodeId> observations,
    SemanticBudget budget) {
  using Error = EnvironmentFrameError;
  using detail::FrameTransition;
  struct Binding {
    DepthState state = DepthState::kUnreached;
    EnvironmentRef current = CapturedDepth{};
    bool installed = false;
  };
  try {
    const auto count = flow.nodes.size();
    if (!count || count >= UINT32_MAX || transitions.empty() || view.Before().size() != count)
      return Error::kInput;
    CaptureRouteQuota quota(budget);
    quota.Step(count);
    std::pmr::vector<Binding> before(count, {}, &quota.memory), after(count, {}, &quota.memory);
    std::pmr::vector<std::uint8_t> edges(count, 0, &quota.memory);
    std::pmr::vector<std::optional<EnvironmentId>> allocations(count, {}, &quota.memory);
    IndexRouteEdges(flow, transitions, edges, {}, quota);
    for (const auto& edge : transitions) {
      quota.Step();
      if (edge.kind != ExceptionArcKind::kException) return Error::kInput;
    }
    for (const auto& allocation : view.Allocations()) {
      quota.Step();
      if (allocation.instruction >= count || allocations[allocation.instruction]) return Error::kInput;
      allocations[allocation.instruction] = allocation.environment;
    }
    const auto& layout = view.Environments();
    EnvironmentBindingTransitions result{};
    if (layout.Size() > quota.memory.Available()) return Error::kResourceLimit;
    result.initial_allocations.assign(layout.Size(), 1);
    quota.memory.Retain(result.initial_allocations.capacity());
    const auto transfer = [&](ExceptionNodeId phase, FrameTransition change, Binding& value) {
      if (change == FrameTransition::kPush) {
        const auto id = allocations[phase.value];
        if (!id || id->value >= result.initial_allocations.size()) throw Error::kCorrespondence;
        if (value.installed) result.initial_allocations[id->value] = 0;
        value.installed = true;
        if (value.state != DepthState::kFixed) return;
        const auto* definition = id ? layout.Find(*id) : nullptr;
        const auto& op = flow.instructions[flow.nodes[phase.value].instruction.value].operation;
        const auto* push = std::get_if<PushEnvironment>(&op);
        if (!definition || !push || push->slots != definition->allocation.slots ||
            push->scope != definition->allocation.scope) throw Error::kCorrespondence;
        if (value.current != definition->parent) value.state = DepthState::kVarying;
        else value.current = *id;
      } else if (change == FrameTransition::kPop && value.state == DepthState::kFixed) {
        auto parent = layout.Ancestor(value.current, {1});
        if (const auto* ref = std::get_if<EnvironmentRef>(&parent)) value.current = *ref;
        else throw Error::kBinding;
      }
    };
    const auto join = [](Binding& dest, const Binding& source) {
      if (dest.state == DepthState::kUnreached) { dest = source; return true; }
      bool changed = false;
      if (source.installed && !dest.installed) { dest.installed = true; changed = true; }
      if (dest.state == DepthState::kFixed &&
          (source.state == DepthState::kVarying || source.current != dest.current)) {
        dest.state = DepthState::kVarying; changed = true;
      }
      return changed;
    };
    TraceRoutes(flow, CaptureRouteTable<Binding>{before, after, edges}, quota,
        Binding{DepthState::kFixed, CapturedDepth{}}, transfer, join);
    if (observations.size() > quota.memory.Available() / sizeof(EnvironmentBindingTransitionSite))
      return Error::kResourceLimit;
    result.sites.reserve(observations.size());
    if (result.sites.capacity() > quota.memory.Available() / sizeof(EnvironmentBindingTransitionSite))
      return Error::kResourceLimit;
    for (const auto phase : observations) {
      quota.Step();
      if (phase.value >= count) return Error::kInput;
      EnvironmentBindingTransitionSite site{phase, {}, {}};
      const auto binding = [](const Binding& value) -> std::optional<EnvironmentRef> {
        if (value.state == DepthState::kVarying) throw Error::kBinding;
        if (value.state == DepthState::kFixed) return value.current;
        return {};
      };
      site.before = binding(before[phase.value]);
      site.after = binding(after[phase.value]);
      result.sites.push_back(site);
    }
    result.work = budget.work - quota.work;
    return result;
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::analysis
