// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/environment_frame_routes.h"

#include <limits>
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
  ExceptionNodeId node{};
  Position position = Position::kEvent;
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
    bool original, detail::IdfScratch& memory, std::uint64_t& work, bool discover = false,
    std::span<const ExceptionNodeId> exits = {}, const EnvironmentFrameRouteConditions& conditions = {}) {
  const auto step = [&](std::uint64_t count = 1) {
    if (count > work) throw Error::kWorkLimit;
    work -= count;
  };
  const auto count = flow.nodes.size();
  if (count == 0) throw Error::kInput;
  if (count >= UINT32_MAX || anchors.size() > count || exits.size() > count - anchors.size())
    throw Error::kResourceLimit;
  step(count);
  std::pmr::vector<std::optional<Route>> routes(count, {}, &memory);
  std::pmr::vector<std::optional<std::uint32_t>> cuts(count, {}, &memory);
  std::pmr::vector<std::uint8_t> live(count, 0, &memory), left(count, 0, &memory), pops(count, 0, &memory);
  std::pmr::vector<std::uint8_t> diverges(discover ? count : 0, 0, &memory);
  const auto blocked_commits = original ? conditions.original_blocked_commits : conditions.lowered_blocked_commits;
  const auto nonthrowing = original ? conditions.original_nonthrowing : conditions.lowered_nonthrowing;
  enum class Exclusion : std::uint8_t { kNone, kCommit, kException };
  std::pmr::vector<Exclusion> excluded(&memory);
  if (!blocked_commits.empty() || !nonthrowing.empty()) {
    step(count);
    excluded.resize(count);
  }
  const auto mark = [&](auto sites, ExceptionPhase phase, Exclusion kind) {
    for (const auto id : sites) {
      step();
      if (id.value >= count || flow.nodes[id.value].phase != phase ||
          excluded[id.value] != Exclusion::kNone ||
          (kind == Exclusion::kException && !flow.nodes[id.value].exception)) throw Error::kInput;
      if (kind == Exclusion::kException) {
        const auto& node = flow.nodes[id.value];
        if (node.successor_count > node.successors.size() ||
            std::ranges::none_of(std::span(node.successors).first(node.successor_count),
                [&](const auto& arc) {
                  return arc.kind == ExceptionArcKind::kNormal && arc.target.value < count &&
                      flow.nodes[arc.target.value].phase == ExceptionPhase::kCommit &&
                      flow.nodes[arc.target.value].instruction == node.instruction;
                })) throw Error::kInput;
      }
      excluded[id.value] = kind;
    }
  };
  mark(blocked_commits, ExceptionPhase::kCommit, Exclusion::kCommit);
  mark(nonthrowing, ExceptionPhase::kBefore, Exclusion::kException);
  const auto excluded_at = [&](ExceptionNodeId id) {
    return excluded.empty() ? Exclusion::kNone : excluded[id.value];
  };
  const auto skip_port = [&](ExceptionNodeId source, const ExceptionArc& arc) {
    if (arc.target.value >= count) throw Error::kInput;
    if (arc.kind == ExceptionArcKind::kException && excluded_at(source) == Exclusion::kException)
      return true;
    if (excluded_at(arc.target) != Exclusion::kCommit) return false;
    const auto& node = flow.nodes[source.value];
    if (node.phase != ExceptionPhase::kBefore || !node.exception ||
        excluded_at(source) == Exclusion::kException ||
        arc.kind != ExceptionArcKind::kNormal ||
        flow.nodes[arc.target.value].instruction != node.instruction) throw Error::kInput;
    return true;
  };
  std::pmr::vector<ExceptionNodeId> reachable(&memory), ready(&memory), incoming(&memory);
  std::pmr::vector<std::size_t> first(count + 1, 0, &memory);
  Routes result(memory);
  result.cuts.resize(anchors.size());
  bool bounded = false, has_exit = false;
  for (std::uint32_t i = 0; i < anchors.size(); ++i) {
    step();
    const auto id = original ? anchors[i].original : anchors[i].lowered;
    if (id.value >= count || cuts[id.value] || excluded_at(id) == Exclusion::kCommit) throw Error::kInput;
    cuts[id.value] = i;
    result.cuts[i].node = id;
    result.cuts[i].position = anchors[i].position;
    if (anchors[i].position == Position::kEntry) {
      bounded = true;
      reachable.push_back(id);
      live[id.value] = 1;
    }
    has_exit |= anchors[i].position == Position::kExit;
  }
  for (const auto id : exits) {
    step();
    if (id.value >= count || cuts[id.value] || excluded_at(id) == Exclusion::kCommit) throw Error::kInput;
    cuts[id.value] = static_cast<std::uint32_t>(result.cuts.size());
    result.cuts.push_back(Cut{.node = id, .position = Position::kExit});
  }
  has_exit |= !exits.empty();
  if (!bounded) {
    if (has_exit) throw Error::kInput;
    reachable.push_back({0});
    live[0] = 1;
  }
  const auto add_cut = [&](ExceptionNodeId id) {
    cuts[id.value] = static_cast<std::uint32_t>(result.cuts.size());
    result.cuts.push_back(Cut{.node = id});
  };
  for (std::size_t p = 0; p < reachable.size(); ++p) {
    step();
    const auto id = reachable[p].value;
    const auto& node = flow.nodes[id];
    if (node.instruction.value >= flow.instructions.size() ||
        node.successor_count > node.successors.size()) throw Error::kInput;
    const auto& instruction = flow.instructions[node.instruction.value];
    const auto transition = detail::EnvironmentTransition(instruction, node.phase);
    if (!transition) throw Error::kInput;
    const bool movable = CanMove(node, instruction, *transition);
    if (discover && !cuts[id] && (!movable || (node.phase == ExceptionPhase::kBefore &&
        std::holds_alternative<ReturnOperation>(instruction.operation)))) add_cut({id});
    if (cuts[id]) {
      auto& cut = result.cuts[*cuts[id]];
      routes[id] = Route{cuts[id], 0};
      ready.push_back({id});
      if (cut.position == Position::kExit) continue;
      cut.phase = node.phase;
      cut.transition = *transition;
      if (*transition == FrameTransition::kPush)
        cut.slots = std::get<PushEnvironment>(instruction.operation).slots;
      cut.caller = node.exception && !node.exception->target && excluded_at({id}) != Exclusion::kException;
    } else {
      if (!movable) throw Error::kCorrespondence;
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
      const auto& arc = node.successors[e];
      if (skip_port({id}, arc)) {
        // A throwing Before is an event, even if its success is impossible.
        if (!cuts[id]) throw Error::kCorrespondence;
        continue;
      }
      const auto dest = arc.target;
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
      if (routes[from] && routes[from] != routes[v]) {
        if (!discover) throw Error::kCorrespondence;
        diverges[from] = 1;
      }
      routes[from] = routes[v];
      if (!--left[from]) {
        routes[from]->pops += pops[from];
        if (discover && diverges[from]) {
          const auto& branch = flow.nodes[from];
          if (branch.phase != ExceptionPhase::kCommit ||
              !std::holds_alternative<BranchOperation>(flow.instructions[branch.instruction.value].operation))
            throw Error::kCorrespondence;
          add_cut({from});
          auto& cut = result.cuts.back();
          cut.phase = branch.phase;
          routes[from] = Route{cuts[from], 0};
        }
        ready.push_back({from});
      }
    }
  }
  if (ready.size() != reachable.size()) throw Error::kCorrespondence;
  for (auto& cut : result.cuts) {
    step();
    const auto id = cut.node;
    if (!live[id.value]) throw Error::kCorrespondence;
    if (cut.position == Position::kExit) continue;
    const auto& node = flow.nodes[id.value];
    for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      step();
      const auto& arc = node.successors[e];
      if (skip_port(id, arc)) continue;
      cut.ports[cut.successors++] = {arc.kind, *routes[arc.target.value]};
    }
  }
  if (!bounded) result.entry = *routes[0];
  return result;
}

