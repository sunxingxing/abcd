// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <exception>

#include "abcd/arm64/access_context.h"

namespace abcd::arm64 {

enum class ReturnKey : std::uint8_t { kA, kB };

// Effective controls at the current instruction. The mode reader provides SPSR_EL1.M,
// not the current mode. Read it only when nested trapping needs it.
struct ExceptionReturnControls {
  bool el2_enabled;
  bool have_el3;
  bool fine_grained_traps;
  bool el3_allows_fine_grained_traps;
  bool trap_return;
  bool nested_trap_general_exceptions;
  bool virtual_trap_general_exceptions;

  template <class ReadMode>
  constexpr bool TrapsToEL2(AccessContext access, ReadMode read_mode) const {
    if (access.level != ExceptionLevel::kEL1 || !el2_enabled) return false;
    if (fine_grained_traps && (!have_el3 || el3_allows_fine_grained_traps) && trap_return)
      return true;
    if (!(access.effective_nv & 1)) return false;
    return !nested_trap_general_exceptions ||
           (!virtual_trap_general_exceptions && (read_mode() & 8) == 0);
  }
};

// The provider owns authentication, saved state, exception delivery and
// the final transfer. None of the terminal paths may resume this function.
template <class State, class Resolve>
[[noreturn]] void RouteExceptionReturn(State& state, AccessContext access,
                                       ExceptionReturnControls controls,
                                       unsigned syndrome, Resolve resolve) {
  if (access.level == ExceptionLevel::kEL0) {
    state.UndefinedReturn();
  } else if (controls.TrapsToEL2(access, [&] { return state.SavedReturnMode(); })) {
    state.TrapReturnToEL2(syndrome);
  } else {
    const auto target = resolve(state.ExceptionLink());
    state.RestoreException(target, state.SavedReturnState());
  }
  std::terminate();
}

template <class State>
[[noreturn]] void PlainExceptionReturn(State& state, AccessContext access,
                                       ExceptionReturnControls controls) {
  RouteExceptionReturn(state, access, controls, 0u, [](auto link) { return link; });
}

template <ReturnKey Key, class State>
[[noreturn]] void AuthenticatedExceptionReturn(State& state, std::uint64_t stack,
                                              AccessContext access,
                                              ExceptionReturnControls controls) {
  RouteExceptionReturn(state, access, controls, Key == ReturnKey::kA ? 2u : 3u,
                       [&](auto link) { return state.AuthenticateExceptionLink(Key, link, stack); });
}

}  // namespace abcd::arm64
