// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

#include "abcd/arm64/exception_return.h"

namespace abcd::arm64 {

// Effective controls for the current exception level. The provider owns
// authentication, traps and the guarded stack. Never synthesize a signed value.
struct DualModifierControls {
  bool have_bti;
  bool reject_jump_landing;
  std::uint8_t branch_type;
  bool guarded_returns;
};

enum class DualModifierOperation : std::uint8_t {
  kSign,
  kSignLanding,
  kAuthenticate,
  kReturn,
};

// RegisterState adapters pass the original operands by value. Only a successful
// non-branching operation yields a value for the generated register assignment.
template <DualModifierOperation operation, class Provider>
auto ApplyDualModifier(Provider& provider, ReturnKey key, std::uint64_t pointer,
                       std::uint64_t modifier, std::uint64_t site) {
  using Op = DualModifierOperation;
  if constexpr (operation == Op::kSignLanding) {
    const auto controls = provider.Controls();
    if (controls.have_bti)
      provider.SetLandingCompatible(controls.branch_type != 3 || !controls.reject_jump_landing);
  }
  if constexpr (operation == Op::kSign || operation == Op::kSignLanding) {
    return provider.Sign(key, pointer, modifier, site);
  } else {
    constexpr bool combined = operation == Op::kReturn;
    auto target = provider.Authenticate(key, pointer, modifier, site, combined);
    if constexpr (combined) {
      if (provider.Controls().guarded_returns) {
        target = provider.CheckGuardedRecord(key, target);
        provider.AdvanceGuardedPointer(8);
      }
      provider.SetNextBranchType(0);
      provider.BranchReturn(target);
    } else {
      return target;
    }
  }
}

}  // namespace abcd::arm64
