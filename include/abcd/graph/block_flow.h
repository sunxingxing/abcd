// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <optional>
#include <utility>

#include "abcd/graph/value_flow.h"

namespace abcd::graph {
// A slot identifies the stable entry fact. Position is the owner's cursor
// (possibly sparse) into the original code. Growing the table may introduce
// new cuts but must not rename existing entries or remove incoming paths.
struct BlockEntry {
  std::size_t slot, position;
};

template <class State>
class BlockFlow {
  struct Entry {
    std::optional<State> state;
    bool queued = false;
  };
  struct Membership {
    std::vector<Entry>& entries;
    bool& operator()(BlockEntry key) const { return entries[key.slot].queued; }
  };

 public:
  BlockFlow(std::size_t count, BlockEntry root, State initial)
      : entries_(count), queue_(pending_, Membership{entries_}) {
    entries_[root.slot].state.emplace(std::move(initial));
    queue_.Schedule(root);
  }
  BlockFlow(const BlockFlow&) = delete;
  BlockFlow& operator=(const BlockFlow&) = delete;
  bool Empty() const { return queue_.Empty(); }
  std::size_t Size() const { return entries_.size(); }
  void Grow(std::size_t count) {
    if (count > Size()) entries_.resize(count);
  }

  struct Visit {
    std::size_t position;
    State state;
  };
  Visit Next() {
    const auto key = queue_.Next();
    // A transfer may grow entries or overwrite its own input through a
    // backedge. Do not let a borrowed state escape into the transfer.
    return {key.position, *entries_[key.slot].state};
  }
  void Replay(BlockEntry key) {
    if (entries_[key.slot].state) queue_.Schedule(key);
  }
  // Merge every incoming contribution before queue coalescing. A rejected
  // join returns the original diagnostic and must abort the owner's solve.
  template <class Join>
  auto Offer(BlockEntry key, const State& incoming, Join join) {
    auto& current = entries_[key.slot].state;
    using Change = decltype(join(*current, incoming));
    Change change{true, {}};
    if (current)
      change = join(*current, incoming);
    else
      current = incoming;
    if (change.changed && change.failure.empty()) queue_.Schedule(key);
    return change;
  }

 private:
  std::vector<Entry> entries_;
  std::vector<BlockEntry> pending_;
  PropagationQueue<PropagationOrder::kDepthFirst, std::vector<BlockEntry>,
                   Membership>
      queue_;
};
}  // namespace abcd::graph
