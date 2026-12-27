// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/graph/value_flow.h"
#include "abcd/native/operation.h"

namespace abcd::native {
// One transient byte per physical point. Consume the local lowering marks
// in place. An unseen predecessor contributes nothing, a lost relation
// overrides every matching predecessor, including a late loop backedge.
enum class OpenStep : std::uint8_t { kMissing, kMatched, kReached, kLost };

template<class CheckControl>
artifact::OpenPathEvidence VerifyOpenPaths(std::span<const Point> graph, std::span<OpenStep> steps,
                                          CheckControl check_control) {
  if (graph.empty() || graph.size() != steps.size()) return {};
  artifact::OpenPathEvidence result;
  bool valid = true;
  using enum OpenStep;
  auto merge = [&](std::size_t id, bool lost) {
    if (!valid) return false;
    if (id >= graph.size() || !graph[id].operation || graph[id].Word(id) != id) {
      valid = false;
      return false;
    }
    auto& state = steps[id];
    if (state == kLost || (state == kReached && !lost)) return false;
    const auto& op = *graph[id].operation;
    // Account once per physical site. A late predecessor can withdraw
    // every observation at the site, including both halves of a pair.
    auto account = [&](bool add) {
      auto update = [&](std::size_t& field, unsigned count = 1) {
        if (add) field += count;
        else field -= count;
      };
      update(result.matched);
      if (op.op == Op::kCall || op.op == Op::kTailCall) {
        update(result.requests);
        if (op.op == Op::kTailCall) update(result.tails);
      } else if (op.PlainReturn()) update(result.returns);
      else if (op.AccessesMemory()) update(result.memory_steps, op.TransferSequence().count);
    };
    if (state == kReached) {
      account(false);
    } else {
      ++result.reachable;
      if (Branch(op.op) || op.PlainReturn() || op.op == Op::kNop) {
        // The layout may absorb these instructions. Validate their physical
        // semantics even when no standalone statement has been emitted.
        if (!check_control(id, graph[id])) {
          if (Branch(op.op)) {
            // The dependency projection itself is no longer established.
            valid = false;
            return false;
          }
          lost = true;
        }
      } else if (state != kMatched) lost = true;
      if (!lost) account(true);
    }
    state = lost ? kLost : kReached;
    return true;
  };
  std::pmr::vector<std::size_t> pending;
  graph::PropagateValues(pending, merge, [](auto, auto offer) { offer(0, false); },
      [&](std::size_t id, auto offer) {
        const auto& point = graph[id];
        ir::VisitNormalEdges(LocalPath(point.operation->op), [&](unsigned, ir::FlowEdgeKind edge) {
          offer(edge == ir::FlowEdgeKind::kTaken ? point.target : id + 1, steps[id] == kLost);
        });
      });
  return valid ? result : artifact::OpenPathEvidence{};
}
}  // namespace abcd::native
