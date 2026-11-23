#include "abcd/analysis/exception_environment.h"

#include <algorithm>
#include <new>
#include <stdexcept>

namespace abcd::analysis {
namespace {
bool HasEffect(LanguageEffect effects, LanguageEffect flag) {
  return (static_cast<std::uint16_t>(effects) &
          static_cast<std::uint16_t>(flag)) != 0;
}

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

std::variant<EnvironmentFlow, EnvironmentFlowFailure>
AnalyzeExceptionEnvironments(const ExceptionFlow& flow, EnvironmentBudget budget,
                             ExceptionEnvironmentUse use) {
  const auto count = flow.nodes.size();
  constexpr auto kSiteBytes = sizeof(EnvironmentSite) + sizeof(FlowBlock);
  if (count > UINT32_MAX || count > budget.bytes / kSiteBytes)
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  try {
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
      const auto& effects = instruction.effects;
      const auto* push = std::get_if<PushEnvironment>(&instruction.operation);
      const bool pop = std::holds_alternative<PopEnvironment>(instruction.operation);
      const bool native_suspension = std::holds_alternative<AwaitValue>(instruction.operation) ||
          std::holds_alternative<YieldValue>(instruction.operation);
      // Pinned interpreter EXCEPTION retains the selected frame's env. NEWLEXENV
      // installs it only after abrupt-completion checks; POPLEXENV is normal-only.
      // v7 SaveFrameToContext saves the lexenv; GeneratorReEnter restores it.
      // Only owner-normalized await/yield preserves this identity on resume or
      // injected throw. This says nothing about mutation of captured cell values.
      if (HasEffect(effects.before_throw, LanguageEffect::kEnvironmentWrite) ||
          HasEffect(effects.normal, LanguageEffect::kEnvironmentWrite) != (push || pop) ||
          (!native_suspension &&
           (HasEffect(effects.normal, LanguageEffect::kSuspension) ||
            HasEffect(effects.before_throw, LanguageEffect::kSuspension))))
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
          if (push) operation = *push;
          else if (pop) operation = PopEnvironment{};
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
      block.successor_count = node.successor_count;
      for (std::size_t e = 0; e < node.successor_count; ++e) {
        if (node.successors[e].target.value >= count)
          return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, instruction.pc};
        block.successors[e] = {BlockId{node.successors[e].target.value},
            node.successors[e].kind == ExceptionArcKind::kFallthrough
                ? FlowEdgeKind::kFallthrough : FlowEdgeKind::kTaken};
      }
      graph.blocks.push_back(block);
    }
    const auto retained = sites.capacity() * sizeof(EnvironmentSite) +
        graph.blocks.capacity() * sizeof(FlowBlock);
    auto result = AnalyzeEnvironmentSites(sites, graph, {budget.bytes - retained});
    const auto* failure = std::get_if<EnvironmentFlowFailure>(&result);
    if (use == ExceptionEnvironmentUse::kSource && failure &&
        failure->kind == EnvironmentFlowError::kAmbiguousJoin) {
      if (budget.bytes - retained < sizeof(EnvironmentDemand))
        return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
      for (std::size_t i = 0; i < count; ++i) {
        const auto& node = flow.nodes[i];
        sites[i].observes_environment = node.phase != ExceptionPhase::kCatch &&
            ObservesEnvironment(flow.instructions[node.instruction.value]);
      }
      auto demand = std::make_shared<EnvironmentDemand>();
      const auto bytes = ComputeDemand(sites, graph, *demand,
                                       budget.bytes - retained - sizeof(EnvironmentDemand));
      const auto remaining = budget.bytes - retained - bytes - sizeof(EnvironmentDemand);
      auto projected = AnalyzeEnvironmentSites(sites, graph, {remaining}, demand.get());
      if (auto* proof = std::get_if<EnvironmentFlow>(&projected)) {
        proof->demand = std::move(demand);
        proof->allocated_bytes += bytes + sizeof(EnvironmentDemand);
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
      environments->allocated_bytes += retained;
      environments->instruction_visits += sites.size();
    }
    return result;
  } catch (const std::bad_alloc&) {
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  } catch (const std::length_error&) {
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  }
}
}  // namespace abcd::analysis
