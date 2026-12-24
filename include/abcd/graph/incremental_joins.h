// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_GRAPH_INCREMENTAL_JOINS_H_
#define ABCD_GRAPH_INCREMENTAL_JOINS_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <type_traits>
#include <utility>
#include <stdexcept>
#include <vector>

#include "abcd/graph/dense_components.h"

namespace abcd::graph {
struct DefaultJoinPolicy {
  using Scratch = std::pmr::monotonic_buffer_resource;
  static constexpr bool packed = false;
  static auto InvalidInput() { return std::out_of_range("invalid identity join input"); }
  static auto Overflow() { return std::length_error("identity join index overflow"); }
};

// Domain{} is bottom. Join must be associative, commutative and
// idempotent. Saturated() may only report a value absorbing every input.
// IDs must keep their meaning within one owner's revision sequence.
// Begin, Seed and Connect describe the complete next projection. Only a
// successful Solve publishes a readable result. An interrupted publication
// invalidates the projection and the next Begin starts cold.
// X[i] = seed[i] | union(X[p] for p in inputs[i]). Every member of an SCC
// has the same least solution: the join of its seeds and external inputs.
// This reduction is valid only for unconditional identity transfers. Dynamic
// guards, effects and withdrawals remain in the candidate's joint solver.
template<class Domain, class Policy = DefaultJoinPolicy>
class IncrementalJoins {
  using Scratch = typename Policy::Scratch;
  template<class Adjacency, class Visit>
  static void Components(const Adjacency& adjacency, Visit visit) {
    Scratch memory;
    VisitDenseComponents(adjacency, memory, visit);
  }
  struct Arc {
    std::uint32_t from, to;
    bool operator==(const Arc&) const = default;
  };
  struct Row {
    std::uint32_t input = 0, user = 0;
  };
  struct Program {
    // Packed domains have an unsigned two-bit payload named bits,
    // zero bottom and bitwise OR as their join.
    static constexpr bool kPacked = Policy::packed;
    using SeedWord = std::conditional_t<kPacked, std::uint64_t, Domain>;
    std::pmr::vector<SeedWord> seeds;
    std::size_t count = 0;
    void ResetSeeds(std::size_t size) {
      // Padding stays zero even when the last word was full on a prior trial.
      seeds.assign(kPacked ? size / 32 + (size % 32 != 0) : size, SeedWord{});
      count = size;
    }
    void AddSeed(std::uint32_t id, Domain value) {
      if constexpr (kPacked) {
        if (value.bits > 3) throw Policy::InvalidInput();
        seeds[id / 32] |= std::uint64_t{value.bits} << (2 * (id % 32));
      } else {
        seeds[id] = seeds[id].Join(value);
      }
    }
    // Pending SCC values use the retired lane of the least vertex ID.
    // Ascending seed comparison may reuse that lane after reading it.
    void StorePending(std::uint32_t member, Domain value) {
      if constexpr (kPacked) {
        const auto shift = 2 * (member % 32);
        auto& word = seeds[member / 32];
        word = (word & ~(std::uint64_t{3} << shift)) | (std::uint64_t{value.bits} << shift);
      } else {
        seeds[member] = value;
      }
    }
    Domain SeedAt(std::uint32_t id) const {
      if constexpr (kPacked) {
        return {static_cast<std::uint8_t>((seeds[id / 32] >> (2 * (id % 32))) & 3)};
      } else {
        return seeds[id];
      }
    }
    // Each changed lane is emitted once, even when both witnesses
    // changed. A resized seed-only graph compares just the shared IDs.
    template<bool Resized = false, class Visit>
    void VisitSeedChanges(const Program& before, std::size_t first, Visit visit) const {
      const auto end = Resized ? std::min(seeds.size(), before.seeds.size()) : seeds.size();
      for (auto i = first; i < end; ++i) {
        if constexpr (kPacked) {
          const auto delta = seeds[i] ^ before.seeds[i];
          auto lanes = (delta | (delta >> 1)) & UINT64_C(0x5555555555555555);
          while (lanes) {
            const auto id = static_cast<std::uint32_t>(32 * i + static_cast<unsigned>(std::countr_zero(lanes)) / 2);
            if constexpr (Resized) {
              if (id >= std::min(count, before.count)) return;
            }
            visit(id);
            lanes &= lanes - 1;
          }
        } else if (seeds[i] != before.seeds[i]) {
          visit(static_cast<std::uint32_t>(i));
        }
      }
    }
    std::pmr::vector<Row> rows;
    std::pmr::vector<Arc> arcs;  // Ordered stream for exact topology comparison.
    // Separate columns let a splice move only the affected adjacency
    // interval in each direction, with contiguous reads in the solver.
    std::pmr::vector<std::uint32_t> predecessors, successors;
    // Monotone arcs in either direction imply singleton SCCs. Self loops
    // constrain neither direction. The implicit permutation is its own inverse.
    // component is indexed by vertex, member by sink-first position.
    struct Rank { std::uint32_t component, member; };
    std::pmr::vector<Rank> ranks;
    bool sinks_in_id_order = false;
    std::uint32_t ImplicitRank(std::size_t id) const {
      return static_cast<std::uint32_t>(sinks_in_id_order ? id : Size() - 1 - id);
    }
    std::uint32_t Component(std::uint32_t id) const {
      return ranks.empty() ? ImplicitRank(id) : ranks[id].component;
    }
    std::uint32_t Member(std::size_t at) const {
      return ranks.empty() ? ImplicitRank(at) : ranks[at].member;
    }
    explicit Program(std::pmr::memory_resource* memory)
        : seeds(memory), rows(memory), arcs(memory), predecessors(memory), successors(memory), ranks(memory) {}
    void Publish(Program& other, bool keep_partition) {
      // The two programs always use the same method resource.
      seeds.swap(other.seeds);
      std::swap(count, other.count);
      rows.swap(other.rows);
      arcs.swap(other.arcs);
      predecessors.swap(other.predecessors);
      successors.swap(other.successors);
      if (!keep_partition) {
        ranks.swap(other.ranks);
        std::swap(sinks_in_id_order, other.sinks_in_id_order);
      }
    }
    std::size_t Size() const { return count; }
    std::uint32_t End(std::size_t id, std::uint32_t Row::*field) const {
      return id + 1 < Size() ? rows[id + 1].*field : static_cast<std::uint32_t>(arcs.size());
    }
    std::uint32_t First(std::uint32_t id) const {
      return rows[id].user == End(id, &Row::user) ? UINT32_MAX : rows[id].user;
    }
    std::uint32_t Next(std::uint32_t id, std::uint32_t edge) const {
      return edge + 1 == End(id, &Row::user) ? UINT32_MAX : edge + 1;
    }
    std::uint32_t Target(std::uint32_t, std::uint32_t edge) const { return successors[edge]; }

