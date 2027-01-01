// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <bit>
#include <cstdio>
#include <deque>
#include <string_view>

#include "abcd/graph/block_flow.h"
#include "abcd/graph/dense_components.h"
#include "abcd/graph/disjoint_sets.h"
#include "abcd/graph/incremental_joins.h"
#include "abcd/graph/value_components.h"
#include "abcd/graph/value_dependents.h"
#include "abcd/graph/value_flow.h"
#include "abcd/graph/widest_paths.h"

namespace {
// Exhaust all directed four-node graphs, including self edges. The
// independent oracle uses transitive closure rather than a DFS.
struct Adjacency {
  std::array<unsigned, 4> rows;
  unsigned Size() const { return 4; }
  unsigned First(unsigned node) const {
    return rows[node] ? rows[node] : UINT32_MAX;
  }
  unsigned Next(unsigned, unsigned bits) const {
    bits &= bits - 1;
    return bits ? bits : UINT32_MAX;
  }
  unsigned Target(unsigned, unsigned bits) const {
    return std::countr_zero(bits);
  }
};

// Add one vertex at a time. A sparse position is deliberately unrelated
// to its dense slot. The reference solution uses transitive closure of
// the final graph, independent of the incremental queue and its order.
bool CheckGrowth(const Adjacency& graph, const std::array<unsigned, 4>& reach) {
  using namespace abcd::graph;
  struct Change {
    bool changed;
    std::string_view failure;
  };
  auto join = [](unsigned& value, unsigned incoming) {
    const auto before = value;
    value |= incoming;
    return Change{value != before, {}};
  };
  auto key = [](unsigned id) { return BlockEntry{id, 37 + 19 * id}; };
  BlockFlow<unsigned> flow(1, key(0), 0);
  unsigned observed[4]{};
  for (unsigned added = 0; added < 4; ++added) {
    flow.Grow(added + 1);
    for (unsigned i = 0; i < added; ++i) {
      if (graph.rows[i] & (1u << added)) {
        flow.Replay(key(i));
        flow.Replay(key(i));
      }
    }
    while (!flow.Empty()) {
      auto [pos, value] = flow.Next();
      const unsigned id = (pos - 37) / 19;
      if (id > added || key(id).position != pos) return false;
      observed[id] = value | (1u << id);
      for (unsigned j = 0; j <= added; ++j)
        if (graph.rows[id] & (1u << j)) flow.Offer(key(j), observed[id], join);
    }
  }
  for (unsigned i = 0; i < 4; ++i) {
    unsigned expected = 0;
    for (unsigned j = 0; j < 4; ++j)
      if ((!j || (reach[0] & (1u << j))) && (j == i || (reach[j] & (1u << i))))
        expected |= 1u << j;
    if (observed[i] != expected) return false;
  }
  const auto rejected = flow.Offer(
      key(0), 0, [](auto&, auto) { return Change{true, "conflict"}; });
  return rejected.failure == "conflict" && flow.Empty();
}

struct Witnesses {
  unsigned bits = 0;
  bool operator==(const Witnesses&) const = default;
  bool Saturated() const { return bits == 15; }
  Witnesses Join(Witnesses other) const { return {bits | other.bits}; }
};
using Joins = abcd::graph::IncrementalJoins<Witnesses>;

// Gray order changes one arc per revision. Compare the result to an
// independent closure for both all seeds and a narrowed subset of seeds.
bool CheckRevisions(Joins& joins, const Adjacency& graph,
                    const std::array<unsigned, 4>& reach, unsigned subset) {
  for (unsigned enabled : {15u, subset}) {
    joins.Begin(4);
    for (unsigned i = 0; i < 4; ++i) {
      joins.Seed(i, {enabled & (1u << i)});
      for (unsigned j = 0; j < 4; ++j)
        if (graph.rows[i] & (1u << j)) joins.Connect(i, j);
    }
    joins.Solve();
    for (unsigned i = 0; i < 4; ++i) {
      unsigned expected = 1u << i;
      for (unsigned j = 0; j < 4; ++j)
        if (reach[j] & (1u << i)) expected |= 1u << j;
      if (joins.Value(i).bits != (expected & enabled)) return false;
    }
  }
  return true;
}

bool CheckRetraction() {
  Joins joins;
  auto build = [&](unsigned inputs) {
    joins.Begin(6);
    joins.Seed(0, {1});
    joins.Seed(4, {2});
    for (unsigned i = 0; i < inputs; ++i) joins.Connect(0, 1);
    joins.Connect(1, 2);
    joins.Connect(2, 1);
    joins.Connect(2, 3);
    joins.Connect(4, 5);
  };
  build(2);
  joins.Solve();
  build(1);
  bool invalidated = false;
  joins.Solve([](auto a, auto b) { return a == b; },
              [&](unsigned id) { invalidated |= id == 1; });
  if (!invalidated || joins.Value(3).bits != 1) return false;
  build(0);
  joins.Solve();
  if (joins.Value(1).bits || joins.Value(2).bits || joins.Value(3).bits ||
      joins.Value(5).bits != 2 || joins.Recomputed(5))
    return false;
  build(1);
  struct Interrupted {};
  try {
    joins.Solve([](auto, auto) { return false; },
                [](unsigned) { throw Interrupted{}; });
    return false;
  } catch (const Interrupted&) {
  }
  build(1);
  joins.Solve();
  if (joins.Value(3).bits != 1 || joins.Value(5).bits != 2) return false;
  build(0);
  try {
    joins.Connect(6, 1);
    return false;
  } catch (const std::out_of_range&) {
  }
  build(1);
  joins.Solve();
  return !joins.Recomputed(3) && joins.Value(3).bits == 1;
}

bool Check(unsigned mask, Joins& joins) {
  Adjacency graph{};
  for (unsigned i = 0; i < 4; ++i) graph.rows[i] = (mask >> (4 * i)) & 15;
  auto reachable = graph.rows;
  for (unsigned k = 0; k < 4; ++k)
    for (auto& row : reachable)
      if (row & (1u << k)) row |= reachable[k];

  if (!CheckGrowth(graph, reachable) ||
      !CheckRevisions(joins, graph, reachable, (mask ^ (mask >> 8)) & 15))
    return false;
  std::array<std::byte, 512> buffer;
  std::pmr::monotonic_buffer_resource memory(buffer.data(), buffer.size());
  unsigned retired = 0;
  bool valid = true;
  abcd::graph::VisitDenseComponents(
      graph, memory, [&](auto group, bool cyclic) {
        unsigned members = 0;
        for (auto node : group) {
          if (node >= 4 || ((members | retired) & (1u << node))) {
            valid = false;
            return;
          }
          members |= 1u << node;
        }
        if (!members) valid = false;
        for (auto node : group) {
          if (cyclic != bool(reachable[node] & (1u << node))) valid = false;
          if (reachable[node] & ~(members | retired)) valid = false;
          for (unsigned i = 0; i < 4; ++i) {
            const bool equivalent =
                node == i || ((reachable[node] & (1u << i)) &&
                              (reachable[i] & (1u << node)));
            if (equivalent != bool(members & (1u << i))) valid = false;
          }
        }
        retired |= members;
      });
  return valid && retired == 15;
}

// Uses 0 and 2 have the same producer and consumer. The literal and the
// external anchor must remain in the IR but not in the equation cycle.
bool CheckValues() {
  using namespace abcd;
  std::pmr::monotonic_buffer_resource scratch;
  ir::UseChains inputs(scratch);
  inputs.Reset(4, 6);
  const unsigned owners[] = {0, 1, 0, 0, 1, 3};
  const std::optional<std::uint32_t> operands[] = {1, 0, 1, {}, 2, 1};
  for (unsigned i = 0; i < 6; ++i) inputs.Link(owners[i], i);
  std::vector<unsigned> seen;
  for (auto use : inputs.Occurrences(0)) seen.push_back(use);
  if (seen != std::vector<unsigned>{3, 2, 0}) return false;
  std::vector<unsigned> groups;
  graph::VisitValueComponents(
      inputs, scratch, [](unsigned v) { return v != 2; },
      [&](unsigned u) { return operands[u]; },
      [&](auto members, bool cyclic) {
        unsigned mask = cyclic ? 16 : 0;
        for (auto id : members) mask |= 1u << id;
        groups.push_back(mask);
      });
  if (groups != std::vector<unsigned>{19, 8}) return false;
  inputs.Reset(1, 1);
  if (inputs.First(0) != ir::UseChains::end) return false;
  inputs.Link(0, 0);
  return inputs.First(0) == 0 && inputs.Next(0) == ir::UseChains::end;
}

bool CheckWidestPaths() {
  using namespace abcd::graph;
  struct Edge { unsigned source, target, capacity; };
  // Independently compute all-pairs max-min closure. Include parallel
  // edges, reachable zero capacities, unreachable cycles and self edges.
  for (unsigned mask = 0; mask < 512; ++mask) {
    std::pmr::monotonic_buffer_resource memory;
    std::pmr::vector<Edge> edges(&memory);
    long long best[3][3]{};
    for (unsigned i = 0; i < 3; ++i) for (unsigned j = 0; j < 3; ++j) {
      best[i][j] = i == j ? std::numeric_limits<unsigned>::max() : -1LL;
      if (!(mask & (1u << (3 * i + j)))) continue;
      const auto capacity = (2 * i + j) % 4;
      edges.push_back({i, j, capacity});
      edges.push_back({i, j, 0});
      if (i != j) best[i][j] = capacity;
    }
    for (unsigned k = 0; k < 3; ++k) for (auto& row : best)
      for (unsigned j = 0; j < 3; ++j)
        row[j] = std::max(row[j], std::min(row[k], best[k][j]));
    const ValueDependents<Edge, unsigned> graph(
        3, std::span<const Edge>{edges}, [](Edge e) { return e.source; }, [](Edge e) { return e; }, memory);
    for (unsigned i = 0; i < 3; ++i) {
      const auto result = WidestPaths<unsigned>(
          graph, i, [](Edge e) { return e.capacity; }, memory);
      for (unsigned j = 0; j < 3; ++j)
        if ((result[j] ? static_cast<long long>(*result[j]) : -1LL) != best[i][j]) return false;
    }
  }
  return true;
}

bool CheckDependents() {
  using namespace abcd::graph;
  struct Use {
    unsigned source, target;
    bool filter;
    bool operator==(const Use&) const = default;
  };
  // Keep both guarded alternatives and every self-edge. The same
  // consumer after a source-changing edge needs a new evaluation.
  const Use parallel[]{{2, 3, true}, {2, 3, true}, {2, 3, false},
                       {2, 2, false}, {2, 2, false}, {2, 3, false}};
  std::vector<unsigned> visits;
  VisitIdempotentUsers(2, std::span<const Use>{parallel},
                       [](Use use) { return use.target; },
                       [&](Use use) { visits.push_back(2 * use.target + use.filter); });
  if (visits != std::vector<unsigned>{7, 6, 4, 4, 6}) return false;
  const Use uses[]{{2, 3, true}, {1, 1, false}, {2, 0, false}, {2, 3, false}};
  const auto source = [](const Use& use) { return use.source; };
  auto& memory = *std::pmr::new_delete_resource();
  const ValueDependents<Use> forward(
      4, std::span<const Use>{uses}, source, [](const Use& use) { return use; },
      memory);
  const ValueDependents<unsigned, unsigned, OccurrenceOrder::kReverse> reverse(
      4, std::span<const Use>{uses}, source,
      [](const Use& use) { return use.target + (use.filter ? 4 : 0); }, memory);
  const auto row = forward.Users(2);
  const auto back = reverse.Users(2);
  if (row.size() != 3 || row[0].target != 3 || !row[0].filter ||
      row[1].target != 0 || row[2].target != 3 || row[2].filter ||
      back.size() != 3 || back[0] != 3 || back[1] != 0 || back[2] != 7 ||
      forward.HasUsers(0) || reverse.HasUsers(3) ||
      forward.Users(1).size() != 1 || forward.Users(1)[0].target != 1)
    return false;
  const auto target = [](const Use& use) { return use.target; };
  const ValueDependents<unsigned> empty(1, std::span<const Use>{}, source,
                                        target, memory);
  if (!empty.Users(0).empty() || empty.HasUsers(0)) return false;
  try {
    ValueDependents<unsigned> invalid(2, std::span<const Use>{uses}, source,
                                      target, memory);
    return false;
  } catch (const std::out_of_range&) {
  }
  const std::array<Use, 256> many{};
  try {
    ValueDependents<unsigned, std::uint8_t> overflow(
        1, std::span<const Use>{many}, source, target, memory);
    return false;
  } catch (const std::length_error&) {
  }
  return true;
}

// A queued definition must accept both contributions before expansion.
// A self-edge that widens it requires one further visit. Repeated inputs
// and the unchanged cycle must stop without an iteration limit.
bool CheckFlow() {
  std::pmr::vector<unsigned> pending;
  unsigned facts[] = {0, 0, 0};
  bool queued[] = {false, false, false};
  unsigned visits[] = {0, 0, 0};
  abcd::graph::PropagateValues(
      pending,
      [&](unsigned id, unsigned bits) {
        const auto old = facts[id];
        facts[id] |= bits;
        return facts[id] != old;
      },
      [](const auto&, const auto& offer) {
        offer(0, 1u);
        offer(0, 2u);
        offer(0, 1u);
      },
      [&](unsigned id, const auto& offer) {
        ++visits[id];
        if (id == 0) {
          offer(1, facts[id]);
          offer(0, 4u);
        } else {
          offer(0, facts[id]);
        }
      },
      [&](unsigned id) -> bool& { return queued[id]; });
  return facts[0] == 7 && facts[1] == 7 && facts[2] == 0 && visits[0] == 2 &&
         visits[1] == 1 && visits[2] == 0 && !queued[0] && !queued[1] &&
         pending.empty();
}

bool CheckFifo() {
  using namespace abcd::graph;
  std::pmr::vector<unsigned> slots;
  slots.reserve(7);
  const auto initial = slots.capacity();
  PropagationQueue<PropagationOrder::kFirstInFirstOut, decltype(slots),
                   std::nullptr_t>
      queue(slots, nullptr);
  std::deque<unsigned> reference;
  unsigned next = 0;
  const auto push = [&] {
    queue.Schedule(next);
    reference.push_back(next++);
  };
  const auto pop = [&] {
    if (queue.Empty() || queue.Next() != reference.front()) return false;
    reference.pop_front();
    return queue.Empty() == reference.empty();
  };
  // Constant occupancy across many wraps must not allocate more slots.
  for (unsigned i = 0; i < 7; ++i) push();
  for (unsigned i = 0; i < 100000; ++i) {
    if (!pop()) return false;
    push();
  }
  if (slots.capacity() != initial) return false;
  // Force repeated growth with a nonzero head, then drain and reuse.
  for (unsigned i = 0; i < 5000; ++i) {
    if (!pop()) return false;
    push();
    push();
  }
  while (!reference.empty())
    if (!pop()) return false;
  push();
  return pop();
}

template <abcd::graph::PropagationOrder order>
bool CheckDefinitions() {
  using namespace abcd::graph;
  struct Edge {
    unsigned source, target, filter;
  };
  constexpr Edge edges[] = {{0, 1, 1}, {0, 1, 2}, {1, 1, 4}, {1, 2, 7}};
  std::pmr::monotonic_buffer_resource memory;
  const ValueDependents<Edge> users(
      4, std::span<const Edge>{edges}, [](Edge e) { return e.source; },
      [](Edge e) { return e; }, memory);
  std::pmr::vector<std::uint32_t> pending(&memory);
  std::uint8_t marked[] = {1, 1, 1, 1};
  unsigned facts[] = {3, 0, 0, 8};
  unsigned visits[4] = {};
  PropagateDefinitions<order>(
      users, pending, marked, [&](unsigned id) { return facts[id] != 0; },
      [&](unsigned id, unsigned bits) {
        const auto prior = facts[id];
        facts[id] |= bits;
        return prior != facts[id];
      },
      [&](unsigned id, auto row, const auto& offer) {
        ++visits[id];
        const auto input = facts[id];
        for (auto edge : row)
          offer(edge.target, edge.target == id ? 4u : input & edge.filter);
      });
  return facts[1] == 7 && facts[2] == 7 && facts[3] == 8 && visits[0] == 1 &&
         visits[1] == 2 && !visits[2] && !visits[3] && !marked[0] &&
         !marked[1] && !marked[2] && !marked[3] && pending.empty();
}

// Wide cursors and a long cycle exercise both non-recursive stacks.
struct Ring {
  unsigned Size() const { return 100000; }
  std::uint64_t First(unsigned) const { return 1ull << 34; }
  std::uint64_t Next(unsigned, std::uint64_t) const { return UINT64_MAX; }
  unsigned Target(unsigned id, std::uint64_t cursor) const {
    return cursor == First(id) ? (id + 1) % Size() : id;
  }
};
}  // namespace

