// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/native/address_array.h"

#include <cstdint>
#include <type_traits>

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
  template <unsigned ResultBits, class State>
  auto load_signed_le(State& state) const {
    return Extend<ResultBits>(load_le(state));
  }
  template <unsigned ResultBits, class State>
  auto load_signed_be(State& state) const {
    return Extend<ResultBits>(load_be(state));
  }
  template <class State, class Value>
  void store_le(State& state, Value value) const {
    state.template store_le<Bits>(address, value, false, true);
  }
  template <class State, class Value>
  void store_be(State& state, Value value) const {
    state.template store_be<Bits>(address, value, false, true);
  }

 private:
  template <unsigned ResultBits>
  static constexpr auto Extend(std::uint64_t raw) {
    static_assert((ResultBits == 32 || ResultBits == 64) && Bits < ResultBits);
    using Result = std::conditional_t<ResultBits == 32, std::uint32_t, std::uint64_t>;
    constexpr auto sign = std::uint64_t{1} << (Bits - 1);
    constexpr auto mask = (sign << 1) - 1;
    return static_cast<Result>(((raw & mask) ^ sign) - sign);
  }
};

// A scalar element view, never a host pointer. Computing a subscript
// performs no access and preserves wrapping guest address arithmetic.
template <unsigned Bits>
struct GuestArray {
  static_assert(Bits == 8 || Bits == 16 || Bits == 32 || Bits == 64);
  std::uint64_t base;
  constexpr GuestField<Bits> operator[](std::uint64_t index) const noexcept {
    return {AddressArray<Bits / 8>{base}[index]};
  }
};
}  // namespace abcd::native