    // Begin/Connect already compared the prefix. Ignore the unchanged
    // suffix too, even if an insertion shifted its physical edge numbers.
    struct Change {
      bool reuse = false;
      bool single = false;
      std::size_t suffix = 0;
      std::uint32_t removed_target = UINT32_MAX;
      Arc added{UINT32_MAX, UINT32_MAX};
      Row erase, write;
      bool redundant = false;
      // Inclusive starts of whole components in the old sink-first order.
      std::uint32_t first = UINT32_MAX, last = 0;
      bool Repair() const { return first != UINT32_MAX; }
    };
    // CSR rows are newest first. Locate both columns on one walk over
    // the shorter unchanged side, before moving any offsets or payloads.
    void LocateSplice(Change& change, std::size_t prefix) const {
      const bool remove = change.removed_target != UINT32_MAX;
      const bool insert = change.added.to != UINT32_MAX;
      const auto old = remove ? arcs[prefix] : Arc{UINT32_MAX, UINT32_MAX};
      const auto next = change.added;
      const auto suffix = prefix + (remove ? 1 : 0);
      const bool front = prefix < arcs.size() - suffix;
      const auto side = front ? std::span(arcs).first(prefix) : std::span(arcs).subspan(suffix);
      Row erased{}, written{};
      for (const auto arc : side) {
        erased.input += arc.to == old.to;
        erased.user += arc.from == old.from;
        written.input += arc.to == next.to;
        written.user += arc.from == next.from;
      }
      const auto locate = [&](const auto& column, auto field, auto key, auto payload) {
        const auto from = old.*key, to = next.*key;
        auto& erase = change.erase.*field;
        auto& write = change.write.*field;
        if (!remove) erase = static_cast<std::uint32_t>(arcs.size());
        else {
          const auto begin = rows[from].*field;
          const auto end = End(from, field);
          erase = front ? end - 1 - erased.*field : begin + erased.*field;
          // Either CSR direction can certify a surviving parallel edge.
          // Adjacent duplicates avoid the component-local search.
          change.redundant |= (erase > begin && column[erase - 1] == old.*payload) ||
                              (erase + 1 < end && column[erase + 1] == old.*payload);
        }
        if (!insert) write = static_cast<std::uint32_t>(arcs.size() - 1);
        else if (from == to) write = erase;
        else if (front) write = End(to, field) - (from < to ? 1u : 0u) - written.*field;
        else write = (rows[to].*field) - (from < to ? 1u : 0u) + written.*field;
      };
      locate(predecessors, &Row::input, &Arc::to, &Arc::from);
      locate(successors, &Row::user, &Arc::from, &Arc::to);
    }
    // Replacing one internal arc preserves the component exactly when
    // the edited graph still connects its endpoints in the old direction.
    // Substitute that path for every use of the removed arc. External arcs
    // have already passed the rank check, so no other SCC can merge.
    bool HasDetour(Arc removed, const Change& change, Program& scratch,
                   std::span<std::uint64_t> visited) const {
      const auto component = Component(removed.from);
      const auto out = End(removed.from, &Row::user) - rows[removed.from].user;
      const auto in = End(removed.to, &Row::input) - rows[removed.to].input;
      const bool reverse = in < out;
      const auto field = reverse ? &Row::input : &Row::user;
      const auto& column = reverse ? predecessors : successors;
      const auto skip = change.erase.*field;
      const auto start = reverse ? removed.to : removed.from;
      const auto goal = reverse ? removed.from : removed.to;
      const auto added = reverse ? Arc{change.added.to, change.added.from} : change.added;

      // Only aligned edits enter this search. The retired worklist has
      // one bit per old vertex and is empty until rank propagation starts.
      std::array<std::uint32_t, 16> local;
      std::size_t discovered = 0;
      auto& tail = scratch.successors;
      tail.clear();
      const auto at = [&](std::size_t i) {
        return i < local.size() ? local[i] : tail[i - local.size()];
      };
      const auto discover = [&](std::uint32_t id) {
        if (id == goal) return true;
        if (Component(id) != component) return false;
        auto& word = visited[id / 64];
        const auto mask = std::uint64_t{1} << (id % 64);
        if (!(word & mask)) {
          if (discovered < local.size()) local[discovered] = id;
          else tail.push_back(id);
          ++discovered;
          word |= mask;
        }
        return false;
      };
      discover(start);
      bool found = false;
      for (std::size_t i = 0; !found && i < discovered; ++i) {
        const auto id = at(i);
        if (id == added.from && discover(added.to)) {
          found = true;
          break;
        }
        const auto end = End(id, field);
        for (auto j = rows[id].*field; j < end; ++j) {
          if (j != skip && discover(column[j])) {
            found = true;
            break;
          }
        }
      }
      // The queue is also the exact touch log, including unexpanded rows
      // on an early hit. No rank bits or target bits are live here.
      for (std::size_t i = 0; i < discovered; ++i) visited[at(i) / 64] = 0;
      return found;
    }
    Change Compare(const Program& before, std::size_t prefix, std::span<std::uint64_t> visited) {
      // The trial contains only the tail after the common prefix.
      if (Size() != before.Size() || before.arcs.empty() || (!prefix && arcs.empty())) return {};
      auto removed = before.arcs.size(), added = arcs.size();
      while (removed > prefix && added && before.arcs[removed - 1] == arcs[added - 1]) {
        --removed;
        --added;
      }
      auto change = before.CheckEdits(prefix, std::span(before.arcs).subspan(prefix, removed - prefix),
                                      std::span(arcs).first(added), *this, visited);
      change.suffix = arcs.size() - added;
      return change;
    }
    Change CheckEdits(std::size_t prefix, std::span<const Arc> removed, std::span<const Arc> added,
                      Program& scratch, std::span<std::uint64_t> visited) const {
      Change change;
      if (removed.size() <= 1 && added.size() <= 1) {
        // A single splice changes exactly these incoming rows. This
        // certificate survives even when the SCC partition must change.
        change.single = true;
        if (!removed.empty()) change.removed_target = removed.front().to;
        if (!added.empty()) change.added = added.front();
      }
      // Outside the interval covering every ascending arc and every
      // internal deletion, the old SCCs and their sink-first order survive.
      // The edited stream may contain unchanged arcs between two edits.
      for (const auto [from, to] : added) {
        const auto first = Component(from), last = Component(to);
        if (first >= last) continue;
        change.first = std::min(change.first, first);
        change.last = std::max(change.last, last);
      }
      if (change.single) LocateSplice(change, prefix);
      for (const auto [from, to] : removed) {
        const auto cut = Component(from);
        if (from == to || cut != Component(to)) continue;
        // A surviving detour is a certificate only for a single removal.
        // Another removal could invalidate its witness in a batch.
        if (change.single && !change.Repair()) {
          if (change.redundant) continue;
          const bool isolated =
              (change.added.from != from && End(from, &Row::user) - rows[from].user == 1) ||
              (change.added.to != to && End(to, &Row::input) - rows[to].input == 1);
          if (!isolated && HasDetour(removed.front(), change, scratch, visited)) {
            change.redundant = true;
            continue;
          }
        }
        change.first = std::min(change.first, cut);
        change.last = std::max(change.last, cut);
      }
      if (change.Repair()) return change;
      change.reuse = true;
      return change;
    }

