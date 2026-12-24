// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

#include "abcd/ir/memory_sequence.h"

namespace abcd::ir {
// May-access sets, never a proof of disjointness. A stack-derived address
// can escape and alias an unclassified pointer. Zero bytes means unknown
// width when a set is nonempty.
enum class Storage : std::uint16_t {
  kNone = 0,
  kHeap = 1,
  kModule = 2,
  kGlobal = 4,
  kLexical = 8,
  kEnvironment = 16,
  kArguments = 32,
  kStack = 64,
  kAny = UINT16_MAX
};
constexpr Storage operator|(Storage a, Storage b) {
  return static_cast<Storage>(static_cast<unsigned>(a) |
                              static_cast<unsigned>(b));
}

enum class Ordering : std::uint8_t {
  kPlain,
  kAcquire,
  kRelease,
  kLimitedAcquire,
  kLimitedRelease,
  kAcquireRelease,
  kAcquireRcpc
};

struct MemoryEffect {
  Storage reads = Storage::kNone;
  Storage writes = Storage::kNone;
  MemorySequence sequence;
  Ordering order = Ordering::kPlain;
  bool conditional = false;
  bool atomic_update = false;
  bool exclusive = false;
  // The target execution context determines the effective access privilege.
  bool unprivileged_request = false;
  // Direction within one request. It does not imply multiple fault sites.
  bool highest_address_first = false;

  constexpr bool Reads() const { return reads != Storage::kNone; }
  constexpr bool Writes() const { return writes != Storage::kNone; }
  constexpr bool Accesses() const { return Reads() || Writes(); }
};

struct EffectPhase {
  MemoryEffect memory;
  bool calls = false;
  bool barrier = false;
  bool other = false;
  // Observable address hint without a data transfer or ordering guarantee.
  bool prefetch = false;
  constexpr EffectPhase Describe() const { return *this; }
  constexpr bool Observable() const {
    return memory.Accesses() || calls || barrier || other || prefetch;
  }
};

enum class Completion : std::uint8_t {
  kImpossible,
  kMayThrow,
  kAlwaysThrow,
  kMayFault,
  kAlwaysFault,  // No normal successor or language-level throw implied.
  kUnknown
};

// A projection, never an independent cache. The owner retains precise
// operation identity, exception route, register writes and ordering cause.
template <class Phase>
struct EffectView {
  Phase normal;
  Phase before_abrupt;
  constexpr EffectPhase Normal() const { return normal.Describe(); }
  constexpr EffectPhase BeforeAbrupt() const {
    return before_abrupt.Describe();
  }
  Completion abrupt = Completion::kUnknown;

  // The preceding callbacks completed, but the current one failed. A
  // prefix of memory accesses never certifies register results, a base
  // writeback or even that a conditional store actually wrote anything.
  constexpr std::optional<MemoryStep> FaultAt(unsigned ordinal) const {
    if (abrupt != Completion::kMayFault) return {};
    const auto memory = BeforeAbrupt().memory;
    if (!memory.Accesses()) return {};
    return memory.sequence.At(ordinal);
  }

  constexpr bool Observable() const {
    return abrupt != Completion::kImpossible || normal.Observable() ||
           before_abrupt.Observable();
  }
};
using Effects = EffectView<EffectPhase>;
}  // namespace abcd::ir
