// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "contract.h"

#include <array>
#include <cstdint>
#include <stdexcept>

namespace quality::pointee_examples {

// Use buffer offsets throughout. The guest and host install different
// addresses in these slots and restore their sentinel bytes after the call.
inline void Prepare(const Example& example, Trial& trial, unsigned i) {
  if (!example.PointeeProbe() || !trial.pointer || !trial.relocations.empty())
    throw std::invalid_argument("invalid pointee trial");

  if (example.symbol == "q67") return;  // Direct leaf with no pointer slot.
  if (example.symbol == "q61" || example.symbol == "q64" || example.symbol == "q68" ||
      example.symbol == "q70" || example.symbol == "q71") {
    trial.relocations = {{8, 16 + 8 * (i % 5)}};
  } else if (example.symbol == "q62") {
    // Include both signed extremes and the two sides of zero. Leave the
    // adjacent elements untouched so an incorrect scale remains visible.
    constexpr std::array<std::uint16_t, 8> values{
        0, 1, 0x7fff, 0x8000, 0x8001, 0xffff, 0xfffe, 2};
    const unsigned index = i % 8;
    const unsigned samples = 24 + 8 * (i % 4);
    trial.relocations = {{0, samples}};
    trial.arguments[1] = index;
    trial.memory.at(samples + 2 * index) = static_cast<std::uint8_t>(values[index]);
    trial.memory.at(samples + 2 * index + 1) = static_cast<std::uint8_t>(values[index] >> 8);
  } else if (example.symbol == "q63") {
    // The link may precede or follow the packet. Its slot is relative
    // to the window, even when the packet is at a lower address.
    const unsigned link = (i & 1u) ? 40 : 16;
    trial.relocations = {{0, link}, {link + 8, (i & 1u) ? 16u : 48u}};
  } else if (example.symbol == "q65") {
    // Exercise both indices at each base, including the last complete
    // packet in the window when the two-element array starts at byte 32.
    trial.relocations = {{8, 16 + 8 * ((i / 2) % 3)}};
    trial.arguments[1] = i & 1u;
  } else if (example.symbol == "q66" || example.symbol == "q69") {
    const unsigned low = (i & 2u) ? 32 : 24;
    trial.relocations = {{0, (i & 1u) ? 48u : low}, {16, (i & 1u) ? low : 48u}};
  } else {
    throw std::invalid_argument("unknown pointee example");
  }
}

// Interpret the source's little-endian object representation without
// forming host pointers, consulting recovered layouts or decoding ARM64.
inline std::uint64_t Oracle(const Example& example, Trial& copy) {
  auto target = [&](unsigned slot) {
    for (const auto& relocation : copy.relocations)
      if (relocation.slot == slot) return relocation.target;
    throw std::invalid_argument("missing pointee relocation");
  };
  auto read = [&](unsigned offset, unsigned bytes) {
    std::uint64_t value = 0;
    for (unsigned j = 0; j < bytes; ++j)
      value |= std::uint64_t{copy.memory.at(offset + j)} << (8 * j);
    return value;
  };
  auto write = [&](unsigned offset, unsigned bytes, std::uint64_t value) {
    for (unsigned j = 0; j < bytes; ++j)
      copy.memory.at(offset + j) = static_cast<std::uint8_t>(value >> (8 * j));
  };

  const auto argument = static_cast<std::uint32_t>(copy.arguments[1]);
  if (example.symbol == "q62") {
    if (argument >= 8) throw std::out_of_range("short array index");
    const auto bits = read(target(0) + 2 * argument, 2);
    return (bits ^ 0x8000u) - 0x8000u;
  }
  if (example.symbol == "q63") {
    const auto packet = target(target(0) + 8);
    return read(packet + 8, 8) ^ read(packet, 4);
  }
  if (example.symbol == "q67") return read(8, 8) + argument;
  if (example.symbol == "q66" || example.symbol == "q69")
    return read(target(16) + 8, 8) + read(target(0), 4);

  const auto base = target(8);
  if (example.symbol == "q68" || example.symbol == "q70" || example.symbol == "q71") {
    const auto code = example.symbol == "q71" ? read(base + 9, 1) : read(base, 4);
    return (read(base + 8, 8) + code) ^ (example.symbol == "q70" ? 3u : 0u);
  }
  if (example.symbol == "q65") {
    if (argument >= 2) throw std::out_of_range("packet array index");
    const auto packet = base + 16 * argument;
    return read(packet + 8, 8) - read(packet, 4);
  }
  if (example.symbol == "q64") {
    const auto code = read(base, 4) + argument;
    const auto total = read(base + 8, 8) ^ copy.arguments[2];
    write(base, 4, code);
    write(base + 8, 8, total);
  } else if (example.symbol != "q61") {
    throw std::invalid_argument("unknown pointee example");
  }
  return read(base + 8, 8) + read(base, 4);
}
}  // namespace quality::pointee_examples