    // The edited arc uses the removed slot or one past the old CSR
    // for an insertion. Neither can collide with a surviving successor.
    // The splice has already been checked to fit below the edge sentinel.
    struct SpliceEdges {
      const Program& graph;
      const Change& change;
      std::uint32_t Existing(std::uint32_t id, std::uint32_t edge) const {
        return edge == change.erase.user ? graph.Next(id, edge) : edge;
      }
      std::uint32_t First(std::uint32_t id) const {
        if (id == change.added.from) return change.erase.user;
        return Existing(id, graph.First(id));
      }
      std::uint32_t Next(std::uint32_t id, std::uint32_t edge) const {
        return Existing(id, edge == change.erase.user ? graph.First(id) : graph.Next(id, edge));
      }
      std::uint32_t Target(std::uint32_t, std::uint32_t edge) const {
        return edge == change.erase.user ? change.added.to : graph.successors[edge];
      }
    };

    template<class Edges>
    struct IntervalView {
      const Program& graph;
      const Edges& edges;
      std::uint32_t first;
      std::size_t count;
      std::size_t Size() const { return count; }
      std::uint32_t First(std::uint32_t local) const {
        return edges.First(graph.Member(first + local));
      }
      std::uint32_t Next(std::uint32_t local, std::uint32_t edge) const {
        return edges.Next(graph.Member(first + local), edge);
      }
      std::uint32_t Target(std::uint32_t local, std::uint32_t edge) const {
        const auto id = edges.Target(graph.Member(first + local), edge);
        const auto rank = graph.Component(id);
        // External successors cannot return by the rank certificate.
        // A self edge is neutral for this membership-only traversal.
        return rank >= first && rank - first < count ? rank - first : local;
      }
    };

    template<class Edges>
    void RepairInterval(const Change& change, const Edges& edges) {
      const auto first = change.first;
      std::size_t end = change.last + 1;
      while (end < Size() && Component(Member(end)) == change.last) ++end;
      Scratch memory;
      std::pmr::vector<Rank> patch(&memory);
      patch.reserve(end - first);
      // Implicit ranks already map each member to its position. For an
      // explicit partition save only the affected starts for rollback.
      // A single cut has one known start and needs no log.
      std::pmr::vector<std::uint32_t> prior(&memory);
      if (!ranks.empty()) {
        if (first != change.last) prior.reserve(end - first);
        for (std::size_t i = first; i < end; ++i) {
          auto& rank = ranks[Member(i)].component;
          if (first != change.last) prior.push_back(rank);
          rank = static_cast<std::uint32_t>(i);
        }
      }
      try {
        Components(IntervalView<Edges>{*this, edges, first, end - first}, [&](auto group) {
          const auto start = patch.size();
          for (const auto local : group) {
            const auto id = Member(first + local);
            patch.push_back({static_cast<std::uint32_t>(first + start), id});
            // The least member owns the pending seed lane in each new SCC.
            if (id < patch[start].member) std::swap(patch[start].member, patch.back().member);
          }
        });
      } catch (...) {
        if (!ranks.empty()) {
          for (std::size_t i = first; i < end; ++i)
            ranks[Member(i)].component = prior.empty() ? first : prior[i - first];
        }
        throw;
      }
      // The first departure from monotone order needs an explicit map.
      // Preserve the old permutation outside the interval, without DFS.
      if (ranks.empty()) {
        ranks.reserve(Size());
        for (std::size_t i = 0; i < Size(); ++i) {
          const auto rank = ImplicitRank(i);
          ranks.push_back({rank, rank});
        }
      }
      for (std::size_t i = 0; i < patch.size(); ++i) {
        ranks[first + i].member = patch[i].member;
        ranks[patch[i].member].component = patch[i].component;
      }
    }

    // Replace one contiguous splice of at most one removed and one added
    // arc. Reserve all growth before publishing a repaired partition.
    void Splice(Program& after, const Change& change, std::size_t prefix) {
      const bool remove = change.removed_target != UINT32_MAX;
      const bool insert = change.added.to != UINT32_MAX;
      const auto old = remove ? arcs[prefix] : Arc{UINT32_MAX, UINT32_MAX};
      const auto next = change.added;
      // Grow both columns before changing any live offset. End() continues
      // to use the old arc count until both directions have been patched.
      if (!remove) {
        const auto capacity = arcs.size() + std::min(arcs.size() / 2 + 1, UINT32_MAX - arcs.size());
        if (arcs.capacity() == arcs.size()) arcs.reserve(capacity);
        if (predecessors.capacity() == arcs.size()) predecessors.reserve(capacity);
        if (successors.capacity() == arcs.size()) successors.reserve(capacity);
      }
      if (change.Repair()) RepairInterval(change, SpliceEdges{*this, change});
      if (!remove) {
        predecessors.resize(arcs.size() + 1);
        successors.resize(arcs.size() + 1);
      }
      const auto patch = [&](auto& column, auto field, auto key, auto payload) {
        const auto from = old.*key, to = next.*key;
        const auto erase = change.erase.*field, write = change.write.*field;
        if (erase < write)
          std::move(column.begin() + erase + 1, column.begin() + write + 1, column.begin() + erase);
        else if (write < erase)
          std::move_backward(column.begin() + write, column.begin() + erase, column.begin() + erase + 1);
        if (insert) column[write] = next.*payload;
        else column.pop_back();
        // Only the starts strictly after one changed row but not both move.
        if (from < to) {
          for (std::size_t i = std::size_t{from} + 1; i < Size() && i <= to; ++i) --(rows[i].*field);
        } else {
          for (std::size_t i = std::size_t{to} + 1; i < Size() && i <= from; ++i) ++(rows[i].*field);
        }
      };
      patch(predecessors, &Row::input, &Arc::to, &Arc::from);
      patch(successors, &Row::user, &Arc::from, &Arc::to);
      if (!remove) arcs.insert(arcs.begin() + prefix, next);
      else if (!insert) arcs.erase(arcs.begin() + prefix);
      else arcs[prefix] = next;
      seeds.swap(after.seeds);
    }

