// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/coroutine_try_index.h"

#include <cstdlib>
#include <random>

namespace {
using namespace abcd;
using namespace abcd::source;
void Check(bool ok) { if (!ok) std::abort(); }

void Slots(std::uint32_t n) {
  std::mt19937 rng(37);
  std::vector<abc::TryRegion> regions;
  for (std::uint32_t i = 0; i < n; ++i) {
    const abc::CodeOffset start{static_cast<std::uint32_t>(rng() % (n + 1))};
    regions.push_back({start, static_cast<std::uint32_t>(rng() % (n + 1)), i, 1});
  }
  regions.push_back({{UINT32_MAX - 1}, 4, n, 1});
  ResumeSlotRegions index(regions);
  std::vector<unsigned> expected(regions.size()), seen(regions.size());
  const auto visit = [&](abc::CodeOffset pc, unsigned bits) {
    std::size_t next = 0;
    index.Visit(pc, bits, [&](const auto& r) {
      Check(r.first_handler >= next);
      next = r.first_handler + 1;
      seen[r.first_handler] |= bits | 4;
    });
    for (const auto& r : regions)
      if (pc >= r.offset && pc.value - r.offset.value < r.length) expected[r.first_handler] |= bits | 4;
    Check(seen == expected);
  };
  visit({UINT32_MAX}, 0);
  visit({UINT32_MAX}, 1);
  visit({UINT32_MAX}, 2);
  for (std::uint32_t i = 0; i < 2 * n; ++i)
    visit({static_cast<std::uint32_t>(rng() % (2 * n))}, rng() % 4);
}

void Entries(std::uint32_t n) {
  abc::MethodBody body;
  body.instructions.resize(4 * n + 1);
  auto& code = body.instructions;
  for (std::uint32_t i = 0; i < code.size(); ++i) code[i].offset = {i * 2};
  for (std::uint32_t i = 0; i < n; ++i) {
    const auto first = 4 * i;
    body.tries.push_back({code[first].offset, 0, i, 1});
    body.handlers.push_back({{}, code[first + 1].offset, 0});
    code[first].branch_target = code[first + 4].offset;
    code[first + 2].branch_target = code[first + 1].offset;
    code[first + 3].branch_target = code[first].offset;
  }
  const auto check = [&] {
    EmptyTryEntries entries(body);
    for (std::uint32_t i = 0; i < n; ++i) {
      const auto b = 4 * i, past = b + 4;
      const auto inside = [&](auto x) { return code[b].offset < x && x < code[past].offset; };
      bool entered = false;
      for (std::size_t j = 0; j < code.size(); ++j)
        if ((j < b || j >= past) && code[j].branch_target && inside(*code[j].branch_target)) entered = true;
      for (std::size_t j = 0; j < body.tries.size(); ++j)
        if (j != i && inside(body.handlers[body.tries[j].first_handler].offset)) entered = true;
      Check(entries.Entered(code[b].offset, code[past].offset, b, past) == entered);
    }
  };
  check();
  body.tries.push_back(body.tries.front());  // A second owner of the same handler.
  code.back().branch_target = abc::CodeOffset{9};  // Interior PC between instruction starts.
  code[2].branch_target = code[9].offset;  // Even a later deletion cannot erase this entry.
  check();
}

void Overlaps() {
  constexpr std::uint32_t n = 16384;
  std::vector<abc::TryRegion> regions(n, {{0}, n, 0, 1});
  ResumeSlotRegions index(regions);
  std::size_t visits = 0;
  for (std::uint32_t pc = 0; pc < n; ++pc)
    index.Visit({pc}, pc % 2 ? 1 : 2, [&](const auto&) { ++visits; });
  Check(visits == 2 * n);
}
}  // namespace

int main() {
  Slots(0);
  for (auto n : {200u, 201u, 400u, 800u, 1600u}) {
    Slots(n);
    Entries(n);
  }
  Overlaps();
}
