// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/graph/value_flow.h"
#include "abcd/ir/ordered_faults.h"
#include "abcd/native/control_layout.h"

namespace abcd::native {
// The control proof checks the layout against the CFG. This cursor checks
// the lowering against that same layout, including physically reordered
// blocks. Scope events have no instruction identity of their own.
class OpenEmissionOrder {
 public:
  OpenEmissionOrder(std::span<const Point> graph, std::span<const LayoutRange> ranges)
      : graph_(graph), ranges_(ranges), end_(ranges.empty() ? graph.size() : 0) {}

  bool Consume(std::size_t site) {
    if (!valid_ || site >= graph_.size()) return valid_ = false;
    while (Next()) {
      if (next_++ == site) return true;
      if (!CanSkip(next_ - 1)) break;
    }
    return valid_ = false;
  }
  bool Valid() const { return valid_; }
  bool Finish() {
    while (Next())
      if (!CanSkip(next_++)) return valid_ = false;
    return valid_;
  }

 private:
  bool Next() {
    while (valid_ && next_ == end_ && !ranges_.empty()) {
      const auto& range = ranges_.front();
      ranges_ = ranges_.subspan(1);
      if (range.kind != LayoutRange::Kind::kBlock) continue;
      next_ = range.first;
      end_ = range.end;
      if (next_ >= end_ || end_ > graph_.size()) valid_ = false;
    }
    return valid_ && next_ < end_;
  }
  bool CanSkip(std::size_t site) const {
    // Unmatched data operations lose their own dependent paths in the
    // solver. Control words are independently decoded even when folded,
    // so a listed return or branch needs an explicit emission witness.
    const auto& op = graph_[site].operation;
    return !op || (!op->PlainReturn() && !Branch(op->op));
  }
  std::span<const Point> graph_;
  std::span<const LayoutRange> ranges_;
  std::size_t next_ = 0, end_;
  bool valid_ = true;
};

// One transient byte per physical point. Consume the local lowering marks
// in place. An unseen predecessor contributes nothing, a lost relation
// overrides every matching predecessor, including a late loop backedge.
enum class OpenStep : std::uint8_t {
  kMissing, kMatched, kVectorChecked, kReached, kReachedVectorChecked, kLost
};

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
    const bool reached = state == kReached || state == kReachedVectorChecked;
    if (state == kLost || (reached && !lost)) return false;
    const bool checked = state == kVectorChecked || state == kReachedVectorChecked;
    const auto& op = *graph[id].operation;
    // Account once per physical site. A late predecessor can withdraw
    // every observation at the site, including both halves of a pair.
    auto account = [&](bool add) {
      auto update = [&](std::size_t& field, unsigned count = 1) {
        if (add) field += count;
        else field -= count;
      };
      update(result.matched);
      if (checked) update(result.vector_access_sites);
      if (op.op == Op::kCall || op.op == Op::kTailCall) {
        update(result.requests);
        if (op.op == Op::kTailCall) update(result.tails);
      } else if (op.PlainReturn()) update(result.returns);
      else if (op.AccessesMemory()) {
        const auto sequence = op.TransferSequence();
        update(result.memory_steps, sequence.count);
        // Reached memory operations already have a lowering witness for
        // identity, ordering and delayed writes. Check both effect phases
        // before composing their terminal exits with the normal CFG.
        const auto faults = ir::ProjectOrderedFaults(ProjectEffects(op));
        if (!op.PlainDataTransfer() || !faults || faults->requests.count != sequence.count ||
            faults->requests.step_bytes != sequence.step_bytes) {
          update(result.unresolved_local_exits);
        } else {
          update(result.ordered_fault_steps, sequence.count);
          if (faults->store) update(result.store_prefixes, sequence.count - 1);
        }
      } else if (!checked && ProjectEffects(op).abrupt != ir::Completion::kImpossible) {
        update(result.unresolved_local_exits);
      }
    };
    if (reached) {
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
      } else if (state != kMatched && !checked) lost = true;
      if (!lost) account(true);
    }
    state = lost ? kLost : checked ? kReachedVectorChecked : kReached;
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