template<class Match>
bool MatchCut(const Cut& a, const Cut& b, bool inverted, Match match) {
  if (a.position != b.position || a.phase != b.phase || a.transition != b.transition ||
      a.slots != b.slots || a.caller != b.caller || a.successors != b.successors) return false;
  if (inverted) {
    const auto branch = [](ExceptionArcKind kind) {
      return kind == ExceptionArcKind::kTaken || kind == ExceptionArcKind::kFallthrough;
    };
    if (a.successors != 2 || a.ports[0].kind == a.ports[1].kind ||
        !branch(a.ports[0].kind) || !branch(a.ports[1].kind)) return false;
  }
  for (std::uint8_t e = 0; e < a.successors; ++e) {
    if (a.ports[e].kind != b.ports[e].kind ||
        !match(a.ports[e].route, b.ports[inverted ? 1 - e : e].route)) return false;
  }
  return true;
}

void VerifyEntryReachability(const Routes& routes, std::size_t entry_count,
    const EnvironmentFrameEntryReachability& query, detail::IdfScratch& memory, std::uint64_t& work) {
  if (query.starts.empty()) return;
  if (!query.destination_count || query.destination_count > entry_count) throw Error::kInput;
  const auto step = [&](std::uint64_t count = 1) {
    if (count > work) throw Error::kWorkLimit;
    work -= count;
  };
  // The paired graphs have already matched. Reverse reachability over their
  // shared event topology checks all starts without another raw phase walk.
  constexpr auto kNoPredecessor = std::numeric_limits<std::size_t>::max();
  struct Predecessor { std::uint32_t source; std::size_t next; };
  step(routes.cuts.size());
  std::pmr::vector<std::size_t> head(routes.cuts.size(), kNoPredecessor, &memory);
  std::pmr::vector<Predecessor> predecessors(&memory);
  for (std::uint32_t from = 0; from < routes.cuts.size(); ++from) {
    step();
    const auto& cut = routes.cuts[from];
    for (std::uint8_t e = 0; e < cut.successors; ++e) {
      step();
      const auto target = cut.ports[e].route.anchor;
      if (!target) continue;
      predecessors.push_back({from, head[*target]});
      head[*target] = predecessors.size() - 1;
    }
  }
  step(routes.cuts.size());
  std::pmr::vector<std::uint8_t> seen(routes.cuts.size(), 0, &memory);
  std::pmr::vector<std::uint32_t> pending(&memory);
  const auto add = [&](std::uint32_t id) {
    if (seen[id]) return;
    seen[id] = true;
    pending.push_back(id);
  };
  for (std::uint32_t i = 0; i < query.destination_count; ++i) {
    step(); add(i);
  }
  for (std::size_t i = 0; i < pending.size(); ++i) {
    step();
    for (auto p = head[pending[i]]; p != kNoPredecessor; p = predecessors[p].next) {
      step(); add(predecessors[p].source);
    }
  }
  for (const auto start : query.starts) {
    step();
    if (start >= entry_count) throw Error::kInput;
    if (!seen[start]) throw Error::kCorrespondence;
  }
}
}  // namespace

