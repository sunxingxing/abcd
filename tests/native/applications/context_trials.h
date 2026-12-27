// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "../quality/contract.h"

namespace application_trials {
using Word = std::uint32_t;
using quality::ContextTrial;

inline void Put(ContextTrial& input, unsigned offset, Word value) {
  for (unsigned i = 0; i < 4; ++i)
    input.memory.at(offset + i) = static_cast<std::uint8_t>(value >> (8 * i));
}

// The fixture layout is the AAPCS64 layout of ledger.h. Compare both the
// returned pointer and the published chain, including a non-head hit.
inline void Ledger(ContextTrial& input, unsigned sample) {
  constexpr unsigned storage = 272, account_size = 24;
  const Word key = 19 + sample;
  const unsigned slot = 8 * ((key * 2654435761u) % 31);
  const unsigned used = sample == 0 ? 0 : sample == 1 ? 1 : 2;
  const bool full = sample == 4;
  input.arguments[1] = key;
  input.pointer_result = true;
  input.relocations = {{248, storage}};
  Put(input, 256, used);
  Put(input, 260, full ? used : 4);
  if (used) input.relocations.push_back({slot, storage});
  Word other = key;
  do { ++other; } while (8 * ((other * 2654435761u) % 31) != slot);
  Put(input, storage, sample == 1 || sample == 5 ? key : other);
  if (used == 2) {
    input.relocations.push_back({storage + 16, storage + account_size});
    do { ++other; } while (8 * ((other * 2654435761u) % 31) != slot);
    Put(input, storage + account_size, sample == 2 ? key : other);
  }
  input.pointer_writes = {slot, storage + used * account_size + 16};
  Put(input, storage + used * account_size + 4, 0xfeedface);
}

inline void Road(ContextTrial& input, unsigned sample) {
  // Two heads and two road entries. Include insertion into a nonempty list,
  // full storage, both invalid endpoints and a zero-duration edge.
  input.relocations = {{0, 32}, {8, 40}};
  Put(input, 16, 2);
  Put(input, 20, sample == 0 ? 0 : 1);
  Put(input, 24, sample == 2 ? 1 : 2);
  Put(input, 32, sample == 0 ? ~0u : 0);
  Put(input, 36, ~0u);
  Put(input, 44, 7);
  Put(input, 52, ~0u);
  input.arguments[1] = sample == 3 ? 2 : 0;
  input.arguments[2] = sample == 4 ? 2 : 1;
  input.trailing = {sample == 5 ? 0u : 17u, 0x80000000u + sample};
}

inline bool VoidQueueOperation(const quality::string& name) {
  return name == "frontier_reset" || name == "swap_positions" || name == "rise" || name == "sink";
}

inline void Queue(ContextTrial& input, unsigned sample) {
  constexpr unsigned items = 32, positions = 64, distances = 96;
  input.relocations = {{0, items}, {8, positions}, {16, distances}};
  const auto& name = input.symbol;
  const unsigned count = sample + 1;
  Put(input, 24, count);
  Put(input, 28, 8);
  for (unsigned city = 0; city < 8; ++city) {
    Put(input, positions + 4 * city, ~0u);
    Put(input, distances + 4 * city, ~0u);
  }
  for (unsigned i = 0; i < count; ++i) {
    const auto city = (i + 3) % 8;
    Put(input, items + 4 * i, city);
    Put(input, positions + 4 * city, i);
    Word distance = 10 + 5 * i;
    if (name == "rise" && i + 1 == count && sample != 2) distance = 1;
    if (name == "sink" && sample != 2) {
      if (!i) distance = 100;
      if (i == 2 && sample % 2) distance = 11;
    }
    Put(input, distances + 4 * city, distance);
  }
  if (name == "improve") {
    input.arguments[1] = sample % 2 ? (count + 2) % 8 : (count + 3) % 8;
    input.arguments[2] = sample == 3 ? 100 : sample == 5 ? 35 : 1;
  } else if (name == "rise") {
    input.arguments[1] = count - 1;
  } else if (name == "precedes" || name == "swap_positions") {
    input.arguments[1] = sample % 2 ? count - 1 : 0;
    input.arguments[2] = sample % 2 ? 0 : count - 1;
  }
}

inline void Append(std::vector<ContextTrial>& trials, const quality::string& name) {
  if (name != "lookup" && name != "connect_road" && !VoidQueueOperation(name) &&
      name != "precedes" && name != "improve" && name != "take_nearest") return;
  for (unsigned sample = 0; sample < 6; ++sample) {
    ContextTrial input{name, {}, true};
    if (name == "lookup") Ledger(input, sample);
    else if (name == "connect_road") Road(input, sample);
    else Queue(input, sample);
    trials.push_back(std::move(input));
  }
}
}  // namespace application_trials
