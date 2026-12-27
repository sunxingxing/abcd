// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "contract.h"

#include <array>
#include <algorithm>
#include <bitset>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>

#include "cli_fixture.h"

namespace quality::relocation {
inline constexpr std::size_t pointer_bytes = sizeof(std::uint64_t);
static_assert(record_size == pointer_bytes + std::tuple_size_v<decltype(Trial::memory)>);

// A target is a byte position, not an inferred access width. The source
// trial owns the bounds and alignment of operations through each pointer.
inline void Validate(const auto& trial) {
  for (auto offset : trial.buffer_offsets)
    if (offset && (!trial.pointer || *offset >= trial.memory.size()))
      throw std::invalid_argument(trial.symbol + ": invalid buffer argument");
  if (trial.relocations.empty() && trial.pointer_writes.empty() && !trial.pointer_result) return;
  if (!trial.pointer) throw std::invalid_argument(trial.symbol + ": relocation without a buffer argument");
  std::bitset<std::tuple_size_v<decltype(trial.memory)> / pointer_bytes> occupied;
  auto claim = [&](unsigned slot) {
    if (slot % pointer_bytes || slot > trial.memory.size() - pointer_bytes ||
        occupied.test(slot / pointer_bytes))
      throw std::invalid_argument(trial.symbol + ": invalid or duplicate pointer slot " + std::to_string(slot));
    occupied.set(slot / pointer_bytes);
  };
  for (auto slot : trial.pointer_writes) claim(slot);
  occupied.reset();
  for (const auto& [slot, target] : trial.relocations) {
    claim(slot);
    if (target >= trial.memory.size())
      throw std::invalid_argument(trial.symbol + ": invalid pointer target " + std::to_string(target));
  }
}

inline auto HostMemory(const auto& trial, std::uint64_t base) {
  Validate(trial);
  auto memory = trial.memory;
  for (const auto& [slot, target] : trial.relocations) {
    if (base > std::numeric_limits<std::uint64_t>::max() - target)
      throw std::invalid_argument(trial.symbol + ": pointer target overflow");
    const auto address = base + target;
    for (unsigned i = 0; i < pointer_bytes; ++i)
      memory[slot + i] = static_cast<std::uint8_t>(address >> (8 * i));
  }
  return memory;
}

// Check raw host output per translation. Never retry a successful process
// to mask a bad pointer, and never discard the other translations' records.
inline Execution HostResult(const auto& trials, string records, std::uint64_t base) {
  constexpr auto record_size = std::remove_cvref_t<decltype(*trials.front())>::record_bytes;
  if (records.size() % record_size || records.size() / record_size != trials.size())
    return {true, false, {}, "execute: incomplete host records"};
  for (std::size_t row = 0; row < trials.size(); ++row) {
    const auto& trial = *trials[row];
    Validate(trial);
    auto* buffer = records.data() + row * record_size + pointer_bytes;
    auto normalize = [&](char* bytes) {
      std::uint64_t address = 0;
      for (unsigned i = 0; i < pointer_bytes; ++i)
        address |= std::uint64_t(static_cast<unsigned char>(bytes[i])) << (8 * i);
      if (!address) return true;
      if (address < base || address - base >= trial.memory.size()) return false;
      for (unsigned i = 0; i < pointer_bytes; ++i)
        bytes[i] = static_cast<char>((address - base + 1) >> (8 * i));
      return true;
    };
    if (trial.pointer_result && !normalize(buffer - pointer_bytes))
      return {true, false, {}, "invalid returned pointer"};
    for (auto slot : trial.pointer_writes)
      if (!normalize(buffer + slot)) return {true, false, {}, "invalid stored pointer"};
    for (const auto& [slot, target] : trial.relocations) {
      if (std::ranges::find(trial.pointer_writes, slot) != trial.pointer_writes.end()) continue;
      std::uint64_t observed = 0;
      for (unsigned i = 0; i < pointer_bytes; ++i)
        observed |= std::uint64_t(static_cast<unsigned char>(buffer[slot + i])) << (8 * i);
      if (observed < base || observed - base != target)
        return {true, false, {}, "execute: " + trial.symbol + " trial " + std::to_string(row) +
            " changed pointer slot " + std::to_string(slot) + " expected base " + std::to_string(base) +
            " + " + std::to_string(target) + " observed " + std::to_string(observed)};
    }
    for (const auto& item : trial.relocations)
      if (std::ranges::find(trial.pointer_writes, item.slot) == trial.pointer_writes.end())
        std::memcpy(buffer + item.slot, trial.memory.data() + item.slot, pointer_bytes);
  }
  return {true, true, std::move(records), {}};
}

inline void Check() {
  using cli_fixture::Require;
  constexpr std::uint64_t base = 0x01020304050607f0ull;
  Trial plain;
  plain.symbol = "probe";
  plain.memory.fill(0xa5);
  Require(HostMemory(plain, base) == plain.memory, "changed unrelocated input");
  Trial trial = plain;
  trial.pointer = true;
  for (std::size_t i = 0; i < trial.memory.size(); ++i)
    trial.memory[i] = static_cast<std::uint8_t>(0x80 + i);
  const auto original = trial.memory;
  // Unordered slots, a shared object, a second hop, and both target bounds.
  trial.relocations = {{56, 16}, {16, 63}, {0, 16}, {8, 0}};
  auto expected = original;
  auto put = [&](unsigned slot, std::array<std::uint8_t, 8> bytes) {
    std::memcpy(expected.data() + slot, bytes.data(), bytes.size());
  };
  put(0, {0x00, 8, 6, 5, 4, 3, 2, 1});
  put(8, {0xf0, 7, 6, 5, 4, 3, 2, 1});
  put(16, {0x2f, 8, 6, 5, 4, 3, 2, 1});
  put(56, {0x00, 8, 6, 5, 4, 3, 2, 1});
  Require(HostMemory(trial, base) == expected && trial.memory == original, "incorrect host pointer encoding");

  const std::array<const Trial*, 2> rows{&plain, &trial};
  string records(record_size * 2, 'R');
  const auto start = record_size + pointer_bytes;
  std::memcpy(records.data() + start, expected.data(), expected.size());
  auto normalized = records;
  std::memcpy(normalized.data() + start, original.data(), original.size());
  records[start + 48] = normalized[start + 48] = 'W';
  const auto result = HostResult(rows, records, base);
  Require(result.compiled && result.ran && result.records == normalized, "incorrect pointer restoration");
  Require(!HostResult(rows, records.substr(1), base).ran, "accepted a truncated host record");
  for (const auto& item : trial.relocations) {
    for (unsigned i = 0; i < pointer_bytes; ++i) {
      auto changed = records;
      changed[start + item.slot + i] ^= 1;
      const auto failure = HostResult(rows, std::move(changed), base);
      Require(failure.compiled && !failure.ran && failure.records.empty() &&
              failure.error.find("probe trial 1 changed pointer slot " + std::to_string(item.slot)) != string::npos,
              "missed or misattributed a changed pointer");
    }
  }
  auto rejected = [&](std::vector<Relocation> items, bool pointer, std::uint64_t address) {
    Trial invalid = plain;
    invalid.pointer = pointer;
    invalid.relocations = std::move(items);
    try {
      HostMemory(invalid, address);
      return false;
    } catch (const std::invalid_argument&) {
      return true;
    }
  };
  Require(rejected({{0, 8}}, false, base) && rejected({{1, 8}}, true, base) &&
          rejected({{64, 0}}, true, base) && rejected({{0, 64}}, true, base) &&
          rejected({{8, 16}, {0, 16}, {8, 24}}, true, base) &&
          rejected({{0, 1}}, true, std::numeric_limits<std::uint64_t>::max()),
          "invalid relocation accepted");

  // A high slot must not collide with a low slot in the validation mask.
  // Normalization must keep null distinct from a pointer to offset zero.
  ContextTrial graph{"graph", {}, true};
  graph.relocations = {{0, 32}, {256, 64}};
  graph.pointer_writes = {256};
  graph.pointer_result = true;
  const std::array<const ContextTrial*, 1> inputs{&graph};
  string raw(ContextTrial::record_bytes, '\0');
  const auto initial = HostMemory(graph, base);
  std::memcpy(raw.data() + pointer_bytes, initial.data(), initial.size());
  auto address = [&](unsigned offset, std::uint64_t value) {
    for (unsigned i = 0; i < pointer_bytes; ++i)
      raw.at(offset + i) = static_cast<char>(value >> (8 * i));
  };
  address(0, base);
  address(pointer_bytes + 256, base + graph.memory.size() - 1);
  const auto normalized_graph = HostResult(inputs, raw, base);
  string expected_graph(ContextTrial::record_bytes, '\0');
  expected_graph[0] = 1;
  expected_graph[pointer_bytes + 256] = static_cast<char>(graph.memory.size());
  expected_graph[pointer_bytes + 257] = static_cast<char>(graph.memory.size() >> 8);
  Require(normalized_graph.ran && normalized_graph.records == expected_graph,
          "lost modified pointer or returned offset zero");
  address(0, base - 1);
  Require(!HostResult(inputs, raw, base).ran, "accepted a pointer below the object");
  address(0, 0);
  address(pointer_bytes + 256, base + graph.memory.size());
  Require(!HostResult(inputs, raw, base).ran, "accepted a pointer beyond the object");
  address(pointer_bytes + 256, 0);
  const auto nulls = HostResult(inputs, raw, base);
  Require(nulls.ran && nulls.records == string(ContextTrial::record_bytes, '\0'),
          "null result or null store changed");
  for (auto slots : {std::vector<unsigned>{256, 256}, {257}, {384}}) {
    graph.pointer_writes = slots;
    try {
      Validate(graph);
      Require(false, "invalid mutable pointer slot accepted");
    } catch (const std::invalid_argument&) {}
  }
}
}  // namespace quality::relocation