    // A batch can be local in one direction and scattered in the other.
    // Each interval is half open. The two sets of row offsets are stored
    // relative to their own first vertex in the trial's scratch columns.
    struct Window {
      std::uint32_t first = UINT32_MAX, limit = 0;
      void Include(std::uint32_t id) {
        first = std::min(first, id);
        limit = std::max(limit, id + 1);
      }
      std::size_t Width() const { return limit - first; }
      bool Contains(std::uint32_t id) const { return id >= first && id < limit; }
    };
    struct Batch { Window inputs, users; };
    bool PrepareBatch(const Program& before, std::size_t prefix, std::size_t suffix, Batch& batch) {
      const auto removed = std::span(before.arcs).subspan(prefix, before.arcs.size() - prefix - suffix);
      const auto added = std::span(arcs).first(arcs.size() - suffix);
      const auto include = [&](Arc arc) {
        batch.inputs.Include(arc.to);
        batch.users.Include(arc.from);
      };
      for (auto arc : removed) include(arc);
      for (auto arc : added) include(arc);
      if (batch.inputs.Width() + batch.users.Width() >= Size()) return false;

      // The scratch table concatenates the two windows. Each row needs
      // a stable start and a moving cursor until both columns are ready.
      rows.resize(batch.inputs.Width() + batch.users.Width());
      auto inputs = std::span(rows).first(batch.inputs.Width());
      auto users = std::span(rows).subspan(batch.inputs.Width());
      const bool forward = prefix <= suffix;
      const auto prepare = [&](Window window, auto slots, auto field, auto key, auto& column) {
        for (auto i = window.first; i < window.limit; ++i)
          slots[i - window.first].input = before.End(i, field) - before.rows[i].*field;
        for (auto arc : removed) --slots[arc.*key - window.first].input;
        for (auto arc : added) ++slots[arc.*key - window.first].input;
        std::uint32_t end = 0;
        for (auto& slot : slots) {
          const auto start = end;
          end += slot.input;
          slot = {start, forward ? end : start};
        }
        column.resize(end);
      };
      prepare(batch.inputs, inputs, &Row::input, &Arc::to, predecessors);
      prepare(batch.users, users, &Row::user, &Arc::from, successors);

      // A CSR row is [reversed suffix, reversed edits, reversed prefix].
      // Fill from the nearer end of the stream. The remaining contiguous
      // run is already in order in the old row, regardless of duplicates.
      const bool isolated = predecessors.size() == added.size() && successors.size() == added.size();
      const auto emit = [&](Arc arc) {
        if (batch.inputs.Contains(arc.to)) {
          auto& cursor = inputs[arc.to - batch.inputs.first].user;
          predecessors[forward ? --cursor : cursor++] = arc.from;
        }
        if (batch.users.Contains(arc.from)) {
          auto& cursor = users[arc.from - batch.users.first].user;
          successors[forward ? --cursor : cursor++] = arc.to;
        }
      };
      if (forward) {
        if (!isolated) for (auto arc : std::span(before.arcs).first(prefix)) emit(arc);
        for (auto arc : added) emit(arc);
      } else {
        const auto stream = std::span(arcs).first(added.size() + (isolated ? 0 : suffix));
        for (auto i = stream.size(); i > 0; --i) emit(stream[i - 1]);
      }
      if (isolated) return true;
      const auto carry = [&](Window window, auto slots, auto field, const auto& old, auto& column) {
        for (std::size_t i = 0; i < slots.size(); ++i) {
          const auto [start, cursor] = slots[i];
          const auto end = i + 1 < slots.size() ? slots[i + 1].input : column.size();
          const auto count = forward ? cursor - start : end - cursor;
          if (!count) continue;
          const auto id = window.first + i;
          const auto source = forward ? before.rows[id].*field : before.End(id, field) - count;
          std::copy_n(old.begin() + source, count, column.begin() + (forward ? start : cursor));
        }
      };
      carry(batch.inputs, inputs, &Row::input, before.predecessors, predecessors);
      carry(batch.users, users, &Row::user, before.successors, successors);
      return true;
    }
    std::span<const std::uint32_t> BatchInputs(Window inputs, std::uint32_t id) const {
      const auto at = id - inputs.first;
      const auto last = id + 1 == inputs.limit ? predecessors.size() : rows[at + 1].input;
      return std::span(predecessors).subspan(rows[at].input, last - rows[at].input);
    }
    // The prepared user window contains complete rows, including both
    // unchanged ends. Outside the window all old successor slots are valid.
    struct BatchEdges {
      const Program& before;
      const Program& after;
      const Batch& batch;
      std::uint32_t End(std::uint32_t id) const {
        if (id + 1 == batch.users.limit) return static_cast<std::uint32_t>(after.successors.size());
        return after.rows[batch.inputs.Width() + (id + 1 - batch.users.first)].input;
      }
      std::uint32_t First(std::uint32_t id) const {
        if (!batch.users.Contains(id)) return before.First(id);
        const auto slot = after.rows[batch.inputs.Width() + (id - batch.users.first)].input;
        return slot == End(id) ? UINT32_MAX : slot;
      }
      std::uint32_t Next(std::uint32_t id, std::uint32_t edge) const {
        if (!batch.users.Contains(id)) return before.Next(id, edge);
        return edge + 1 == End(id) ? UINT32_MAX : edge + 1;
      }
      std::uint32_t Target(std::uint32_t id, std::uint32_t edge) const {
        return batch.users.Contains(id) ? after.successors[edge] : before.successors[edge];
      }
    };
    void ApplyBatch(Program& after, const Batch& batch, std::size_t prefix, const Change& change) {
      // Finish both potentially throwing growth operations before changing
      // either live column. The remaining edits move only integer slots.
      const auto total = prefix + after.arcs.size();
      if (total > arcs.size()) {
        const auto capacity = std::max(total, arcs.size() +
            std::min(arcs.size() / 2 + 1, UINT32_MAX - arcs.size()));
        if (arcs.capacity() < total) arcs.reserve(capacity);
        if (predecessors.capacity() < total) predecessors.reserve(capacity);
        if (successors.capacity() < total) successors.reserve(capacity);
      }
      if (change.Repair()) RepairInterval(change, BatchEdges{*this, after, batch});
      const auto replace = [&](Window window, std::size_t offset, auto field, auto& column, const auto& patch) {
        const auto first = rows[window.first].*field;
        const auto last = End(window.limit - 1, field);
        if (total > arcs.size()) {
          column.resize(total);
          std::move_backward(column.begin() + last, column.begin() + arcs.size(), column.end());
        } else if (total < arcs.size()) {
          std::move(column.begin() + last, column.end(), column.begin() + first + patch.size());
          column.resize(total);
        }
        std::copy(patch.begin(), patch.end(), column.begin() + first);
        for (auto i = window.first; i < window.limit; ++i)
          rows[i].*field = first + after.rows[offset + (i - window.first)].input;
        if (total != arcs.size()) {
          for (std::size_t i = window.limit; i < Size(); ++i)
            rows[i].*field = static_cast<std::uint32_t>(rows[i].*field - last + first + patch.size());
        }
      };
      replace(batch.inputs, 0, &Row::input, predecessors, after.predecessors);
      replace(batch.users, batch.inputs.Width(), &Row::user, successors, after.successors);
      // Keep the certified prefix in place. If the length changed, the
      // tail already contains the shifted suffix in its final order.
      const auto write = total == arcs.size() ? after.arcs.size() - change.suffix : after.arcs.size();
      arcs.resize(total);
      std::copy_n(after.arcs.begin(), write, arcs.begin() + prefix);
      // Seed deltas are still compared against the old lanes before swap.
    }

