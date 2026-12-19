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
  // Compare the ordered edge stream directly. Until a mismatch we need
  // neither a second physical index nor a copy of the old adjacency.
  std::size_t matched_ = 0;
  bool comparing_ = false;
  bool unchanged_ = false;
  void Append(std::uint32_t from, std::uint32_t to) {
    auto& inputs = trial_.rows[to].inputs;
    auto& users = trial_.rows[from].users;
    const FlowLink id{trial_.arcs.size()};
    trial_.arcs.push_back({from, to, inputs, users});
    inputs = users = id;
  }
  void Materialize() {
    comparing_ = false;
    trial_.arcs.reserve(matched_);
    for (std::size_t i = 0; i < matched_; ++i) {
      const auto& arc = settled_.arcs[i];
      Append(arc.from, arc.to);
    }
  }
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
    matched_ = 0;
    comparing_ = count == settled_.rows.size();
  }
  void Seed(std::uint32_t to, Domain value) {
    auto& row = trial_.rows[to];
    row.seed = row.seed.Join(value);
  }
  void Connect(std::uint32_t from, std::uint32_t to) {
    if (comparing_) {
      if (matched_ < settled_.arcs.size()) {
        const auto& arc = settled_.arcs[matched_];
        if (arc.from == from && arc.to == to) {
          ++matched_;
          return;
        }
      }
      Materialize();
    }
    Append(from, to);
  }
  // Deleting an edge changes the destination equation even if the source
  // vanished. Traversing NEW users from all changed destinations therefore
  // also covers split cycles. Invalidate before admitting any old value.
  void Solve() {
    unchanged_ = false;
    const bool same_edges = comparing_ && matched_ == settled_.arcs.size();
    if (comparing_ && !same_edges) Materialize();  // Deleted trailing edges.
    auto& program = same_edges ? settled_ : trial_;
    auto& rows = program.rows;
    if (same_edges) {
      // Changed definitions can alter the seeds without altering a single
      // dependency. Keep both directions of the physical index in place.
      std::size_t first = 0;
      while (first < rows.size() && rows[first].seed == trial_.rows[first].seed) ++first;
      if (first == rows.size()) {
        unchanged_ = true;
        return;
      }
      pending_.reserve(rows.size());
      for (std::size_t i = 0; i < rows.size(); ++i) {
        auto& row = rows[i];
        row.dirty = i >= first && row.seed != trial_.rows[i].seed;
        if (row.dirty) {
          row.seed = trial_.rows[i].seed;
          pending_.push_back(static_cast<std::uint32_t>(i));
        }
      }
    } else {
      for (std::size_t i = 0; i < rows.size(); ++i) {
        if (SameInputs(i)) continue;
        rows[i].dirty = true;
        pending_.push_back(static_cast<std::uint32_t>(i));
      }
    }
    for (std::size_t n = 0; n < pending_.size(); ++n) {
      for (auto a = rows[pending_[n]].users; a; a = program.arcs[*a].user) {
        const auto target = program.arcs[*a].to;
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
      for (auto a = row.inputs; a; a = program.arcs[*a].input) {
        const auto input = program.arcs[*a].from;
        if (!rows[input].dirty) value = value.Join(solution_[input]);
      }
      row.queued = true;
    }
    while (!pending_.empty()) {
      const auto id = pending_.back();
      pending_.pop_back();
      auto& row = rows[id];
      row.queued = false;
      for (auto a = row.users; a; a = program.arcs[*a].user) {
        const auto target = program.arcs[*a].to;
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
    if (!same_edges) std::swap(settled_, trial_);
  }
  Domain Value(std::size_t id) const { return solution_[id]; }
  bool Recomputed(std::size_t id) const { return !unchanged_ && settled_.rows[id].dirty; }
};
}  // namespace abcd::source
#endif
