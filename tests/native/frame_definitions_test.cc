// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory_resource>
#include <optional>
#include <source_location>
#include <type_traits>

#include "abcd/graph/unique_phi_origin.h"
#include "frame_definitions.h"

namespace {
using abcd::ir::MemoryRange;
using abcd::native::detail::FrameDefinitions;

static_assert(!std::is_copy_constructible_v<FrameDefinitions>);
static_assert(!std::is_copy_assignable_v<FrameDefinitions>);

void Check(bool value, std::source_location where = std::source_location::current()) {
  if (!value) {
    std::cerr << where.file_name() << ':' << where.line() << '\n';
    std::abort();
  }
}

void CheckOverwrite(std::pmr::memory_resource& resource) {
  FrameDefinitions block(resource);
  Check(!block.Lookup({-16, -8}));
  std::uint32_t writer = 0;
  block.Store({-16, -8}, 1, 0);
  Check(block.Lookup({-16, -8}, &writer) == 1 && writer == 0);
  block.Store({-16, -8}, 1, 12);
  Check(block.Lookup({-16, -8}, &writer) == 1 && writer == 12);
  block.Store({-8, 0}, 1);
  Check(block.Lookup({-16, -8}) == 1);
  Check(block.Lookup({-16, 0}) == 0);  // Equal IDs cannot join adjacent stores.
  Check(block.Lookup({-12, -8}) == 0);
  Check(!block.Lookup({0, 4}));
  block.Store({-16, -12}, 2);
  Check(block.Lookup({-16, -12}) == 2);
  Check(block.Lookup({-12, -8}, &writer) == 0 && writer == UINT32_MAX);
  Check(!block.Lookup({-24, -16}, &writer) && writer == UINT32_MAX);
  Check(block.Lookup({-8, 0}) == 1);
  block.Store({-14, -2}, 0, 21);
  Check(block.Lookup({-14, -2}, &writer) == 0 && writer == 21);
  Check(block.Lookup({-16, -14}, &writer) == 0 && writer == UINT32_MAX);
  Check(block.Lookup({-16, -14}) == 0);
  Check(block.Lookup({-14, -2}) == 0);
  Check(block.Lookup({-2, 0}) == 0);
  Check(!block.Lookup({-20, -16}));
  block.Store({-16, 0}, 3);
  block.Store({-12, -4}, 4);
  Check(block.Lookup({-16, -12}) == 0);
  Check(block.Lookup({-12, -4}) == 4);
  Check(block.Lookup({-4, 0}) == 0);
  block.Store({-16, 0}, 5);
  Check(block.Lookup({-16, 0}) == 5);
}

void CheckBarrier(std::pmr::memory_resource& resource) {
  FrameDefinitions block(resource);
  block.Store({0, 8}, 1);
  block.Barrier();
  Check(block.Lookup({0, 8}) == 0 && block.Lookup({8, 16}) == 0);
  block.Store({0, 8}, 2);
  Check(block.Lookup({0, 8}) == 2);
  block.Store({2, 6}, 3);
  Check(block.Lookup({0, 2}) == 0 && block.Lookup({6, 8}) == 0);
  Check(block.Lookup({2, 6}) == 3);
  block.Barrier();
  Check(block.Lookup({2, 6}) == 0);
}

void CheckPrivateCall(std::pmr::memory_resource& resource) {
  using Limits = std::numeric_limits<MemoryRange::Offset>;
  FrameDefinitions block(resource);
  block.Store({-8, 0}, 1, 11);
  block.Store({0, 8}, 2, 12);
  block.PrivateCall();
  block.PrivateCall();
  std::uint32_t site = 0;
  Check(block.Lookup({-8, 0}, &site) == 0 && site == UINT32_MAX);
  Check(block.Lookup({Limits::min(), -8}) == 0);
  Check(block.Lookup({0, 8}, &site) == 2 && site == 12);
  Check(!block.Lookup({8, 16}, &site) && site == UINT32_MAX);

  // The portion above SP of a straddling value cannot inherit older bytes.
  block.Store({-4, 4}, 3, 13);
  block.PrivateCall();
  Check(block.Lookup({-4, 4}, &site) == 0 && site == UINT32_MAX);
  Check(block.Lookup({0, 4}) == 0 && block.Lookup({4, 8}) == 0);
  block.Store({0, 8}, 4, 14);
  Check(block.Lookup({0, 8}, &site) == 4 && site == 14);
  block.Barrier();
  block.PrivateCall();
  Check(block.Lookup({0, 8}) == 0 && block.Lookup({8, 16}) == 0);
}

void CheckPrivateCallPredecessor(std::pmr::memory_resource& resource) {
  // A call-only block must not be transparent below SP. Use the predecessor
  // only on nullopt, including when the queried interval straddles SP.
  FrameDefinitions prior(resource), current(resource);
  prior.Store({-16, -8}, 1, 21);
  prior.Store({-4, 4}, 2, 22);
  prior.Store({8, 16}, 3, 23);
  current.PrivateCall();
  std::uint32_t site = 0;
  auto reaching = [&](MemoryRange range) {
    auto found = current.Lookup(range, &site);
    return found ? found : prior.Lookup(range, &site);
  };
  Check(reaching({-16, -8}) == 0 && site == UINT32_MAX);
  Check(reaching({-4, 4}) == 0 && site == UINT32_MAX);
  Check(reaching({8, 16}) == 3 && site == 23);
  current.Store({-16, -8}, 4, 24);
  Check(reaching({-16, -8}) == 4 && site == 24);
  current.PrivateCall();
  Check(reaching({-16, -8}) == 0 && site == UINT32_MAX);
  Check(reaching({8, 16}) == 3 && site == 23);
}

void CheckBounds(std::pmr::memory_resource& resource) {
  using Limits = std::numeric_limits<MemoryRange::Offset>;
  constexpr MemoryRange entire{Limits::min(), Limits::max()};
  static_assert(!entire.OverlappingBases({-1, 1}));
  static_assert(!entire.OverlappingBases({0, 2}));
  static_assert(!entire.OverlappingBases({1, 1}));
  for (int begin = -12; begin <= 12; ++begin) {
    for (int width = 1; width <= 16; ++width) {
      const auto bases = MemoryRange{-16, -8}.OverlappingBases({begin, begin + width});
      Check(bases.has_value());
      for (int delta = -48; delta <= 24; ++delta) {
        const bool overlaps = delta + begin < -8 && delta + begin + width > -16;
        Check(bases->Contains({delta, delta + 1}) == overlaps);
      }
    }
  }
  FrameDefinitions block(resource);
  Check(block.Lookup({1, 1}) == 0 && block.Lookup({2, 1}) == 0);
  Check(!block.Lookup(entire));
  block.Store(entire, UINT32_MAX);
  Check(block.Lookup(entire) == UINT32_MAX);
  block.Store({-1, 1}, 9);
  Check(block.Lookup({Limits::min(), -1}) == 0);
  Check(block.Lookup({1, Limits::max()}) == 0);
  Check(block.Lookup({-1, 1}) == 9);
  block.Store({0, 0}, 10);
  Check(block.Lookup({-1, 1}) == 0);
  block.Store({1, 2}, 11);
  block.Store({2, 1}, 12);
  Check(block.Lookup({1, 2}) == 0);
}

struct StoreEvent {
  MemoryRange range;
  std::uint32_t definition;
};

// Independent oracle: the most recent write touching any queried byte
// must itself supply the exact interval. No interval splitting is needed.
std::optional<std::uint32_t> Expected(const std::array<StoreEvent, 3>& history,
                                      MemoryRange query) {
  for (auto it = history.rbegin(); it != history.rend(); ++it) {
    if (it->range.end <= query.begin || query.end <= it->range.begin) continue;
    if (it->range.begin == query.begin && it->range.end == query.end)
      return it->definition;
    return 0;
  }
  return std::nullopt;
}

void CheckOverlaps(std::pmr::memory_resource& resource) {
  std::array<MemoryRange, 15> ranges{};
  unsigned count = 0;
  for (int begin = -2; begin < 3; ++begin)
    for (int end = begin + 1; end <= 3; ++end)
      ranges[count++] = {begin, end};
  for (auto first : ranges) {
    for (auto second : ranges) {
      for (auto third : ranges) {
        const std::array<StoreEvent, 3> history{{{first, 1}, {second, 0}, {third, 2}}};
        FrameDefinitions block(resource);
        for (auto event : history) block.Store(event.range, event.definition);
        for (auto query : ranges) Check(block.Lookup(query) == Expected(history, query));
      }
    }
  }
}
void CheckPhiOrigins() {
  using abcd::ir::PhiOrigin;
  using abcd::ir::PhiRow;
  // No arena allocation for an absent, unknown or concrete leaf. A
  // cyclic unary dependency must still enter the component solver.
  constexpr std::array<PhiRow, 4> leaves{{{}, {0, 1}, {1, 1}, {2, 1}}};
  constexpr std::array<PhiOrigin, 3> sources{{{}, {0}, {17}}};
  abcd::graph::PhiOriginSearch direct(abcd::graph::PhiOriginTable{leaves, sources},
                                      std::pmr::null_memory_resource());
  for (auto id : {0u, 1u, 2u, 3u, 2u})
    Check(direct({UINT32_MAX, id}) == (id < 2 ? UINT32_MAX : id == 2 ? 0u : 17u));
  constexpr std::array<PhiRow, 4> unary{{{0, 1}, {1, 1}, {2, 1}, {3, 1}}};
  constexpr std::array<PhiOrigin, 4> chain{{{UINT32_MAX, 1}, {UINT32_MAX, 0}, {UINT32_MAX, 3}, {17}}};
  abcd::graph::UniquePhiOrigin linked(unary, chain);
  for (auto id : {3u, 1u, 2u, 0u, 3u})
    Check(linked({UINT32_MAX, id}) == (id < 2 ? UINT32_MAX : 17u));
  // The first two definitions settle the negative proof. Do not follow
  // the remaining edges, even when one would close a cycle through us.
  struct ObservedTable : abcd::graph::PhiOriginTable {
    unsigned& visits;
    PhiOrigin Input(std::uint32_t id) const {
      ++visits;
      return inputs[id];
    }
  };
  constexpr std::array<PhiRow, 3> conflict{{{0, 4}, {4, 1}, {5, 1}}};
  constexpr std::array<PhiOrigin, 6> edges{{
      {0}, {17}, {UINT32_MAX, 1}, {UINT32_MAX, 2}, {UINT32_MAX, 0}, {21}}};
  unsigned visits = 0;
  abcd::graph::PhiOriginSearch lazy(ObservedTable{{conflict, edges}, visits});
  Check(lazy({UINT32_MAX, 0}) == UINT32_MAX && visits == 2);
  Check(lazy({UINT32_MAX, 0}) == UINT32_MAX && visits == 2);
  Check(lazy({UINT32_MAX, 2}) == 21 && visits == 3);
  Check(lazy({UINT32_MAX, 1}) == UINT32_MAX && visits == 4);
  // Only identity cycles may publish a single origin for all members.
  // Exercise both root orders, a self edge, a transformed leaf and a
  // transformed input that agrees with a separate terminal.
  struct TranslatedTable : abcd::graph::PhiOriginTable {
    bool Transforms(std::uint32_t id) const { return id % 2 == 0; }
    std::uint32_t Transform(std::uint32_t, std::uint32_t value) const { return value + 1; }
  };
  constexpr std::array<PhiRow, 7> translated{{{0, 1}, {1, 2}, {3, 1}, {4, 2}, {6, 2}, {8, 2}, {10, 1}}};
  constexpr std::array<PhiOrigin, 11> arguments{{
      {16}, {17}, {UINT32_MAX, 0}, {UINT32_MAX, 3}, {16}, {UINT32_MAX, 2},
      {UINT32_MAX, 4}, {16}, {UINT32_MAX, 5}, {UINT32_MAX, 1}, {UINT32_MAX, 5}}};
  for (auto first : {2u, 3u}) {
    abcd::graph::PhiOriginSearch translated_search(TranslatedTable{{translated, arguments}});
    Check(translated_search({UINT32_MAX, 0}) == 17);
    Check(translated_search({UINT32_MAX, first}) == UINT32_MAX);
    Check(translated_search({UINT32_MAX, 5 - first}) == UINT32_MAX);
    Check(translated_search({UINT32_MAX, 4}) == UINT32_MAX);
    Check(translated_search({UINT32_MAX, 6}) == 18);
    Check(translated_search({UINT32_MAX, 5}) == 17);
  }
  constexpr std::array<PhiRow, 3> rows{{{0, 2}, {2, 2}, {4, 2}}};
  constexpr std::array<PhiOrigin, 6> operands{{
      {0}, {17}, {}, {UINT32_MAX, 0}, {UINT32_MAX, 1}, {UINT32_MAX, 2}}};
  // Exhaust every pair of incoming edges at three Phis. The independent
  // oracle computes transitive reachability, including ungrounded cycles.
  for (unsigned code = 0; code < 46656; ++code) {
    std::array<PhiOrigin, 6> inputs;
    std::array<unsigned, 3> reachable{8, 16, 32};
    unsigned digits = code;
    for (unsigned i = 0; i < inputs.size(); ++i) {
      const auto operand = digits % operands.size();
      digits /= operands.size();
      inputs[i] = operands[operand];
      reachable[i / 2] |= 1u << operand;
    }
    for (unsigned mid = 0; mid < rows.size(); ++mid)
      for (auto& set : reachable)
        if (set & (8u << mid)) set |= reachable[mid];
    for (unsigned first = 0; first < rows.size(); ++first) {
      abcd::graph::UniquePhiOrigin unique(rows, inputs);
      for (unsigned offset = 0; offset < rows.size(); ++offset) {
        const auto id = (first + offset) % 3;
        const auto set = reachable[id];
        auto expected = (set & 7) == 1 ? 0u : (set & 7) == 2 ? 17u : UINT32_MAX;
        for (unsigned dep = 0; dep < rows.size(); ++dep)
          if ((set & (8u << dep)) && !(reachable[dep] & 7)) expected = UINT32_MAX;
        Check(unique({UINT32_MAX, id}) == expected);
      }
    }
  }
}

}  // namespace

int main() {
  CheckPhiOrigins();
  std::pmr::unsynchronized_pool_resource resource;
  CheckOverwrite(resource);
  CheckBarrier(resource);
  CheckPrivateCall(resource);
  CheckPrivateCallPredecessor(resource);
  CheckBounds(resource);
  CheckOverlaps(resource);
}