    // Build both CSR directions. Return true only when the new adjacency
    // needs an interval repair against the old partition. A monotone graph
    // gets an implicit partition for free while counting row lengths.
    [[nodiscard]] bool Index(bool reuse_partition, bool can_repair) {
      rows.assign(arcs.empty() ? 0 : Size(), Row{});
      predecessors.resize(arcs.size());
      successors.resize(arcs.size());
      ranks.clear();
      sinks_in_id_order = false;
      if (arcs.empty()) return false;
      bool forward = true, backward = true;
      for (const auto arc : arcs) {
        ++rows[arc.from].user;
        ++rows[arc.to].input;
        forward &= arc.from <= arc.to;
        backward &= arc.from >= arc.to;
      }
      // End cursors become row starts after filling in reverse insertion
      // order, matching the old prepended adjacency (including duplicates).
      std::uint32_t inputs = 0, users = 0;
      for (std::size_t i = 0; i < Size(); ++i) {
        auto& row = rows[i];
        inputs += row.input;
        users += row.user;
        row.input = inputs;
        row.user = users;
      }
      for (const auto arc : arcs) {
        successors[--rows[arc.from].user] = arc.to;
        predecessors[--rows[arc.to].input] = arc.from;
      }
      if (reuse_partition || forward) return false;
      if (backward) {
        sinks_in_id_order = true;
        return false;
      }
      if (can_repair) return true;
      ranks.resize(Size());
      std::uint32_t position = 0;
      Components(*this, [&](auto group) {
        const auto start = position;
        for (const auto id : group) {
          ranks[id].component = start;
          ranks[position++].member = id;
          // Keep the least ID first without sorting the component. Its
          // retired seed is safe to overwrite on any member's first delta.
          if (id < ranks[start].member)
            std::swap(ranks[start].member, ranks[position - 1].member);
        }
      });
      return false;
    }
  };
  // The directory follows its data in the existing work buffer. One bit
  // per nonempty word lets distant edits share a queue without walking
  // the entire gap. Small graphs keep just the original dense column.
  struct WorkColumn {
    static std::size_t Storage(std::size_t words) {
      return words + (words > 64 ? (words + 63) / 64 : 0);
    }
    WorkColumn(std::span<std::uint64_t> storage, std::size_t words)
        : data(storage.first(words)), directory(storage.subspan(words, Storage(words) - words)),
          first(words) {}
    void Mark(std::uint32_t id) {
      const std::size_t word = id / 64;
      if (data[word] == 0) {
        if (!directory.empty()) directory[word / 64] |= std::uint64_t{1} << (word % 64);
        first = std::min(first, word);
        limit = std::max(limit, word + 1);
      }
      data[word] |= std::uint64_t{1} << (id % 64);
    }
    void MarkSuffix(std::size_t from, std::size_t size) {
      const auto fill = [](std::span<std::uint64_t> column, std::size_t begin, std::size_t end) {
        column[begin / 64] |= UINT64_MAX << (begin % 64);
        std::fill(column.begin() + begin / 64 + 1, column.end(), UINT64_MAX);
        if (end % 64) column.back() &= (std::uint64_t{1} << (end % 64)) - 1;
      };
      fill(data, from, size);
      if (!directory.empty()) fill(directory, from / 64, data.size());
      first = std::min(first, from / 64);
      limit = data.size();
    }
    // Ascending traversal is required for input notifications. During a
    // drain the caller only writes other columns, never this directory.
    template<bool Drain, class Visit>
    void VisitWords(Visit visit) {
      if (first >= limit) return;
      if (directory.empty()) {
        for (auto i = first; i < limit; ++i) visit(i, data[i]);
        if constexpr (Drain) std::fill(data.begin() + first, data.begin() + limit, 0);
        return;
      }
      for (auto page = first / 64; page <= (limit - 1) / 64; ++page) {
        auto mask = directory[page];
        if (!mask) continue;
        if (mask == UINT64_MAX) {
          const auto base = page * 64;
          for (auto i = base; i < base + 64; ++i) visit(i, data[i]);
          if constexpr (Drain) std::fill_n(data.begin() + base, 64, 0);
        } else {
          for (; mask; mask &= mask - 1) {
            const auto i = page * 64 + std::countr_zero(mask);
            visit(i, data[i]);
            if constexpr (Drain) data[i] = 0;
          }
        }
        if constexpr (Drain) directory[page] = 0;
      }
    }
    // Return an exclusive upper bound. Re-read the current directory
    // because propagation may have filled any lower word since the pop.
    std::size_t Below(std::size_t end) const {
      if (directory.empty() || end <= first || data[end - 1]) return end;
      auto page = (end - 1) / 64;
      auto mask = directory[page] & (UINT64_MAX >> (63 - (end - 1) % 64));
      while (!mask && page > first / 64) mask = directory[--page];
      return mask ? page * 64 + std::bit_width(mask) : first;
    }
    std::span<std::uint64_t> data, directory;
    std::size_t first, limit = 0;
  };
  Program settled_, trial_;
  std::pmr::vector<Domain> solution_;
  // Only this interval may contain bits after publication. Keep it
  // across exact hits: Recomputed hides those bits until the next edit.
  std::pmr::vector<std::uint64_t> affected_;
  std::uint32_t dirty_first_ = 0, dirty_limit_ = 0;
  // Until a second edit is proved, the stream is an old prefix, one
  // literal arc and a suffix borrowed at offset -1, 0 or +1. Parallel
  // arcs can keep several alignments alive until the final length is known.
  struct Replay {
    std::size_t prefix = 0, seen = 0;
    Arc literal{};
    bool insert = false, replace = false, erase = false;
    bool Accept(std::span<const Arc> old, Arc arc) {
      if (seen == prefix) {
        if (seen < old.size() && old[seen] == arc) {
          ++prefix;
        } else {
          literal = arc;
          insert = true;
          replace = seen < old.size();
          erase = seen + 1 < old.size() && old[seen + 1] == arc;
        }
      } else {
        const bool longer = insert && seen - 1 < old.size() && old[seen - 1] == arc;
        const bool equal = replace && seen < old.size() && old[seen] == arc;
        const bool shorter = erase && seen + 1 < old.size() && old[seen + 1] == arc;
        // On failure preserve the previous witness for MaterializeTail.
        if (!longer && !equal && !shorter) return false;
        insert = longer;
        replace = equal;
        erase = shorter;
      }
      ++seen;
      return true;
    }
    bool Single(std::size_t size) const {
      if (seen == prefix) return seen + 1 == size;  // Missing final arc.
      return (insert && seen == size + 1) || (replace && seen == size) || (erase && seen + 1 == size);
    }
  } replay_;
  bool comparing_ = false, unchanged_ = false;
  // Begin/Connect alone never enter publication. After an interrupted
  // in-place solve neither the old nor the new cache is a fixed point.
  bool published_ = true;

