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

// Restartable, dynamically sized operations. On a fault both memory and
// progress registers can already have changed. There is no fixed ordinal
// for that prefix. Read and write policies can differ within one copy.
struct BulkTransfer {
  enum class Action : std::uint8_t { kNone, kForwardCopy, kMove, kFill, kTaggedFill };
  enum class Stage : std::uint8_t { kPrologue, kMain, kEpilogue };
  Action action = Action::kNone;
  Stage stage = Stage::kPrologue;
  bool read_unprivileged : 1 = false;
  bool write_unprivileged : 1 = false;
  bool read_non_temporal : 1 = false;
  bool write_non_temporal : 1 = false;
  constexpr bool Copies() const {
    return action == Action::kForwardCopy || action == Action::kMove;
  }
};

enum class WriteCheck : std::uint8_t { kNone, kRestricted, kSoftRestricted };

// A tag-only footprint names the granules, not their payload bytes.
enum class AllocationTags : std::uint8_t { kNone, kOnly, kWithData };

// May-access only. Neither direction implies an executed request or commit.
struct AccessDirections {
  bool reads, writes;
};

struct MemoryEffect {
  Storage reads = Storage::kNone;
  Storage writes = Storage::kNone;
  MemorySequence sequence;
  Ordering order = Ordering::kPlain;
  bool conditional : 1 = false;
  bool atomic_update : 1 = false;
  bool exclusive : 1 = false;
  // The target execution context determines the effective access privilege.
  bool unprivileged_request : 1 = false;
  // Direction within one request. It does not imply multiple fault sites.
  bool highest_address_first : 1 = false;
  WriteCheck write_check : 2 = WriteCheck::kNone;
  bool authenticated_address : 1 = false;
  BulkTransfer bulk{};
  AllocationTags tags = AllocationTags::kNone;
  // A single atomic payload transfer, distinct from a read-modify-write.
  bool atomic_transfer : 1 = false;
  bool guarded_stack : 1 = false;
  constexpr bool WritesData() const {
    return Writes() && tags != AllocationTags::kOnly;
  }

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
  // A checked query of target state, not a data-memory access or a call.
  bool reads_execution_state = false;
  constexpr EffectPhase Describe() const { return *this; }
  constexpr bool Observable() const {
    return memory.Accesses() || calls || barrier || other || prefetch || reads_execution_state;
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
