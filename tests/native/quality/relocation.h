// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "contract.h"

#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <utility>

#include "cli_fixture.h"

namespace quality::relocation {
inline constexpr std::size_t pointer_bytes = sizeof(std::uint64_t);
static_assert(record_size == pointer_bytes + std::tuple_size_v<decltype(Trial::memory)>);

// A target is a byte position, not an inferred access width. The source
// trial owns the bounds and alignment of operations through each pointer.
inline void Validate(const Trial& trial) {
  for (auto offset : trial.buffer_offsets)
    if (offset && (!trial.pointer || *offset >= trial.memory.size()))
      throw std::invalid_argument(trial.symbol + ": invalid buffer argument");
  if (trial.relocations.empty()) return;
  if (!trial.pointer) throw std::invalid_argument(trial.symbol + ": relocation without a buffer argument");
  unsigned occupied = 0;
  for (const auto& [slot, target] : trial.relocations) {
    if (slot % pointer_bytes || slot > trial.memory.size() - pointer_bytes)
      throw std::invalid_argument(trial.symbol + ": invalid pointer slot " + std::to_string(slot));
    if (target >= trial.memory.size())
      throw std::invalid_argument(trial.symbol + ": invalid pointer target " + std::to_string(target));
    // Aligned, fixed-size slots can overlap only at the same start.
    const unsigned bit = 1u << (slot / pointer_bytes);
    if (occupied & bit)
      throw std::invalid_argument(trial.symbol + ": duplicate pointer slot " + std::to_string(slot));
    occupied |= bit;
  }
}

inline auto HostMemory(const Trial& trial, std::uint64_t base) {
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
inline Execution HostResult(std::span<const Trial* const> trials, string records, std::uint64_t base) {
  if (records.size() % record_size || records.size() / record_size != trials.size())
    return {true, false, {}, "execute: incomplete host records"};
  for (std::size_t row = 0; row < trials.size(); ++row) {
    const auto& trial = *trials[row];
    if (trial.relocations.empty()) continue;
    Validate(trial);
    auto* buffer = records.data() + row * record_size + pointer_bytes;
    for (const auto& [slot, target] : trial.relocations) {
      std::uint64_t observed = 0;
      for (unsigned i = 0; i < pointer_bytes; ++i)
        observed |= std::uint64_t(static_cast<unsigned char>(buffer[slot + i])) << (8 * i);
      if (observed < base || observed - base != target)
        return {true, false, {}, "execute: " + trial.symbol + " trial " + std::to_string(row) +
            " changed pointer slot " + std::to_string(slot) + " expected base " + std::to_string(base) +
            " + " + std::to_string(target) + " observed " + std::to_string(observed)};
    }
    for (const auto& item : trial.relocations)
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
}
}  // namespace quality::relocation