  // A later Begin can discard this trial without touching the settled
  // prefix. Only a full reindex needs the prefix in the trial buffer.
  void MaterializeTail(bool appending) {
    comparing_ = false;
    auto& out = trial_.arcs;
    const auto& old = settled_.arcs;
    const auto& r = replay_;
    const auto count = r.seen - r.prefix + (appending ? 1 : 0);
    if (out.capacity() < count) out.reserve(std::max(count, old.size() - r.prefix));
    if (r.seen == r.prefix) return;
    out.push_back(r.literal);
    const auto tail = r.seen - r.prefix - 1;
    if (!tail) return;
    // Any surviving alignment reconstructs exactly the accepted stream.
    const auto first = old.begin() + r.prefix + (r.insert ? 0 : r.replace ? 1 : 2);
    out.insert(out.end(), first, first + tail);
  }
  bool SamePredecessors(std::size_t id) const {
    if (id >= settled_.Size()) return false;
    // Empty programs omit the CSR entirely. A transition to or from
    // such a program changes only rows that actually had inputs.
    if (settled_.arcs.empty())
      return trial_.arcs.empty() || trial_.rows[id].input == trial_.End(id, &Row::input);
    if (trial_.arcs.empty())
      return settled_.rows[id].input == settled_.End(id, &Row::input);
    const auto& before = settled_.rows[id];
    const auto& now = trial_.rows[id];
    const auto end = settled_.End(id, &Row::input);
    if (end - before.input != trial_.End(id, &Row::input) - now.input) return false;
    for (auto i = before.input, j = now.input; i < end; ++i, ++j)
      if (settled_.predecessors[i] != trial_.predecessors[j]) return false;
    return true;
  }

 public:
  explicit IncrementalJoins(std::pmr::memory_resource* memory = std::pmr::get_default_resource())
      : settled_(memory), trial_(memory), solution_(memory), affected_(memory) {}
  IncrementalJoins(const IncrementalJoins&) = delete;
  IncrementalJoins& operator=(const IncrementalJoins&) = delete;
  void Begin(std::size_t count) {
    if (count > UINT32_MAX) throw Policy::Overflow();
    trial_.ResetSeeds(count);
    trial_.arcs.clear();
    if (!published_) {
      // A candidate may abandon a solve through an exception in a demand
      // observer. Force a cold start, retaining the method's buffer capacity.
      settled_.ResetSeeds(0);
      settled_.arcs.clear();
      solution_.clear();
      // An interrupted observer can leave both the worklist and the
      // temporary target column partially populated, with no valid bounds.
      affected_.clear();
      dirty_first_ = dirty_limit_ = 0;
      published_ = true;
    }
    replay_ = {};
    comparing_ = count == settled_.Size();
  }
  // Vertices can be discovered at the first unresolved use. Compare
  // edges as they arrive, but certify the final vertex extent only at Solve.
  void BeginGrowing() requires (!Program::kPacked) {
    Begin(0);
    // The first unresolved arc always has two distinct endpoints. On
    // later trials reuse the previous compact extent as a capacity hint.
    trial_.seeds.reserve(std::max<std::size_t>(2, settled_.Size()));
    comparing_ = true;
  }
  std::uint32_t AddVertex() requires (!Program::kPacked) {
    if (trial_.count == UINT32_MAX) throw Policy::Overflow();
    trial_.seeds.emplace_back();
    return static_cast<std::uint32_t>(trial_.count++);
  }
  void Seed(std::uint32_t to, Domain value) {
    if (to >= trial_.Size()) throw Policy::InvalidInput();
    trial_.AddSeed(to, value);
  }
  void Connect(std::uint32_t from, std::uint32_t to) {
    if (from >= trial_.Size() || to >= trial_.Size()) throw Policy::InvalidInput();
    if (comparing_) {
      if (replay_.seen >= UINT32_MAX) throw Policy::Overflow();
      if (replay_.Accept(settled_.arcs, {from, to})) return;
      MaterializeTail(true);
    }
    if (trial_.arcs.size() >= UINT32_MAX - replay_.prefix) throw Policy::Overflow();
    trial_.arcs.push_back({from, to});
  }

