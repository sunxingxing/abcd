#include "abcd/analysis/environment_frame_routes.h"

#include <stdexcept>

#include "abcd/analysis/detail/idf_scratch.h"
#include "phase_environment.h"

namespace abcd::analysis {
namespace {
using Error = EnvironmentFrameError;
using detail::FrameTransition;
using Position = EnvironmentFrameRoutePosition;
struct Route {
  std::optional<std::uint32_t> anchor;
  std::uint32_t pops = 0;
  bool operator==(const Route&) const = default;
};
struct Port {
  ExceptionArcKind kind;
  Route route;
  bool operator==(const Port&) const = default;
};
struct Cut {
  std::array<Port, kMaxNormalSuccessors> ports{};
  ExceptionPhase phase{};
  FrameTransition transition{};
  std::uint16_t slots = 0;
  std::uint8_t successors = 0;
  bool caller = false;
};
struct Routes {
  explicit Routes(detail::IdfScratch& memory) : cuts(&memory) {}
  std::pmr::vector<Cut> cuts;
  Route entry;
};
bool CanMove(const ExceptionNode& node, const SemanticInstruction& instruction, FrameTransition transition) {
  if (node.phase == ExceptionPhase::kCatch || transition == FrameTransition::kPush) return false;
  if (node.phase == ExceptionPhase::kCommit) return true;
  const auto& effects = instruction.effects;
  const bool pop = std::holds_alternative<PopEnvironment>(instruction.operation);
  return !node.exception && effects.exceptional == ExceptionalCompletion::kImpossible &&
      effects.before_throw == LanguageEffect::kNone &&
      effects.normal == (pop ? LanguageEffect::kEnvironmentRead | LanguageEffect::kEnvironmentWrite
                            : LanguageEffect::kNone);
}
Routes IndexRoutes(const ExceptionFlow& flow, std::span<const EnvironmentFrameRouteAnchor> anchors,
    bool original, detail::IdfScratch& memory, std::uint64_t& work) {
  const auto step = [&](std::uint64_t count = 1) {
    if (count > work) throw Error::kWorkLimit;
    work -= count;
  };
  const auto count = flow.nodes.size();
  if (count == 0) throw Error::kInput;
  if (count >= UINT32_MAX || anchors.size() > count) throw Error::kResourceLimit;
  step(count);
  std::pmr::vector<std::optional<Route>> routes(count, {}, &memory);
  std::pmr::vector<std::optional<std::uint32_t>> cuts(count, {}, &memory);
  std::pmr::vector<std::uint8_t> live(count, 0, &memory), left(count, 0, &memory), pops(count, 0, &memory);
  std::pmr::vector<ExceptionNodeId> reachable(&memory), ready(&memory), incoming(&memory);
  std::pmr::vector<std::size_t> first(count + 1, 0, &memory);
  Routes result(memory);
  result.cuts.resize(anchors.size());
  bool bounded = false, has_exit = false;
  for (std::uint32_t i = 0; i < anchors.size(); ++i) {
    step();
    const auto id = original ? anchors[i].original : anchors[i].lowered;
    if (id.value >= count || cuts[id.value]) throw Error::kInput;
    cuts[id.value] = i;
    if (anchors[i].position == Position::kEntry) {
      bounded = true;
      reachable.push_back(id);
      live[id.value] = 1;
    }
    has_exit |= anchors[i].position == Position::kExit;
  }
  if (!bounded) {
    if (has_exit) throw Error::kInput;
    reachable.push_back({0});
    live[0] = 1;
  }
  for (std::size_t p = 0; p < reachable.size(); ++p) {
    step();
    const auto id = reachable[p].value;
    const auto& node = flow.nodes[id];
    if (node.instruction.value >= flow.instructions.size() ||
        node.successor_count > node.successors.size()) throw Error::kInput;
    const auto& instruction = flow.instructions[node.instruction.value];
    const auto transition = detail::EnvironmentTransition(instruction, node.phase);
    if (!transition) throw Error::kInput;
    if (cuts[id]) {
      auto& cut = result.cuts[*cuts[id]];
      routes[id] = Route{cuts[id], 0};
      ready.push_back({id});
      if (anchors[*cuts[id]].position == Position::kExit) continue;
      cut.phase = node.phase;
      cut.transition = *transition;
      if (*transition == FrameTransition::kPush)
        cut.slots = std::get<PushEnvironment>(instruction.operation).slots;
      cut.successors = node.successor_count;
      cut.caller = node.exception && !node.exception->target;
    } else {
      if (!CanMove(node, instruction, *transition)) throw Error::kCorrespondence;
      left[id] = node.successor_count;
      pops[id] = *transition == FrameTransition::kPop;
      if (!node.successor_count) {
        if (node.phase != ExceptionPhase::kCommit ||
            !std::holds_alternative<ReturnOperation>(instruction.operation)) throw Error::kCorrespondence;
        routes[id] = Route{};
        ready.push_back({id});
      }
    }
    for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      step();
      const auto dest = node.successors[e].target;
      if (dest.value >= count) throw Error::kInput;
      if (!cuts[id]) ++first[dest.value + 1];
      if (!live[dest.value]) {
        live[dest.value] = 1;
        reachable.push_back(dest);
      }
    }
  }
  for (std::size_t n = 1; n < first.size(); ++n) {
    step();
    first[n] += first[n - 1];
  }
  incoming.resize(first.back());
  {
    auto insertion = std::pmr::vector<std::size_t>{first, &memory};
    for (const auto id : reachable) {
      step();
      if (cuts[id.value]) continue;
      const auto& node = flow.nodes[id.value];
      for (std::uint8_t e = 0; e < node.successor_count; ++e) {
        step();
        incoming[insertion[node.successors[e].target.value]++] = id;
      }
    }
  }
  // Each interior contributes one route. Distinct predecessors may share it;
  // an interior branch can be hidden only if all its exits have that route.
  // A cycle with no matched event cannot reach the ready queue.
  for (std::size_t p = 0; p < ready.size(); ++p) {
    step();
    const auto v = ready[p].value;
    for (auto i = first[v]; i < first[v + 1]; ++i) {
      step();
      const auto from = incoming[i].value;
      if (routes[from] && routes[from] != routes[v]) throw Error::kCorrespondence;
      routes[from] = routes[v];
      if (!--left[from]) {
        routes[from]->pops += pops[from];
        ready.push_back({from});
      }
    }
  }
  if (ready.size() != reachable.size()) throw Error::kCorrespondence;
  for (std::uint32_t i = 0; i < anchors.size(); ++i) {
    step();
    const auto id = original ? anchors[i].original : anchors[i].lowered;
    if (!live[id.value]) throw Error::kCorrespondence;
    if (anchors[i].position == Position::kExit) continue;
    const auto& node = flow.nodes[id.value];
    for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      step();
      const auto& arc = node.successors[e];
      result.cuts[i].ports[e] = {arc.kind, *routes[arc.target.value]};
    }
  }
  if (!bounded) result.entry = *routes[0];
  return result;
}
}  // namespace