std::variant<std::uint64_t, EnvironmentFrameError> VerifyEnvironmentFrameRoutes(
    const ExceptionFlow& original, const ExceptionFlow& lowered,
    std::span<const EnvironmentFrameRouteAnchor> anchors, SemanticBudget budget,
    const EnvironmentFrameRouteConditions& conditions) {
  try {
    detail::IdfScratch memory(budget.bytes);
    auto work = budget.work;
    const auto left = IndexRoutes(original, anchors, true, memory, work, false, {}, conditions);
    const auto right = IndexRoutes(lowered, anchors, false, memory, work, false, {}, conditions);
    if (left.entry != right.entry) return Error::kCorrespondence;
    for (std::size_t i = 0; i < anchors.size(); ++i) {
      if (work == 0) return Error::kWorkLimit;
      --work;
      if (!MatchCut(left.cuts[i], right.cuts[i], anchors[i].inverted_branch, std::equal_to<Route>{}))
        return Error::kCorrespondence;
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

static std::variant<EnvironmentFrameRouteProof, EnvironmentFrameError> ProveRoutes(
    const ExceptionFlow& original, const ExceptionFlow& lowered,
    std::span<const EnvironmentFrameRouteAnchor> boundaries, const EnvironmentFrameEventMatch& match,
    const EnvironmentFrameExitMatch* match_exit, std::span<const ExceptionNodeId> original_exits,
    std::span<const ExceptionNodeId> lowered_exits, const EnvironmentFrameEntryReachability& reachability,
    SemanticBudget budget, const EnvironmentFrameRouteConditions& conditions) {
  try {
    if (!match) return Error::kInput;
    auto work = budget.work;
    detail::IdfScratch memory(budget.bytes);
    for (const auto& boundary : boundaries) {
      if (!work) return Error::kWorkLimit;
      --work;
      if (boundary.position == Position::kEvent || boundary.inverted_branch ||
          (match_exit && boundary.position != Position::kEntry)) return Error::kInput;
    }
    const auto left = IndexRoutes(original, boundaries, true, memory, work, true, original_exits, conditions);
    const auto right = IndexRoutes(lowered, boundaries, false, memory, work, true, lowered_exits, conditions);
    if (left.cuts.size() != right.cuts.size()) return Error::kCorrespondence;
    const auto count = left.cuts.size();
    std::pmr::vector<std::optional<std::uint32_t>> matched(count, {}, &memory);
    std::pmr::vector<std::uint8_t> used(count, 0, &memory);
    std::pmr::vector<std::uint32_t> pending(&memory);
    pending.reserve(count);
    const auto align = [&](Route a, Route b) {
      if (a.pops != b.pops || a.anchor.has_value() != b.anchor.has_value()) return false;
      if (!a.anchor) return true;
      const auto l = *a.anchor, r = *b.anchor;
      if ((l < boundaries.size() || r < boundaries.size()) && l != r) return false;
      if (matched[l]) return *matched[l] == r;
      if (used[r]) return false;
      matched[l] = r;
      used[r] = 1;
      pending.push_back(l);
      return true;
    };
    bool bounded = false;
    for (std::uint32_t i = 0; i < boundaries.size(); ++i) {
      if (boundaries[i].position != Position::kEntry) continue;
      bounded = true;
      if (!align({i, 0}, {i, 0})) return Error::kCorrespondence;
    }
    if (!bounded && !align(left.entry, right.entry)) return Error::kCorrespondence;
    if (count > memory.Available() / sizeof(EnvironmentFrameRouteAnchor)) return Error::kResourceLimit;
    EnvironmentFrameRouteProof proof;
    proof.anchors.reserve(count);
    if (proof.anchors.capacity() > memory.Available() / sizeof(EnvironmentFrameRouteAnchor))
      return Error::kResourceLimit;
    for (std::size_t i = 0; i < pending.size(); ++i) {
      if (!work) return Error::kWorkLimit;
      --work;
      const auto id = pending[i];
      const auto& a = left.cuts[id];
      const auto& b = right.cuts[*matched[id]];
      bool inverted = false;
      if (a.position == Position::kExit) {
        if (b.position != Position::kExit || (match_exit && !(*match_exit)(a.node, b.node)))
          return Error::kCorrespondence;
      } else {
        const auto order = match(a.node, b.node);
        if (!order) return Error::kCorrespondence;
        inverted = *order == EnvironmentFrameBranchOrder::kInverted;
      }
      if (!MatchCut(a, b, inverted, align)) return Error::kCorrespondence;
      proof.anchors.push_back({a.node, b.node, inverted, a.position});
    }
    if (pending.size() != count) return Error::kCorrespondence;
    if (!reachability.starts.empty()) {
      memory.Retain(proof.anchors.capacity() * sizeof(EnvironmentFrameRouteAnchor));
      VerifyEntryReachability(left, boundaries.size(), reachability, memory, work);
    }
    proof.work = budget.work - work;
    return proof;
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}

std::variant<EnvironmentFrameRouteProof, EnvironmentFrameError> ProveEnvironmentFrameRoutes(
    const ExceptionFlow& original, const ExceptionFlow& lowered,
    std::span<const EnvironmentFrameRouteAnchor> boundaries, const EnvironmentFrameEventMatch& match,
    SemanticBudget budget, const EnvironmentFrameRouteConditions& conditions) {
  return ProveRoutes(original, lowered, boundaries, match, nullptr, {}, {}, {}, budget, conditions);
}

std::variant<EnvironmentFrameRouteProof, EnvironmentFrameError> ProveEnvironmentFrameRoutes(
    const ExceptionFlow& original, const ExceptionFlow& lowered, const EnvironmentFrameRouteCuts& bounds,
    const EnvironmentFrameEventMatch& match, const EnvironmentFrameExitMatch& match_exit,
    SemanticBudget budget, const EnvironmentFrameRouteConditions& conditions) {
  if (!match_exit) return Error::kInput;
  return ProveRoutes(original, lowered, bounds.entries, match, &match_exit,
      bounds.original_exits, bounds.lowered_exits, bounds.reachability, budget, conditions);
}
}  // namespace abcd::analysis
