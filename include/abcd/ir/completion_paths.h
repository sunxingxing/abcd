// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/ir/effects.h"

namespace abcd::ir {
// Static successors in the projected execution domain. A possible normal
// edge is not a termination guarantee. The absence of a handler is not a
// no-throw proof. Unknown includes both exceptional domains.
struct CompletionPaths {
  bool normal, language_throw, machine_fault;
};

constexpr CompletionPaths PathsFor(Completion completion) {
  switch (completion) {
    case Completion::kImpossible: return {true, false, false};
    case Completion::kMayThrow: return {true, true, false};
    case Completion::kAlwaysThrow: return {false, true, false};
    case Completion::kMayFault: return {true, false, true};
    case Completion::kAlwaysFault: return {false, false, true};
    case Completion::kUnknown: break;
  }
  return {true, true, true};
}

// Union of possible accesses over the supplied operations. An interrupted
// access is a request, not evidence that a write committed. This is not
// an escape analysis or a proof that any invocation returns.
struct EffectFootprint {
  bool reads = false, writes = false;
  bool language_throw = false, machine_fault = false;
  bool interrupted_read = false, interrupted_write = false;

  // Top of this may-union only. No implication for ordering, concrete
  // addresses, dispatch targets, or the existence of a normal successor.
  constexpr bool Saturated() const {
    return reads && writes && language_throw && machine_fault &&
           interrupted_read && interrupted_write;
  }

  // A footprint needs no transfer protocol, storage class or byte sequence.
  // Query the two supplied phases independently, including for mixed views.
  template<class Phase>
  static constexpr auto Directions(const Phase& phase) {
    if constexpr (requires { phase.MemoryDirections(); }) {
      return phase.MemoryDirections();
    } else {
      const auto memory = phase.Describe().memory;
      return AccessDirections{memory.Reads(), memory.Writes()};
    }
  }

  template<class Phase>
  constexpr void Include(const EffectView<Phase>& effects) {
    const auto paths = PathsFor(effects.abrupt);
    language_throw |= paths.language_throw;
    machine_fault |= paths.machine_fault;
    if (paths.normal && !(reads && writes)) {
      const auto access = Directions(effects.normal);
      reads |= access.reads;
      writes |= access.writes;
    }
    if ((paths.language_throw || paths.machine_fault) && !(interrupted_read && interrupted_write)) {
      const auto access = Directions(effects.before_abrupt);
      interrupted_read |= access.reads;
      interrupted_write |= access.writes;
      reads |= interrupted_read;
      writes |= interrupted_write;
    }
  }
};
}  // namespace abcd::ir
