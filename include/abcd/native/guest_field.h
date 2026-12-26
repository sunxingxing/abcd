// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace abcd::native {
// A field in guest memory, independent of the host object's byte layout.
// Only ordinary, non-stack, tag-checked transfers use this view. Each
// method performs one runtime request at its original evaluation point.
template <unsigned Bits>
struct GuestField {
  static_assert(Bits == 8 || Bits == 16 || Bits == 32 || Bits == 64);
  std::uint64_t address;

  template <class State>
  decltype(auto) load_le(State& state) const {
    return state.template load_le<Bits>(address, false, true);
  }
  template <class State>
  decltype(auto) load_be(State& state) const {
    return state.template load_be<Bits>(address, false, true);
  }
  template <class State, class Value>
  void store_le(State& state, Value value) const {
    state.template store_le<Bits>(address, value, false, true);
  }
  template <class State, class Value>
  void store_be(State& state, Value value) const {
    state.template store_be<Bits>(address, value, false, true);
  }
};
}  // namespace abcd::native
