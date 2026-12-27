// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "abcd/graph/strong_components.h"
#include "abcd/ir/phi_origin.h"
#include "abcd/ir/phi_row.h"

namespace abcd::graph {
// Borrows one sealed projection with validated row and occurrence IDs.
// Resolve only demanded rows, caching both successful and failed proofs.
class UniquePhiOrigin {
  using Id = std::uint32_t;
  using Step = ComponentStep<Id>;
  static constexpr Id absent = UINT32_MAX;
  struct Node {
    Id number = absent, low = absent, result = absent;
  };
  struct Frame {
    Id id;
    std::span<const ir::PhiOrigin> remaining;
    Id definition = absent;
    bool conflict = false;

    void Include(Id other) {
      if (other == absent || (definition != absent && definition != other)) conflict = true;
      else definition = other;
    }
  };
  std::span<const ir::PhiRow> rows_;
  std::span<const ir::PhiOrigin> inputs_;
  std::vector<Node> nodes_;
  std::vector<Frame> search_;
  std::vector<Id> active_;
  Id next_ = 0;

  void Enter(Id id) {
    nodes_[id].number = nodes_[id].low = next_++;
    active_.push_back(id);
    search_.push_back({id, rows_[id].Inputs(inputs_)});
  }

  Step Advance() {
    auto& frame = search_.back();
    while (!frame.remaining.empty()) {
      const auto input = frame.remaining.front();
      frame.remaining = frame.remaining.subspan(1);
      if (input.join == absent) {
        frame.Include(input.definition);
        continue;
      }
      const auto& target = nodes_[input.join];
      if (target.number == absent) {
        Enter(input.join);
        return {Step::kChild, input.join};
      }
      if (target.low != absent) return {Step::kActive, target.number};
      frame.Include(target.result);
    }
    return {Step::kEnd};
  }

  bool Finish(Id id, bool closes, Id& parent) {
    const auto frame = search_.back();
    search_.pop_back();
    const Id result = frame.conflict ? absent : frame.definition;
    if (closes) {
      // No external definition means a self-supporting cycle, not proof.
      Id member;
      do {
        member = active_.back();
        active_.pop_back();
        nodes_[member].low = absent;
        nodes_[member].result = result;
      } while (member != id);
    }
    if (!search_.empty()) {
      auto& caller = search_.back();
      parent = caller.id;
      // An open child belongs to this same component. An empty partial
      // contribution is neutral only until the component closes.
      if (closes || frame.conflict || result != absent) caller.Include(result);
    }
    return true;
  }

 public:
  UniquePhiOrigin(std::span<const ir::PhiRow> rows, std::span<const ir::PhiOrigin> inputs)
      : rows_(rows), inputs_(inputs) {}

  Id operator()(ir::PhiOrigin origin) {
    if (origin.join == absent) return origin.definition;
    if (nodes_.empty()) nodes_.resize(rows_.size());
    if (nodes_[origin.join].number == absent) {
      Enter(origin.join);
      (void)VisitComponentTree(origin.join, [&](Id) { return Advance(); },
          [&](Id id) { return nodes_[id].number; },
          [&](Id id) -> Id& { return nodes_[id].low; },
          [&](Id id, bool closes, Id& parent) { return Finish(id, closes, parent); });
    }
    return nodes_[origin.join].result;
  }
};
}  // namespace abcd::graph