int main() {
  {
    abcd::graph::DisjointSets groups(5u);
    groups.Connect(3, 0);
    groups.Connect(0, 2);
    groups.Connect(1, 4);
    const auto roots = std::move(groups).ReleaseRoots();
    if (roots[0] != 3 || roots[2] != 3 || roots[4] != 1) return 7;
  }
  // Construct a balanced forest without touching the leaves between
  // merges. A parent lookup or a single halving pass misses deep roots.
  {
    abcd::graph::DisjointSets groups(std::uint32_t{33});
    for (unsigned width = 1; width < 32; width *= 2)
      for (unsigned end = 32; end; end -= 2 * width)
        groups.Connect(end - 1, end - 1 - width);
    groups.Connect(31, 31);
    if (groups.Size(31) != 32 || groups.Size(32) != 1) return 7;
    const auto roots = std::move(groups).ReleaseRoots();
    if (roots.size() != 33 || roots[32] != 32) return 7;
    for (unsigned i = 0; i < 32; ++i)
      if (roots[i] != 31) return 7;
  }
  if (!CheckFifo() ||
      !CheckDefinitions<abcd::graph::PropagationOrder::kFirstInFirstOut>() ||
      !CheckDefinitions<abcd::graph::PropagationOrder::kDepthFirst>())
    return 6;
  if (!CheckValues()) return 3;
  if (!CheckFlow() || !CheckDependents() || !CheckWidestPaths()) return 4;
  if (!CheckRetraction()) return 5;
  Joins joins;
  for (unsigned mask = 0; mask < 65536; ++mask)
    if (!Check(mask ^ (mask >> 1), joins)) {
      std::fprintf(stderr, "component mismatch for graph %04x\n",
                   mask ^ (mask >> 1));
      return 1;
    }
  Ring ring;
  unsigned groups = 0;
  std::size_t members = 0;
  abcd::graph::VisitDenseComponents(ring, *std::pmr::new_delete_resource(),
                                    [&](auto group) {
                                      ++groups;
                                      members += group.size();
                                    });
  return groups == 1 && members == ring.Size() ? 0 : 2;
}
