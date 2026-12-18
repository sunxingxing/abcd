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
  // Insert in non-monotone order, splitting above and below existing branches.
  ModuleSlotSet sparse_pages;
  constexpr std::array<std::uint16_t, 10> keys{63, 64, 32768, 65535, 128, 0, 32767, 127, 32769, 1};
  for (const auto key : keys) {
    const auto previous = sparse_pages;
    sparse_pages = previous.With({key});
    test::Check(!previous.Contains({key}) && sparse_pages.With({key}).Same(sparse_pages));
  }
  for (unsigned i = 0; i <= kMaximumSlot; ++i) {
    bool expected = false;
    for (const auto key : keys) expected |= key == i;
    test::Check(sparse_pages.Contains({static_cast<std::uint16_t>(i)}) == expected);
  }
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
