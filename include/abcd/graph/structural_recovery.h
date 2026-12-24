// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "abcd/graph/dominance.h"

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
  kEnd
};

struct StructuredBlock {
  Structure kind;
  std::uint32_t block;
};

// Decode the candidate in reverse. Reconstruct both physical successors
// from lexical nesting alone, independently of the chosen postdominators.
// No instruction effects may be duplicated or silently lost.
template <class Block>
bool VerifyStructure(ir::ControlFlow<Block> flow,
                     std::span<const StructuredBlock> plan) {
  if (!flow.Size() || flow.Size() >= UINT32_MAX) return false;
  struct Scope {
    std::uint32_t owner;
    std::uint32_t continuation;
    std::optional<std::uint32_t> alternative;
  };
  std::vector<Scope> scopes;
  std::vector<std::uint8_t> owned(flow.Size());
  std::size_t covered = 0;
  auto next = static_cast<std::uint32_t>(flow.Size());
  for (auto it = plan.rbegin(); it != plan.rend(); ++it) {
    if (it->kind == Structure::kEnd) {
      scopes.push_back({it->block, next, {}});
      continue;
    }
    if (it->kind == Structure::kElse) {
      if (scopes.empty() || scopes.back().owner != it->block ||
          scopes.back().alternative)
        return false;
      scopes.back().alternative = next;
      next = scopes.back().continuation;
      continue;
    }
    const auto id = it->block;
    if (id >= flow.Size() || owned[id] || !flow.Valid(id)) return false;
    owned[id] = 1;
    ++covered;
    if (it->kind == Structure::kSequence) {
      for (std::uint32_t e = 0; e < flow.Count(id); ++e) {
        const auto& edge = flow.Edge({{id}, e});
        if ((edge.kind != ir::FlowEdgeKind::kTaken &&
             edge.kind != ir::FlowEdgeKind::kFallthrough) ||
            next >= flow.Size() || edge.target.value != next)
          return false;
      }
    } else {
      if (scopes.empty() || scopes.back().owner != id || flow.Count(id) != 2 ||
          (it->kind != Structure::kIfTaken &&
           it->kind != Structure::kIfFallthrough) ||
          flow.Edge({{id}, 0}).kind != ir::FlowEdgeKind::kTaken ||
          flow.Edge({{id}, 1}).kind != ir::FlowEdgeKind::kFallthrough)
        return false;
      const auto scope = scopes.back();
      scopes.pop_back();
      const auto other = scope.alternative.value_or(scope.continuation);
      const auto first = it->kind == Structure::kIfTaken ? 0u : 1u;
      if (next >= flow.Size() || other >= flow.Size() ||
          flow.Target(id, first).value != next ||
          flow.Target(id, 1 - first).value != other)
        return false;
    }
    next = id;
  }
  return next == 0 && covered == flow.Size() && scopes.empty();
}

// Strict acyclic candidate for binary normal projections, entry zero.
// The owner certifies pure control transfers and terminal instructions.
// Reject shared interiors rather than duplicating code or inventing state.
template <class Block>
std::vector<StructuredBlock> RecoverAcyclic(ir::ControlFlow<Block> flow,
                                            const DominatorTree& dominance,
                                            const DominatorTree& post) {
  using Recovery = StructuralRecovery<std::uint32_t>;
  if (!flow.Size() || flow.Size() >= UINT32_MAX ||
      dominance.entry_reaches_cycle || dominance.nodes.size() != flow.Size() ||
      post.nodes.size() != flow.Size() + 1)
    return {};
  const auto exit = static_cast<std::uint32_t>(flow.Size());
  struct State {
    bool incoming = false, shared = false, owned = false;
  };
  std::vector<State> states(exit);
  for (std::uint32_t id = 0; id < exit; ++id) {
    if (!dominance.nodes[id].begin || !post.nodes[id].begin ||
        !flow.Valid(id) || flow.Count(id) > 2)
      return {};
    if (flow.Count(id) == 2 &&
        (flow.Edge({{id}, 0}).kind != ir::FlowEdgeKind::kTaken ||
         flow.Edge({{id}, 1}).kind != ir::FlowEdgeKind::kFallthrough))
      return {};
    for (std::size_t e = 0; e < flow.Count(id); ++e) {
      const auto& arc = flow.Edge({{id}, static_cast<std::uint32_t>(e)});
      if (arc.kind != ir::FlowEdgeKind::kTaken &&
          arc.kind != ir::FlowEdgeKind::kFallthrough)
        return {};
      const auto target = arc.target.value;
      if (target >= exit) return {};
      auto& row = states[target];
      row.shared = row.incoming;
      row.incoming = true;
    }
  }
  struct Task {
    Structure kind;
    std::uint32_t first, stop;
  };
  std::vector<Task> tasks{{Structure::kSequence, 0, exit}};
  std::vector<StructuredBlock> result;
  result.reserve(exit);
  while (!tasks.empty()) {
    const auto task = tasks.back();
    tasks.pop_back();
    if (task.kind != Structure::kSequence) {
      result.push_back({task.kind, task.first});
      continue;
    }
    const Recovery::Region scope{task.stop};
    for (auto id = task.first; id != exit && scope.Follows(id);) {
      if (states[id].owned) return {};
      states[id].owned = true;
      const auto count = flow.Count(id);
      if (count < 2 || flow.Target(id, 0) == flow.Target(id, 1)) {
        result.push_back({Structure::kSequence, id});
        if (!count) break;
        id = flow.Target(id, 0).value;
        continue;
      }
      const auto a = flow.Target(id, 0).value, b = flow.Target(id, 1).value;
      if (!post.nodes[id].parent) return {};
      auto join = post.nodes[id].parent->value;
      if (join > exit) return {};
      if (join == exit && task.stop == exit) {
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
  if (!VerifyStructure(flow, result)) return {};
  return result;
}
}  // namespace abcd::graph
