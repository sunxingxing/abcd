// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_GROUNDED_JOINS_H_
#define ABCD_SOURCE_GROUNDED_JOINS_H_

#include <type_traits>

#include "abcd/graph/incremental_joins.h"
#include "../phase_arena.h"
#include "recovery_flow.h"

namespace abcd::source {
// Independent witnesses for uninitialized and initialized. Neither means
// unsupported, both means mixed. This is not an execution certificate.
struct GroundedInitialization {
  std::uint8_t bits{};
  bool operator==(const GroundedInitialization&) const = default;
  bool Saturated() const { return bits == 3; }
  GroundedInitialization Join(GroundedInitialization other) const {
    return {static_cast<std::uint8_t>(bits | other.bits)};
  }
};

template<class Domain>
struct RecoveryJoinPolicy {
  using Scratch = PhaseArena;
  static constexpr bool packed = std::is_same_v<Domain, GroundedInitialization>;
  static constexpr auto InvalidInput() { return TreeStructureError::kOwnership; }
  static constexpr auto Overflow() { return TreeStructureError::kResourceLimit; }
};

template<class Domain>
using GroundedJoins = graph::IncrementalJoins<Domain, RecoveryJoinPolicy<Domain>>;
}  // namespace abcd::source
#endif
