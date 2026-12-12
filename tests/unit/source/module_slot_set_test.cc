// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/module_slot_set.h"
#include "analysis/ssa_fixture.h"

#include <limits>
#include <thread>

int main() {
  using namespace abcd;
  using source::ModuleSlotSet;
  constexpr auto kMaximumSlot = std::numeric_limits<decltype(analysis::ModuleSlot::value)>::max();
  constexpr std::size_t kStorageBytes = 8'000'000;
  for (const auto count : {1U, 200U, 201U, 400U, 800U}) {
    ModuleSlotSet slots;
    std::vector<ModuleSlotSet> prefixes;
    for (std::uint32_t i = 0; i < count; ++i) {
      prefixes.push_back(slots);
      slots = slots.With({static_cast<std::uint16_t>(i)});
    }
    for (std::uint32_t i = 0; i < count; ++i) {
      test::Check(slots.Contains({static_cast<std::uint16_t>(i)}));
      test::Check(!prefixes[i].Contains({static_cast<std::uint16_t>(i)}));
      if (i) test::Check(prefixes[i].Contains({static_cast<std::uint16_t>(i - 1)}));
    }
    test::Check(!slots.Contains({kMaximumSlot}));
    test::Check(slots.With({0}).Same(slots));
    const auto sparse = slots.With({kMaximumSlot});
    test::Check(sparse.Contains({kMaximumSlot}) && sparse.Contains({0}) && !sparse.Same(slots));
  }
  const auto base = ModuleSlotSet{}.With({kMaximumSlot});
  std::array<ModuleSlotSet, 2> results;
  const auto run = [&](unsigned branch) {
    auto slots = base;
    for (std::uint16_t i = 0; i < 400; ++i)
      slots = slots.With({static_cast<std::uint16_t>(2 * i + branch)});
    results[branch] = std::move(slots);
  };
  std::thread zero(run, 0), one(run, 1);
  zero.join(); one.join();
  for (std::uint16_t i = 0; i < 800; ++i) {
    test::Check(results[i % 2].Contains({i}));
    test::Check(!results[1 - i % 2].Contains({i}));
  }
  test::Check(base.Contains({kMaximumSlot}) && !base.Contains({0}));
}