std::variant<std::uint64_t, EnvironmentFrameError> VerifyEnvironmentFrameRoutes(
    const ExceptionFlow& original, const ExceptionFlow& lowered,
    std::span<const EnvironmentFrameRouteAnchor> anchors, SemanticBudget budget) {
  try {
    detail::IdfScratch memory(budget.bytes);
    auto work = budget.work;
    const auto left = IndexRoutes(original, anchors, true, memory, work);
    const auto right = IndexRoutes(lowered, anchors, false, memory, work);
    if (left.entry != right.entry) return Error::kCorrespondence;
    for (std::size_t i = 0; i < anchors.size(); ++i) {
      if (work == 0) return Error::kWorkLimit;
      --work;
      const auto& a = left.cuts[i];
      const auto& b = right.cuts[i];
      if (a.phase != b.phase || a.transition != b.transition || a.slots != b.slots ||
          a.caller != b.caller || a.successors != b.successors) return Error::kCorrespondence;
      if (anchors[i].inverted_branch) {
        if (a.successors != 2 || a.ports[0].kind != b.ports[0].kind ||
            a.ports[1].kind != b.ports[1].kind || a.ports[0].kind == a.ports[1].kind ||
            (a.ports[0].kind != ExceptionArcKind::kTaken && a.ports[0].kind != ExceptionArcKind::kFallthrough) ||
            (a.ports[1].kind != ExceptionArcKind::kTaken && a.ports[1].kind != ExceptionArcKind::kFallthrough) ||
            a.ports[0].route != b.ports[1].route || a.ports[1].route != b.ports[0].route)
          return Error::kCorrespondence;
      } else if (a.ports != b.ports) {
        return Error::kCorrespondence;
      }
    }
    return budget.work - work;
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::analysis
