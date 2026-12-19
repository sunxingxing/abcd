// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_GROUNDED_JOINS_H_
#define ABCD_SOURCE_GROUNDED_JOINS_H_

#include "recovery_flow.h"

namespace abcd::source {
// Least solution of X[i] = seed[i] | union(X[p] for p in inputs[i]).
// Slots need not have stable physical numbering. A slot is reusable only
// if its equation AND the transitive inputs of that equation are unchanged.
// No path, guard or raw proof is part of the transported value.
template<class Domain>
class GroundedJoins {
  struct Row {
    Domain seed{};
    FlowLink inputs, users;
    bool dirty = false, queued = false;
  };
  struct Arc {
    std::uint32_t from, to;
    FlowLink input, user;
  };
  struct Program {
    std::vector<Row> rows;
    std::vector<Arc> arcs;
  };
  Program settled_, trial_;
  // One storage location per solved equation, independent of the two
  // adjacency buffers. Unchanged regions are never copied or cleared.
  std::vector<Domain> solution_;
  std::vector<std::uint32_t> pending_;
  bool SameInputs(std::size_t i) const {
    if (i >= settled_.rows.size()) return false;
    const auto& before = settled_.rows[i];
    const auto& now = trial_.rows[i];
    if (before.seed != now.seed) return false;
    auto a = before.inputs, b = now.inputs;
    while (a && b) {
      const auto& x = settled_.arcs[*a];
      const auto& y = trial_.arcs[*b];
      if (x.from != y.from) return false;
      a = x.input;
      b = y.input;
    }
    return !a && !b;
  }

 public:
  void Begin(std::size_t count) {
    trial_.rows.clear();
    trial_.rows.resize(count);
    trial_.arcs.clear();
    pending_.clear();
  }
  void Seed(std::uint32_t to, Domain value) {
    auto& row = trial_.rows[to];
    row.seed = row.seed.Join(value);
  }
  void Connect(std::uint32_t from, std::uint32_t to) {
    auto& inputs = trial_.rows[to].inputs;
    auto& users = trial_.rows[from].users;
    const FlowLink id{trial_.arcs.size()};
    trial_.arcs.push_back({from, to, inputs, users});
    inputs = users = id;
  }
  // Deleting an edge changes the destination equation even if the source
  // vanished. Traversing NEW users from all changed destinations therefore
  // also covers split cycles. Invalidate before admitting any old value.
  void Solve() {
    auto& rows = trial_.rows;
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (SameInputs(i)) continue;
      rows[i].dirty = true;
      pending_.push_back(static_cast<std::uint32_t>(i));
    }
    for (std::size_t n = 0; n < pending_.size(); ++n) {
      for (auto a = rows[pending_[n]].users; a; a = trial_.arcs[*a].user) {
        const auto target = trial_.arcs[*a].to;
        if (rows[target].dirty) continue;
        rows[target].dirty = true;
        pending_.push_back(target);
      }
    }
    // No edge can enter a clean component from a dirty source. Reserve
    // before touching the solution. Only closure members can be queued,
    // at most once concurrently, so the solve below cannot reallocate.
    solution_.resize(rows.size());
    for (auto id : pending_) {
      auto& row = rows[id];
      auto& value = solution_[id];
      value = row.seed;
      for (auto a = row.inputs; a; a = trial_.arcs[*a].input) {
        const auto input = trial_.arcs[*a].from;
        if (!rows[input].dirty) value = value.Join(solution_[input]);
      }
      row.queued = true;
    }
    while (!pending_.empty()) {
      const auto id = pending_.back();
      pending_.pop_back();
      auto& row = rows[id];
      row.queued = false;
      for (auto a = row.users; a; a = trial_.arcs[*a].user) {
        const auto target = trial_.arcs[*a].to;
        auto& user = rows[target];
        auto& value = solution_[target];
        const auto next = value.Join(solution_[id]);
        if (next == value) continue;
        value = next;
        if (!user.queued) {
          user.queued = true;
          pending_.push_back(target);
        }
      }
    }
    std::swap(settled_, trial_);
  }
  Domain Value(std::size_t id) const { return solution_[id]; }
  bool Recomputed(std::size_t id) const { return settled_.rows[id].dirty; }
};
}  // namespace abcd::source
#endif
