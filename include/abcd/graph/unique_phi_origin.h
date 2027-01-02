// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <memory_resource>
#include <span>
#include <vector>

#include "abcd/graph/strong_components.h"
#include "abcd/ir/phi_origin.h"
#include "abcd/ir/phi_row.h"

namespace abcd::graph {
// Borrows one sealed projection with validated row and occurrence IDs.
// Resolve only demanded rows, caching both successful and failed proofs.
// The projection supplies dense join IDs, row slices and an origin for
// each input occurrence. It need not materialize a separate operand table.
template<class Projection>
class PhiOriginSearch {
  using Id = std::uint32_t;
  using Step = ComponentStep<Id>;
  static constexpr Id absent = UINT32_MAX;
  struct Node {
    Id number = absent, low = absent, result = absent;
  };
  struct Frame {
    Id id;
    ir::PhiRow remaining;
    Id definition = absent;
    bool conflict = false;

    void Include(Id other) {
      if (other == absent || (definition != absent && definition != other)) {
        // Conflict is absorbing. Omitted dependencies remain independently
        // queryable, including a path back to this now-conflicting row.
        conflict = true;
        remaining.count = 0;
      } else {
        definition = other;
      }
    }
  };
  Projection projection_;
  std::pmr::vector<Node> nodes_;
  std::pmr::vector<Frame> search_;
  std::pmr::vector<Id> active_;
  Id next_ = 0;

  // A projection may translate a resolved origin into another canonical
  // origin. The translation must be stable and strict on unknown inputs.
  // Only identity rows can share one result inside a cycle.
  void Translate(Frame& frame, bool cyclic) {
    if constexpr (requires { projection_.Transforms(frame.id); }) {
      if (frame.conflict || !projection_.Transforms(frame.id)) return;
      if (cyclic || frame.definition == absent) {
        frame.conflict = true;
        return;
      }
      frame.definition = projection_.Transform(frame.id, frame.definition);
      frame.conflict = frame.definition == absent;
    }
  }

  void Enter(Id id) {
    nodes_[id].number = nodes_[id].low = next_++;
    active_.push_back(id);
    search_.push_back({id, projection_.Row(id)});
  }

  Step Advance() {
    auto& frame = search_.back();
    while (frame.remaining.count) {
      const auto input = projection_.Input(frame.remaining.first++);
      --frame.remaining.count;
      if (input.join == absent) {
        frame.Include(input.definition);
        continue;
      }
      const auto& target = nodes_[input.join];
      if (target.number == absent) {
        Enter(input.join);
        return {Step::kChild, input.join};
      }
      if (target.low != absent) {
        if (input.join == frame.id) Translate(frame, true);
        return {Step::kActive, target.number};
      }
      frame.Include(target.result);
    }
    return {Step::kEnd};
  }

  bool Finish(Id id, bool closes, Id& parent) {
    auto frame = search_.back();
    search_.pop_back();
    Translate(frame, !closes || active_.back() != id);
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
  explicit PhiOriginSearch(Projection projection,
                           std::pmr::memory_resource* memory = std::pmr::get_default_resource())
      : projection_(projection), nodes_(memory), search_(memory), active_(memory) {}

  Id operator()(ir::PhiOrigin origin) {
    if (origin.join == absent) return origin.definition;
    if (nodes_.empty()) {
      // A terminal row has no graph dependencies. Avoid allocating the
      // dense traversal workspace until a query actually needs it.
      const auto row = projection_.Row(origin.join);
      if (!row.count) return absent;
      if (row.count == 1) {
        const auto input = projection_.Input(row.first);
        if (input.join == absent) {
          Frame leaf{origin.join, {}, input.definition};
          Translate(leaf, false);
          return leaf.conflict ? absent : leaf.definition;
        }
      }
      nodes_.resize(projection_.size());
    }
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

struct PhiOriginTable {
  std::span<const ir::PhiRow> rows;
  std::span<const ir::PhiOrigin> inputs;
  auto size() const { return rows.size(); }
  auto Row(std::uint32_t id) const { return rows[id]; }
  auto Input(std::uint32_t id) const { return inputs[id]; }
};

class UniquePhiOrigin : public PhiOriginSearch<PhiOriginTable> {
 public:
  UniquePhiOrigin(std::span<const ir::PhiRow> rows, std::span<const ir::PhiOrigin> inputs)
      : PhiOriginSearch(PhiOriginTable{rows, inputs}) {}
};
}  // namespace abcd::graph
