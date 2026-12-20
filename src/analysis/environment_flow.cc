// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include <memory_resource>
#include "abcd/analysis/environment_flow.h"
#include "phase_environment.h"

#include <map>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace abcd::analysis {
std::variant<EnvironmentFlow, EnvironmentFlowFailure> detail::AnalyzeEnvironmentGraph(
    std::span<const EnvironmentSite> sites, EnvironmentGraph graph, const EnvironmentDemand* demand, detail::EnvironmentPopCheck pop_check) {
  if (sites.size() > UINT32_MAX)
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  std::size_t covered = 0;
  for (std::size_t block = 0; block < graph.Size(); ++block) {
    const auto count = graph.InstructionCount(block);
    if (!graph.ValidBlock(block))
      return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, graph.Begin(block)};
    const auto pc = graph.Begin(block);
    if (graph.First(block) != covered || count == 0 || count > sites.size() - covered)
      return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, pc};
    covered += count;
    for (std::size_t i = 0; i < graph.EdgeCount(block); ++i) {
      const auto edge = graph.Edge(block, i);
      if (!edge) continue;
      if (edge->target.value >= graph.Size())
        return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph,
                                      pc};
      switch (edge->kind) {
        case FlowEdgeKind::kTaken:
        case FlowEdgeKind::kFallthrough:
          break;
        case FlowEdgeKind::kResume:
          return EnvironmentFlowFailure{EnvironmentFlowError::kResumeEdge,
                                        pc};
        default:
          return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph,
                                        pc};
      }
    }
  }
  if (graph.Size() == 0 || covered != sites.size())
    return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, {}};
  if (demand && (demand->local_pops.size() != sites.size() ||
                 graph.Size() != sites.size()))
    return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, {}};
  try {
    std::size_t pushes = 0, accesses = 0;
    for (const auto& instruction : sites) {
      const auto& operation = instruction.operation;
      if (std::holds_alternative<PushEnvironment>(operation)) {
        ++pushes;
      } else if (std::holds_alternative<LexicalLoad>(operation) ||
                 std::holds_alternative<LexicalStore>(operation)) {
        ++accesses;
      }
    }
    const bool capture_layout = pop_check == detail::EnvironmentPopCheck::kIgnoreUnobservedFrame;
    PhaseArena layout_memory;
    std::pmr::vector<std::optional<EnvironmentRef>> entries{&layout_memory};
    std::vector<std::optional<EnvironmentRef>> before;
    std::pmr::vector<BlockId> pending{&layout_memory};
    std::pmr::vector<EnvironmentDefinition> definitions{&layout_memory};
    std::vector<BoundLexicalSite> bindings;
    std::vector<EnvironmentAllocation> allocations;
    std::pmr::vector<std::uint64_t> available_depth{&layout_memory};
    std::vector<std::uint8_t> unobserved;
    const auto reserve = [&](auto& storage,
                                      std::size_t count) {
      if (count > storage.max_size())
        return false;
      storage.reserve(count);
      return true;
    };
    if (!reserve(entries, graph.Size()) ||
        !reserve(pending, graph.Size()) ||
        !reserve(before, sites.size()) ||
        !reserve(definitions, pushes) || !reserve(bindings, accesses) ||
        (!capture_layout && !reserve(allocations, pushes)) ||
        (demand && (!reserve(available_depth, pushes) ||
                    !reserve(unobserved, sites.size()))))
      return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
    entries.resize(graph.Size());
    before.resize(sites.size());
    if (demand) unobserved.resize(sites.size());
    if (demand && demand->local_pops[0] == 0) unobserved[0] = true;
    else entries[0] = CapturedDepth{0};
    pending.push_back({0});
    const auto available = [&](EnvironmentRef head) {
      if (const auto* local = std::get_if<EnvironmentId>(&head)) return available_depth[local->value];
      return demand->entry_frames.Available({0, std::get<CapturedDepth>(head)});
    };
    // Capture consumers need entry-relative ancestry and slot bounds. Loop
    // renewal can select different physical frames with the same layout,
    // all of which still isolate their local writes from the creator.
    // This index exists only for the capture view, never for source bindings.
    using Layout = std::pair<EnvironmentRef, std::uint16_t>;
    const auto compare = [&](const Layout& a, const Layout& b) {
      return a < b;
    };
    std::pmr::map<Layout, EnvironmentId, decltype(compare)> layouts(compare, &layout_memory);
    // Flat agreement lattice: unseen -> one environment site -> conflict.
    // A block is scheduled only on the first transition. Matching backedges
    // need no reprocessing; any later disagreement invalidates the whole
    // result. Only capture analysis uses layout IDs in place of physical IDs.
    for (std::size_t cursor = 0; cursor < pending.size(); ++cursor) {
      const auto id = pending[cursor];
      if (demand && unobserved[id.value]) {
        const auto bound = *demand->local_pops[id.value];
        const auto& site = sites[id.value];
        const bool pop = std::holds_alternative<PopEnvironment>(site.operation);
        const bool consumes_frame = pop && pop_check == detail::EnvironmentPopCheck::kRequireFrame;
        // Replay the demand on every original edge, including exception
        // arcs. The capture view tracks observations without moving a pop.
        if (site.observes_environment ||
            (!pop && !std::holds_alternative<std::monostate>(site.operation)) ||
            bound < consumes_frame)
          return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, site.pc};
        for (std::size_t i = 0; i < graph.EdgeCount(id.value); ++i) {
          const auto edge = graph.Edge(id.value, i);
          if (!edge) continue;
          const auto target = edge->target;
          const auto next = demand->local_pops[target.value];
          if (!next || *next > bound - consumes_frame)
            return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, site.pc};
          if (!unobserved[target.value]) {
            if (entries[target.value])
              return EnvironmentFlowFailure{EnvironmentFlowError::kAmbiguousJoin,
                                            graph.Begin(target.value)};
            unobserved[target.value] = true;
            pending.push_back(target);
          }
        }
        continue;
      }
      auto current = *entries[id.value];
      const auto first = graph.First(id.value);
      const auto end = first + graph.InstructionCount(id.value);
      for (std::size_t i = first; i < end; ++i) {
        const auto& instruction = sites[i];
        before[i] = current;
        const auto& operation = instruction.operation;
        if (const auto* push = std::get_if<PushEnvironment>(&operation)) {
          const EnvironmentId allocated{
              static_cast<std::uint32_t>(definitions.size())};
          if (capture_layout) {
            const auto [layout, fresh] = layouts.try_emplace(
                Layout{current, push->slots}, allocated);
            if (!fresh) {
              current = layout->second;
              continue;
            }
          } else {
            allocations.push_back({static_cast<std::uint32_t>(i), allocated});
          }
          if (demand) available_depth.push_back(available(current) + 1);
          definitions.push_back({current, capture_layout ? PushEnvironment{push->slots, {}} : *push});
          current = allocated;
        } else if (std::holds_alternative<PopEnvironment>(operation)) {
          if (const auto* local = std::get_if<EnvironmentId>(&current)) {
            current = definitions[local->value].parent;
          } else {
            const auto capture = std::get<CapturedDepth>(current);
            if (capture.value == UINT32_MAX)
              return EnvironmentFlowFailure{EnvironmentFlowError::kBinding,
                                            instruction.pc,
                                            {},
                                            EnvironmentError::kDepthRange};
            current = CapturedDepth{capture.value + 1};
          }
        }
      }
      for (std::size_t i = 0; i < graph.EdgeCount(id.value); ++i) {
        const auto edge = graph.Edge(id.value, i);
        if (!edge) continue;
        const auto target = edge->target;
        auto& entry = entries[target.value];
        if (demand && demand->local_pops[target.value]) {
          const bool can_project = available(current) >= *demand->local_pops[target.value];
          if (can_project ? entry.has_value() : unobserved[target.value])
            return EnvironmentFlowFailure{EnvironmentFlowError::kAmbiguousJoin,
                                          graph.Begin(target.value)};
          if (can_project) {
            if (!unobserved[target.value]) {
              unobserved[target.value] = true;
              pending.push_back(target);
            }
            continue;
          }
        }
        // The source view needs an identical physical binding. The capture
        // view needs only agreeing sender-relative ancestry and true slot bounds.
        if (entry && *entry != current)
          return EnvironmentFlowFailure{EnvironmentFlowError::kAmbiguousJoin,
                                        graph.Begin(target.value)};
        if (!entry) {
          entry = current;
          pending.push_back(target);
        }
      }
    }
    layouts.clear();
    auto indexed = EnvironmentIndex::Build(definitions);
    if (const auto* error = std::get_if<EnvironmentError>(&indexed))
      return EnvironmentFlowFailure{
          EnvironmentFlowError::kBinding, {}, {}, *error};
    auto& environments = std::get<EnvironmentIndex>(indexed);
    for (std::size_t i = 0; i < sites.size(); ++i) {
      if (!before[i]) continue;
      const auto& instruction = sites[i];
      const auto& operation = instruction.operation;
      const LexicalAddress* address = nullptr;
      if (const auto* load = std::get_if<LexicalLoad>(&operation))
        address = &load->address;
      if (const auto* store = std::get_if<LexicalStore>(&operation))
        address = &store->address;
      if (!address) continue;
      const auto bound = environments.Resolve(*before[i], *address);
      if (const auto* error = std::get_if<EnvironmentError>(&bound))
        return EnvironmentFlowFailure{
            EnvironmentFlowError::kBinding, instruction.pc, {}, *error};
      bindings.push_back(
          {static_cast<std::uint32_t>(i), std::get<LexicalBinding>(bound)});
    }
    auto result = EnvironmentFlow{std::move(environments),
                           std::move(before),
                           std::move(bindings),
                           std::move(allocations)};
    result.unobserved = std::move(unobserved);
    return result;
  } catch (const std::length_error&) {
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  } catch (const std::bad_alloc&) {
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  }
}