  void Solve() { Solve([](Domain, Domain) { return true; }, [](std::uint32_t) {}); }
  // A demand expansion observes the ordered predecessor IDs and the
  // classification of each source, not the merged value of the target.
  // Invalidate may see a target more than once. It must not inspect the
  // partially updated solution or modify the graph.
  template<class Equivalent, class Invalidate>
  void Solve(Equivalent equivalent, Invalidate invalidate) {
    const auto prefix = replay_.prefix;
    const auto size = settled_.arcs.size();
    const bool aligned = trial_.Size() == settled_.Size();
    const bool same = aligned && comparing_ && prefix == size && replay_.seen == size;
    // An exact hit still owns the previous dirty interval. On any miss
    // retire it before checking structural edits. An interrupted search
    // follows the same cold restart rule as an interrupted publication.
    const auto first_seed_change = [&] {
      const auto first = std::mismatch(trial_.seeds.begin(), trial_.seeds.end(), settled_.seeds.begin()).first;
      return static_cast<std::size_t>(first - trial_.seeds.begin());
    };
    std::size_t first_word = 0;
    if (same) {
      first_word = first_seed_change();
      if (first_word == trial_.seeds.size()) {
        unchanged_ = true;
        return;
      }
    }
    published_ = false;
    if (dirty_first_ < dirty_limit_) {
      WorkColumn previous(affected_, (settled_.Size() + 63) / 64);
      previous.first = dirty_first_;
      previous.limit = dirty_limit_;
      previous.template VisitWords<true>([](std::size_t, std::uint64_t) {});
    }
    typename Program::Change change;
    if (!same) {
      if (aligned && comparing_ && size && replay_.seen && replay_.Single(size)) {
        change = settled_.CheckEdits(prefix, std::span(settled_.arcs).subspan(prefix, replay_.seen <= size ? 1 : 0),
                                     std::span<const Arc>(&replay_.literal, replay_.seen >= size ? 1 : 0), trial_, affected_);
        // Every certified single edit can patch both CSR columns, even
        // when its rank interval needs repair. Keep the suffix borrowed.
      } else {
        if (comparing_) MaterializeTail(false);
        change = trial_.Compare(settled_, prefix, affected_);
      }
    }
    // The common prefix and suffix contribute identical ordered inputs
    // to every vertex. For sparse edits, deduplicate only the intervening
    // targets in a second bitmap. SCC ranks cannot identify these rows:
    // two members can change subscriptions even if their union is stable.
    const bool sparse = aligned && !same && !change.single &&
        (size - prefix - change.suffix) + (trial_.arcs.size() - change.suffix) < trial_.Size();
    // A single edit retains its removed target. For longer edits the
    // old prefix and suffix must account for every edge to prove growth.
    const bool insert_batch = change.reuse && !change.single && size - prefix == change.suffix;
    const bool separate_seeds = same || change.single || sparse || insert_batch;
    if (separate_seeds && !same) first_word = first_seed_change();
    const bool splice = change.single;
    typename Program::Batch windows;
    const bool batch = sparse && (change.reuse || change.Repair()) &&
        trial_.PrepareBatch(settled_, prefix, change.suffix, windows);
    const bool in_place = same || splice || batch;
    auto& graph = in_place ? settled_ : trial_;
    bool repair_index = false;
    if (!in_place) {
      if (prefix) graph.arcs.insert(graph.arcs.begin(), settled_.arcs.begin(), settled_.arcs.begin() + prefix);
      // A wide CSR edit need not span the SCC order. Keep the cold path
      // when every old component is inside the repair interval.
      const bool proper = change.Repair() &&
          (change.first != 0 || change.last != settled_.Component(settled_.Member(settled_.Size() - 1)));
      repair_index = graph.Index(change.reuse, proper);
    }
    // Borrow both directions of the old partition, never its old edges.
    const bool borrow = change.reuse || repair_index;
    const auto& partition = borrow ? settled_ : graph;
    const auto words = (graph.Size() + 63) / 64;
    const bool compare_targets = sparse && !batch && !insert_batch;
    const auto old_size = settled_.Size();
    // The search returned its zeroed worklist. Split the columns only
    // now, since a resized graph can move the target column boundary.
    const auto stride = WorkColumn::Storage(words);
    const auto required = compare_targets ? stride * 2 : stride;
    if (affected_.size() < required) affected_.resize(required);
    WorkColumn work(affected_, words);
    // With no transfers the seeds already are the fixed point. On the
    // first transfer preserve even untouched rows for sparse propagation.
    if (graph.arcs.empty()) {
      solution_.clear();
    } else {
      if (settled_.arcs.empty()) {
        solution_.reserve(graph.Size());
        const auto common = std::min(old_size, graph.Size());
        for (std::uint32_t id = 0; id < common; ++id)
          solution_.push_back(settled_.SeedAt(id));
      }
      solution_.resize(graph.Size());
    }
    unchanged_ = false;
    // Finish all worklist allocations before changing the settled ranks.
    // Every later dirty bit must refer to the new sink-first order.
    if (repair_index) settled_.RepairInterval(change, graph);

    // Each bit is the first member of a component in sink-first order.
    // A changed component can only wake a lower bit. Read the active word
    // again after propagating to include users in that same word.
    // Bound both passes to the occupied word interval. A propagated
    // change may extend its low end while the solver walks downwards.
    const auto enqueue = [&](std::uint32_t start) { work.Mark(start); };
    const auto mark = [&](std::uint32_t id) {
      enqueue(graph.arcs.empty() ? id : partition.Component(id));
    };
    if (batch) {
      // Compare subscriptions while the old CSR is intact. Retired input
      // cursors hold changed vertex IDs until the new SCC order is known.
      std::size_t changed = 0;
      if (!insert_batch) {
        const auto inputs = windows.inputs;
        for (auto id = inputs.first; id < inputs.limit; ++id) {
          const auto start = settled_.rows[id].input;
          const auto end = settled_.End(id, &Row::input);
          const auto before = std::span(settled_.predecessors).subspan(start, end - start);
          if (std::ranges::equal(before, trial_.BatchInputs(inputs, id))) continue;
          invalidate(id);
          trial_.rows[changed++].user = id;
        }
      }
      graph.ApplyBatch(trial_, windows, prefix, change);
      for (std::size_t i = 0; i < changed; ++i) mark(trial_.rows[i].user);
    } else if (compare_targets) {
      WorkColumn targets(std::span(affected_).subspan(stride, stride), words);
      const auto collect = [&](const Program& program) {
        const auto end = program.arcs.size() - change.suffix;
        for (auto i = prefix; i < end; ++i) targets.Mark(program.arcs[i].to);
      };
      collect(settled_);
      collect(trial_);
      targets.template VisitWords<true>([&](std::size_t i, std::uint64_t bits) {
        for (; bits; bits &= bits - 1) {
          const auto id = static_cast<std::uint32_t>(i * 64 + std::countr_zero(bits));
          if (SamePredecessors(id)) continue;
          invalidate(id);
          mark(id);
        }
      });
    } else if (!separate_seeds && graph.arcs.empty() && settled_.arcs.empty()) {
      // Only the extent changed structurally. New rows have no previous
      // subscription, even when their initial value is bottom. Keep the
      // observer order but mark the entire suffix in word-sized runs.
      trial_.template VisitSeedChanges<true>(settled_, 0, enqueue);
      if (old_size < graph.Size()) {
        for (auto id = static_cast<std::uint32_t>(old_size); id < graph.Size(); ++id)
          invalidate(id);
        work.MarkSuffix(old_size, graph.Size());
      }
    } else if (!separate_seeds) {
      for (std::uint32_t id = 0; id < graph.Size(); ++id) {
        if (!SamePredecessors(id)) invalidate(id);
        else if (settled_.SeedAt(id) == trial_.SeedAt(id)) continue;
        mark(id);
      }
    }
    const bool incremental = (in_place || borrow) && !graph.arcs.empty();
    // A queued bottom forces a rebuild. Otherwise the slot contains the
    // settled value extended by every increase admitted so far.
    auto& pending = in_place ? trial_ : settled_;
    const auto propagate = [&](std::uint32_t target, std::uint32_t user, Domain value, bool grew) {
      const auto queued = affected_[user / 64] & (std::uint64_t{1} << (user % 64));
      if (incremental) {
        const auto slot = partition.Member(user);
        if (!grew) {
          // A withdrawal overrides all earlier increases in this wave.
          pending.StorePending(slot, {});
        } else if (!queued) {
          const auto before = solution_[target];
          if (before.Saturated() || before == value) return;
          const auto after = before.Join(value);
          if (after == before) return;
          pending.StorePending(slot, after);
        } else {
          const auto before = pending.SeedAt(slot);
          if (before != Domain{} && !before.Saturated()) pending.StorePending(slot, before.Join(value));
        }
      }
      if (!queued) enqueue(user);
    };
    const bool merge = incremental && (same || splice || insert_batch);
    if (separate_seeds && !merge) {
      trial_.VisitSeedChanges(settled_, first_word, [&](std::uint32_t id) {
        if (incremental) {
          const auto next = trial_.SeedAt(id);
          if (solution_[id] == next) return;
          if (next != Domain{} && solution_[id].Saturated() && settled_.SeedAt(id).Join(next) == next)
            return;
        }
        mark(id);
      });
    }
    bool lost_input = false;
    if (splice) {
      if (change.Repair()) {
        // Splice repairs the order before any seed or edge is propagated.
        lost_input = change.removed_target != UINT32_MAX;
      } else if (change.removed_target != UINT32_MAX && !change.redundant) {
        const auto [from, to] = graph.arcs[prefix];
        const auto user = partition.Component(to);
        const auto old = solution_[from];
        // Self loops and bottom contribute no independent support. A
        // replacement into this SCC can also cover the former input, but
        // only from outside: a backedge cannot witness its own old value.
        lost_input = from != to && old != Domain{};
        const auto next = change.added;
        if (lost_input && next.to != UINT32_MAX && partition.Component(next.to) == user &&
            partition.Component(next.from) != user) {
          const auto replacement = solution_[next.from];
          lost_input = replacement.Join(old) != replacement;
        }
      }
      graph.Splice(trial_, change, prefix);
    } else if (batch || same) graph.seeds.swap(trial_.seeds);
    if (merge) {
      // Consume old seeds in ascending ID order before writing pending
      // values for edits. Only the minimum member's retired lane is reused.
      graph.VisitSeedChanges(pending, first_word, [&](std::uint32_t id) {
        const auto next = graph.SeedAt(id);
        const auto before = pending.SeedAt(id);
        propagate(id, partition.Component(id), next, before.Join(next) == next);
      });
      if (splice && change.removed_target != UINT32_MAX) {
        const auto target = change.removed_target;
        invalidate(target);
        if (lost_input) propagate(target, partition.Component(target), {}, false);
      }
      // New incoming identities can extend the settled union immediately.
      // The certified order processes each producer before its consumers.
      // If it narrows, propagation through the new CSR forces a rebuild
      // before the tentative value can escape the target component.
      const auto added = insert_batch ? graph.arcs.size() - size
                                      : std::size_t{splice && change.added.to != UINT32_MAX};
      for (auto i = prefix; i < prefix + added; ++i) {
        const auto [from, to] = graph.arcs[i];
        // A replacement may preserve the old contribution and add more.
        // Notify a shared target once, but still apply its new input.
        if (to == change.removed_target) {
          if (lost_input) continue;
        } else if (i == prefix || graph.arcs[i - 1].to != to) {
          invalidate(to);
        } else if (graph.arcs[i - 1].from == from) {
          continue;  // Preserve the parallel CSR occurrences.
        }
        const auto user = partition.Component(to);
        if (partition.Component(from) != user) propagate(to, user, solution_[from], true);
        else if (change.Repair() && change.first != change.last) {
          // Only the new arc can merge old SCCs with unequal values.
          // Rebuild their union from current seeds and external inputs.
          propagate(to, user, {}, false);
        }
      }
    } else if (incremental) {
      // Mixed batches may have removed a witness in any edited row.
      work.template VisitWords<false>([&](std::size_t i, std::uint64_t bits) {
        for (; bits; bits &= bits - 1)
          pending.StorePending(partition.Member(64 * i + std::countr_zero(bits)), {});
      });
    }
    // Propagation can extend the interval only downward. In a seed-only
    // graph the same bits record changes but never schedule SCC work.
    dirty_limit_ = static_cast<std::uint32_t>(work.limit);
    auto high = graph.arcs.empty() ? std::size_t{0} : work.limit;
    auto remaining = UINT64_MAX;
    while (high > work.first) {
      const auto word = affected_[high - 1] & remaining;
      if (!word) { high = work.Below(high - 1); remaining = UINT64_MAX; continue; }
      const auto bit = static_cast<unsigned>(std::bit_width(word) - 1);
      remaining = (std::uint64_t{1} << bit) - 1;
      const auto start = (high - 1) * 64 + bit;
      const auto component = static_cast<std::uint32_t>(start);
      Domain value = incremental ? pending.SeedAt(partition.Member(component)) : Domain{};
      const auto inside = [&](std::size_t i) {
        return !partition.ranks.empty() && i < graph.Size() &&
               partition.Component(partition.Member(i)) == start;
      };
      const bool rebuild = value == Domain{};
      auto end = start;
      if (rebuild) {
        do {
          const auto id = partition.Member(end++);
          // A removed ingress cannot be replaced by a surviving backedge.
          // Rebuild from current seeds and external witnesses only.
          value = value.Join(graph.SeedAt(id));
          if (value.Saturated()) break;
          const auto stop = graph.End(id, &Row::input);
          for (auto j = graph.rows[id].input; j < stop; ++j) {
            const auto input = graph.predecessors[j];
            if (partition.Component(input) == start) continue;
            value = value.Join(solution_[input]);
            if (value.Saturated()) break;
          }
        } while (!value.Saturated() && inside(end));
        // Every member of an unchanged SCC had the same settled value.
        // Subscription edits have already been reported independently.
        // A repaired partition may have merged formerly unequal members.
        if ((same || change.reuse) && solution_[partition.Member(component)] == value) continue;
      }
      // A saturated rebuild may have stopped before the last member.
      // Like a pending increase it must still publish through the whole SCC.
      const bool known_end = rebuild && !value.Saturated();
      auto i = start;
      do {
        const auto id = partition.Member(i++);
        if (id < old_size && solution_[id] == value) continue;
        const bool grew = !rebuild || (incremental && solution_[id].Join(value) == value);
        const bool changed_class = !equivalent(solution_[id], value);
        solution_[id] = value;
        const auto stop = graph.End(id, &Row::user);
        for (auto j = graph.rows[id].user; j < stop; ++j) {
          const auto target = graph.successors[j];
          // An internal edge needs no second SCC solve, but its consumer
          // can still acquire or lose a dynamic subscription.
          if (changed_class) invalidate(target);
          const auto user = partition.Component(target);
          if (user == start) continue;
          propagate(target, user, value, grew);
        }
      } while (known_end ? i < end : inside(i));
    }
    dirty_first_ = static_cast<std::uint32_t>(work.first);
    if (!in_place) settled_.Publish(trial_, borrow);
    published_ = true;
  }
  template<class Visitor>
  void VisitInputs(std::uint32_t id, Visitor&& visit) const {
    if (settled_.arcs.empty()) return;
    const auto end = settled_.End(id, &Row::input);
    for (auto i = settled_.rows[id].input; i < end; ++i) visit(settled_.predecessors[i]);
  }
  Domain Value(std::size_t id) const {
    return settled_.arcs.empty() ? settled_.SeedAt(static_cast<std::uint32_t>(id)) : solution_[id];
  }
  // Components entered in the solve worklist. An absorbed increase
  // can invalidate a demand expansion without scheduling its consumer.
  bool Recomputed(std::size_t id) const {
    const auto bit = settled_.arcs.empty() ? id : settled_.Component(static_cast<std::uint32_t>(id));
    return !unchanged_ && (affected_[bit / 64] & (std::uint64_t{1} << (bit % 64)));
  }
};
}  // namespace abcd::graph
#endif
