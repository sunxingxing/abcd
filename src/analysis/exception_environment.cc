#include "abcd/analysis/exception_environment.h"
#include "abcd/analysis/exception_binding_view.h"
#include "abcd/analysis/detail/idf_scratch.h"
#include "phase_environment.h"

#include <algorithm>
#include <new>
#include <stdexcept>

namespace abcd::analysis {
namespace {
static_assert(kMaxNormalSuccessors <= std::numeric_limits<std::uint8_t>::digits);

bool ObservesEnvironment(const SemanticInstruction& instruction) {
  const auto& op = instruction.operation;
  if (std::holds_alternative<PopEnvironment>(op)) return false;
  const auto effects = instruction.effects.normal | instruction.effects.before_throw;
  return ObservesCurrentEnvironment(effects) ||
         std::holds_alternative<BufferedObjectCreation>(op) ||
         std::holds_alternative<BufferedArrayCreation>(op);
}

// Iterative Tarjan on the unchanged phased graph. Components finish in
// reverse topological order. Neutral cycles share their exit demand. A cycle
// containing a pop has no finite bound, and an observer requires exact state.
std::size_t ComputeDemand(std::span<const EnvironmentSite> sites,
                          const NormalFlow& graph, EnvironmentDemand& demand,
                          std::size_t bytes) {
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
            if (pop) finite = false;
          } else if (const auto next = demand.local_pops[target]) {
            after = std::max(after, *next);
          } else {
            finite = false;
          }
        }
        if (!finite) break;
        required = std::max(required, after + pop);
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
                std::span<const EnvironmentFrameEdge> alternative_arrivals) {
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
            ObservesEnvironment(flow.instructions[node.instruction.value]);
      }
      const auto bytes = ComputeDemand(sites, graph, *demand, budget.bytes - retained);
      const auto remaining = budget.bytes - retained - bytes;
      auto projected = AnalyzeEnvironmentSites(sites, graph, {remaining}, demand.get());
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
                             ExceptionEnvironmentUse use) {
  return AnalyzeBindings(flow, budget, use, {});
}

std::variant<EnvironmentCaptureRoutes, EnvironmentFrameError> AnalyzeEnvironmentCaptureRoutes(
    const ExceptionFlow& flow, std::span<const BoundLexicalSite> bindings, SemanticBudget budget) {
  using Error = EnvironmentFrameError;
  using detail::FrameTransition;
  auto work = budget.work;
  const auto step = [&](std::uint64_t count = 1) {
    if (count > work) throw Error::kWorkLimit;
    work -= count;
  };
  const auto result = [&](EnvironmentCaptureAncestry ancestry) {
    return EnvironmentCaptureRoutes{ancestry, budget.work - work};
  };
  try {
    if (bindings.empty()) return result(EnvironmentCaptureAncestry::kRebaseCells);

    enum class State : std::uint8_t { kUnreached, kFixed, kVarying };
    struct Depth {
      std::uint32_t local = 0;
      std::uint32_t ambient = 0;
      State state = State::kUnreached;
    };
    const auto count = flow.nodes.size();
    if (!count || count >= UINT32_MAX) return Error::kInput;
    step(count);
    detail::IdfScratch memory{budget.bytes};
    std::pmr::vector<Depth> before(count, {}, &memory);
    std::pmr::vector<ExceptionNodeId> pending(&memory);
    before.front().state = State::kFixed;
    pending.push_back({0});
    // A phase changes on its first arrival and at most once on disagreement.
    // A stack-changing backedge becomes varying without being unfolded.
    for (std::size_t i = 0; i < pending.size(); ++i) {
      step();
      const auto phase = pending[i];
      const auto& node = flow.nodes[phase.value];
      if (node.instruction.value >= flow.instructions.size() ||
          node.successor_count > node.successors.size()) return Error::kInput;
      auto outgoing = before[phase.value];
      const auto transition = detail::EnvironmentTransition(flow.instructions[node.instruction.value], node.phase);
      if (!transition) return Error::kInput;
      if (outgoing.state == State::kFixed) {
        // A new allocation cannot restore a consumed entry frame, even if it
        // returns the stack to the same numeric height.
        if (*transition == FrameTransition::kPush) ++outgoing.local;
        if (*transition == FrameTransition::kPop) {
          if (outgoing.local) --outgoing.local;
          else ++outgoing.ambient;
        }
      }
      for (std::size_t j = 0; j < node.successor_count; ++j) {
        step();
        const auto target = node.successors[j].target;
        if (target.value >= before.size()) return Error::kInput;
        auto& incoming = before[target.value];
        if (incoming.state == State::kUnreached) {
          incoming = outgoing;
        } else if (incoming.state == State::kFixed &&
            (outgoing.state == State::kVarying || incoming.local != outgoing.local ||
             incoming.ambient != outgoing.ambient)) {
          incoming.state = State::kVarying;
        } else {
          continue;
        }
        pending.push_back(target);
      }
    }

    auto ancestry = EnvironmentCaptureAncestry::kRebaseCells;
    for (const auto& binding : bindings) {
      step();
      const auto* expected = std::get_if<CapturedDepth>(&binding.binding.environment);
      if (binding.instruction >= count) return Error::kInput;
      const auto& node = flow.nodes[binding.instruction];
      const auto depth = before[binding.instruction];
      if (depth.state == State::kUnreached || node.phase != ExceptionPhase::kBefore) return Error::kInput;
      const auto& operation = flow.instructions[node.instruction.value].operation;
      const auto* load = std::get_if<LexicalLoad>(&operation);
      const auto* store = std::get_if<LexicalStore>(&operation);
      if (!load && !store) return Error::kInput;
      const auto& address = load ? load->address : store->address;
      if (address.slot.value != binding.binding.slot.value) return Error::kBinding;
      const bool selects_local = address.depth.value < depth.local;
      const bool matches = expected
          ? !selects_local && std::uint64_t{depth.ambient} + address.depth.value - depth.local == expected->value
          : selects_local;
      if (depth.state != State::kFixed || !matches)
        ancestry = EnvironmentCaptureAncestry::kPreserveChain;
    }
    return result(ancestry);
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
}  // namespace abcd::analysis