std::variant<EnvironmentFlow, EnvironmentFlowFailure> AnalyzeEnvironmentSites(
    std::span<const EnvironmentSite> sites, const NormalFlow& graph, const EnvironmentDemand* demand) {
  return detail::AnalyzeEnvironmentGraph(sites, detail::EnvironmentGraph(graph), demand, detail::EnvironmentPopCheck::kRequireFrame);
}

std::variant<EnvironmentFlow, EnvironmentFlowFailure> AnalyzeEnvironments(
    const abc::MethodBody& body, const NormalFlow& graph,
    std::uint64_t frame_size) {
  if (!body.tries.empty() || !body.handlers.empty())
    return EnvironmentFlowFailure{EnvironmentFlowError::kExceptionRegions, {}};
  if (body.instructions.size() > UINT32_MAX)
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  try {
    std::vector<EnvironmentSite> sites;
    sites.reserve(body.instructions.size());
    for (const auto& instruction : body.instructions) {
      const auto lifted = LiftLexicalInstruction(instruction.decoded, frame_size);
      if (const auto* error = std::get_if<LexicalError>(&lifted);
          error && *error != LexicalError::kUnsupportedOpcode)
        return EnvironmentFlowFailure{EnvironmentFlowError::kMalformedLexical,
                                      instruction.offset, *error};
      EnvironmentOperation operation;
      std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, PushEnvironment> ||
                      std::is_same_v<T, PopEnvironment> ||
                      std::is_same_v<T, LexicalLoad> ||
                      std::is_same_v<T, LexicalStore>) {
          operation = value;
        } else {
          // Module-owned Sendable storage (and reading its separate class
          // owner through SFunctionEnv) never changes this ordinary chain.
          static_assert(std::is_same_v<T, CurrentEnvironment> ||
                        std::is_same_v<T, PushSendableEnvironment> ||
                        std::is_same_v<T, SendableLoad> || std::is_same_v<T, SendableStore> ||
                        std::is_same_v<T, SendableClassLoad> ||
                        std::is_same_v<T, LexicalError>);
        }
      }, lifted);
      sites.push_back({instruction.offset, operation, std::holds_alternative<SendableClassLoad>(lifted)});
    }
    auto result = AnalyzeEnvironmentSites(sites, graph);
    return result;
  } catch (const std::length_error&) {
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  } catch (const std::bad_alloc&) {
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  }
}
}  // namespace abcd::analysis
