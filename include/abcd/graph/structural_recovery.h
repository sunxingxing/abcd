// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "abcd/graph/dominance.h"
#include "abcd/graph/natural_loops.h"
#include "abcd/graph/predicate_graph.h"

namespace abcd::graph {
// The physical edges are never rewritten. A child equal to the exclusive
// stop is an empty arm. The owner still accounts for its original arc.
template <class Id>
struct StructuralRecovery {
  struct Region {
    Id stop;
    bool retain_stop = false;
    bool Follows(Id target) const { return target != stop || retain_stop; }
  };

  // Exactly one independently certified early completion allows its
  // sibling to become the continuation. Otherwise retain the real meet.
  template <class Common>
  static Id Follow(Id left, Id right, bool early_left, bool early_right,
                   Common common) {
    if (early_left != early_right) return early_left ? right : left;
    return common(left, right);
  }

  struct Branch {
    Id first, second, join;
    template <class Place>
    void PlaceArms(Place place) const {
      if (first != join) place(0u, first);
      if (second != join) place(1u, second);
    }
  };
};

enum class Structure : std::uint8_t {
  kSequence,
  kIfTaken,
  kIfFallthrough,
  kElse,
  kLoop,
  kLoopEnd,
  kBreak,
  kContinue,
  kLeave,  // Exit a specified enclosing loop, never the nearest one.
  kEnd
};

struct StructuredBlock {
  Structure kind;
  std::uint32_t block;
};

struct SingleTests {
  struct Leaf {
    Junction after = Junction::kLeaf;
    std::ptrdiff_t grouping = 0;
    bool negated = false;
  };
  Leaf operator()(std::size_t) const { return {}; }
};

namespace detail {
// A single allocation per projection. Replay never reads the planner's
// ownership bit and cannot inherit a proof from a partial candidate.
struct StructureSite {
  std::uint8_t incoming : 1 = 0;
  std::uint8_t shared : 1 = 0;
  std::uint8_t owned : 1 = 0;
  std::uint8_t replayed : 1 = 0;
};
static_assert(sizeof(StructureSite) == 1);

// Equal destinations still have distinct edge ordinals. Only a single
// successor may be either a jump or an ordinary fallthrough.
template <class Block>
bool NormalRow(ir::ControlFlow<Block> flow, std::uint32_t id) {
  if (!flow.Valid(id)) return false;
  using Kind = ir::FlowEdgeKind;
  switch (flow.Count(id)) {
    case 0: return true;
    case 1: {
      const auto kind = flow.Edge({{id}, 0}).kind;
      return kind == Kind::kTaken || kind == Kind::kFallthrough;
    }
    case 2:
      return flow.Edge({{id}, 0}).kind == Kind::kTaken &&
             flow.Edge({{id}, 1}).kind == Kind::kFallthrough;
    default: return false;
  }
}

// Decode the candidate in reverse. Reconstruct both physical successors
// from lexical nesting alone, independently of the chosen postdominators.
// No instruction effects may be duplicated or silently lost.
template <class Block, class Term>
bool ReplayStructure(ir::ControlFlow<Block> flow,
                     std::span<const StructuredBlock> plan, Term& term,
                     std::span<StructureSite> states) {
  std::vector<PredicateFrame> stack;
  struct Scope {
    std::uint32_t owner;
    std::uint32_t continuation;
    std::optional<std::uint32_t> alternative;
  };
  std::vector<Scope> scopes;
  struct LoopScope {
    std::uint32_t header, follow;
    std::size_t depth;
  };
  std::vector<LoopScope> loops;
  std::vector<std::uint32_t> active;
  std::size_t covered = 0;
  auto next = static_cast<std::uint32_t>(flow.Size());
  for (auto it = plan.rbegin(); it != plan.rend(); ++it) {
    if (it->kind == Structure::kLoopEnd) {
      if (it->block >= flow.Size()) return false;
      if (active.empty()) active.resize(flow.Size(), UINT32_MAX);
      if (active[it->block] != UINT32_MAX) return false;
      active[it->block] = next;
      loops.push_back({it->block, next, scopes.size()});
      next = it->block;
      continue;
    }
    if (it->kind == Structure::kLeave) {
      if (loops.size() < 2 || loops.back().header == it->block ||
          it->block >= flow.Size() || active[it->block] >= flow.Size())
        return false;
      next = active[it->block];
      continue;
    }
    if (it->kind == Structure::kLoop || it->kind == Structure::kBreak ||
        it->kind == Structure::kContinue) {
      if (loops.empty() || loops.back().header != it->block) return false;
      const auto loop = loops.back();
      if (it->kind == Structure::kLoop) {
        if (loop.depth != scopes.size() || next != loop.header ||
            !states[loop.header].replayed)
          return false;
        active[it->block] = UINT32_MAX;
        loops.pop_back();
      } else {
        next = it->kind == Structure::kBreak ? loop.follow : loop.header;
        if (next >= flow.Size()) return false;
      }
      continue;
    }
    if (it->kind == Structure::kEnd) {
      scopes.push_back({it->block, next, {}});
      continue;
    }
    if (!loops.empty() && scopes.size() == loops.back().depth &&
        (it->kind == Structure::kElse || it->kind == Structure::kIfTaken ||
         it->kind == Structure::kIfFallthrough))
      return false;
    if (it->kind == Structure::kElse) {
      if (scopes.empty() || scopes.back().owner != it->block ||
          scopes.back().alternative)
        return false;
      scopes.back().alternative = next;
      next = scopes.back().continuation;
      continue;
    }
    const auto id = it->block;
    if (id >= flow.Size() || states[id].replayed || !NormalRow(flow, id)) return false;
    states[id].replayed = 1;
    ++covered;
    if (it->kind == Structure::kSequence) {
      if (term(id).after != Junction::kLeaf) return false;
      for (std::uint32_t e = 0; e < flow.Count(id); ++e) {
        const auto& edge = flow.Edge({{id}, e});
        if (next >= flow.Size() || edge.target.value != next)
          return false;
      }
    } else {
      if (scopes.empty() || scopes.back().owner != id || flow.Count(id) != 2 ||
          (it->kind != Structure::kIfTaken &&
           it->kind != Structure::kIfFallthrough))
        return false;
      auto tail = id;
      while (term(tail).after != Junction::kLeaf) {
        ++tail;
        if (tail >= flow.Size() || states[tail].replayed ||
            flow.Count(tail) != 2 || !NormalRow(flow, tail))
          return false;
        states[tail].replayed = 1;
        ++covered;
      }
      if (tail != id && !VerifyOrderedPredicate(
                            id, tail, term,
                            [&](std::uint32_t at) {
                              return PredicateGraph<std::size_t>::Outcomes{
                                  flow.Target(at, 0).value,
                                  flow.Target(at, 1).value};
                            },
                            stack))
        return false;
      const auto scope = scopes.back();
      scopes.pop_back();
      const auto other = scope.alternative.value_or(scope.continuation);
      const auto first = it->kind == Structure::kIfTaken ? 0u : 1u;
      if (next >= flow.Size() || other >= flow.Size() ||
          flow.Target(tail, first).value != next ||
          flow.Target(tail, 1 - first).value != other)
        return false;
    }
    next = id;
  }
  return next == 0 && covered == flow.Size() && scopes.empty() && loops.empty();
}

}  // namespace detail

template <class Block, class Term = SingleTests>
bool VerifyStructure(ir::ControlFlow<Block> flow,
                     std::span<const StructuredBlock> plan, Term term = {}) {
  if (!flow.Size() || flow.Size() >= UINT32_MAX) return false;
  std::vector<detail::StructureSite> states(flow.Size());
  return detail::ReplayStructure(flow, plan, term, states);
}

// Binary normal projections with entry zero. Cyclic candidates require
// predecessor rows for the same physical edges as the dominance proof.
// The owner certifies pure control transfers and terminal instructions.
// Reject shared interiors rather than duplicating code or inventing state.
// A non-leaf term certifies that the next block contains only a test.
// Its physical edges and exclusive ownership are checked during replay.
template <class Block, class Term = SingleTests>
std::vector<StructuredBlock> RecoverStructured(ir::ControlFlow<Block> flow,
                                               const DominatorTree& dominance,
                                               const DominatorTree& post,
                                               DominatorAdjacency incoming,
                                               Term term = {}) {
  using Recovery = StructuralRecovery<std::uint32_t>;
  if (!flow.Size() || flow.Size() >= UINT32_MAX ||
      dominance.nodes.size() != flow.Size() ||
      post.nodes.size() != flow.Size() + 1)
    return {};
  const auto exit = static_cast<std::uint32_t>(flow.Size());
  std::vector<detail::StructureSite> states(exit);
  for (std::uint32_t id = 0; id < exit; ++id) {
    if (!dominance.nodes[id].begin || !post.nodes[id].begin ||
        !detail::NormalRow(flow, id))
      return {};
    for (std::size_t e = 0; e < flow.Count(id); ++e) {
      const auto& arc = flow.Edge({{id}, static_cast<std::uint32_t>(e)});
      const auto target = arc.target.value;
      if (target >= exit) return {};
      // Count logical predecessors for private terminals. Internal
      // short-circuit arcs are independently checked during replay.
      if (term(id).after != Junction::kLeaf) continue;
      auto& row = states[target];
      row.shared = row.incoming;
      row.incoming = true;
    }
  }
  std::vector<std::uint32_t> follows, loops, destination_owner, shadowed;
  if (dominance.entry_reaches_cycle) {
    follows = LoopContinuations(dominance, post, incoming);
    if (follows.empty()) return {};
    destination_owner.assign(flow.Size() + 1, UINT32_MAX);
  }
  struct Task {
    Structure kind;
    std::uint32_t first, stop;
    bool opening = false;
  };
  std::vector<Task> tasks{{Structure::kSequence, 0, exit}};
  std::vector<StructuredBlock> result;
  result.reserve(exit);
  while (!tasks.empty()) {
    const auto task = tasks.back();
    tasks.pop_back();
    if (task.kind != Structure::kSequence) {
      if (task.kind == Structure::kLoopEnd) {
        destination_owner[follows[task.first]] = shadowed.back();
        shadowed.pop_back();
        loops.pop_back();
      }
      result.push_back({task.kind, task.first});
      continue;
    }
    const Recovery::Region scope{task.stop};
    auto opening = task.opening;
    for (auto id = task.first; id != exit && scope.Follows(id);) {
      if (!opening) {
        if (!loops.empty()) {
          const auto header = loops.back();
          if (id != header && destination_owner[id] != UINT32_MAX &&
              destination_owner[id] != header) {
            result.push_back({Structure::kLeave, destination_owner[id]});
            break;
          }
          if (id == header || id == follows[header]) {
            result.push_back(
                {id == header ? Structure::kContinue : Structure::kBreak,
                 header});
            break;
          }
        }
        if (states[id].owned) return {};
        if (!follows.empty() && follows[id] != UINT32_MAX) {
          const auto follow = follows[id];
          if (follow != exit && scope.Follows(follow))
            tasks.push_back({Structure::kSequence, follow, task.stop});
          tasks.push_back({Structure::kLoopEnd, id, exit});
          tasks.push_back({Structure::kSequence, id, exit, true});
          shadowed.push_back(destination_owner[follow]);
          destination_owner[follow] = id;
          loops.push_back(id);
          result.push_back({Structure::kLoop, id});
          break;
        }
      }
      opening = false;
      if (states[id].owned) return {};
      states[id].owned = true;
      // The last leaf supplies the two exits of the entire predicate.
      // Its postdominator already joins those exits in the physical CFG.
      auto tail = id;
      while (term(tail).after != Junction::kLeaf) {
        if (++tail >= exit || states[tail].owned) return {};
        states[tail].owned = true;
      }
      const auto count = flow.Count(tail);
      if (count < 2 || flow.Target(tail, 0) == flow.Target(tail, 1)) {
        if (tail != id) return {};
        result.push_back({Structure::kSequence, id});
        if (!count) break;
        id = flow.Target(tail, 0).value;
        continue;
      }
      const auto a = flow.Target(tail, 0).value, b = flow.Target(tail, 1).value;
      if (!post.nodes[tail].parent) return {};
      auto join = post.nodes[tail].parent->value;
      if (join > exit) return {};
      if (!loops.empty()) {
        const auto header = loops.back();
        auto abrupt = [&](std::uint32_t arm) {
          return arm == header || destination_owner[arm] != UINT32_MAX;
        };
        // When both arms leave this iteration, prefer falling into the
        // next iteration. Its final continue is implicit in a loop body.
        if (abrupt(a) && abrupt(b))
          join = a == header ? a : b;
        else if (abrupt(a) || abrupt(b))
          join = abrupt(a) ? b : a;
      } else if (join == exit && task.stop == exit) {
        const auto terminal = [&](std::uint32_t arm) {
          return !states[arm].shared && !flow.Count(arm);
        };
        join = Recovery::Follow(a, b, terminal(a), terminal(b),
                                [exit](auto, auto) { return exit; });
      }
      if (join != exit && scope.Follows(join))
        tasks.push_back({Structure::kSequence, join, task.stop});
      tasks.push_back({Structure::kEnd, id, join});
      // Last scheduled arm is emitted first. Prefer fallthrough if present.
      result.push_back(
          {b == join ? Structure::kIfTaken : Structure::kIfFallthrough, id});
      bool first = true;
      Recovery::Branch{a, b, join}.PlaceArms([&](unsigned, auto child) {
        if (!first) tasks.push_back({Structure::kElse, id, join});
        tasks.push_back({Structure::kSequence, child, join});
        first = false;
      });
      break;
    }
  }
  if (!detail::ReplayStructure(flow, result, term, states)) return {};
  return result;
}

template <class Block, class Term = SingleTests>
std::vector<StructuredBlock> RecoverAcyclic(ir::ControlFlow<Block> flow,
                                            const DominatorTree& dominance,
                                            const DominatorTree& post,
                                            Term term = {}) {
  if (dominance.entry_reaches_cycle) return {};
  return RecoverStructured(flow, dominance, post, {}, term);
}
}  // namespace abcd::graph
