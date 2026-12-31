// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/native/address_array.h"

#include <cstdint>
#include <type_traits>

namespace abcd::native {
// A field in guest memory, independent of the host object's byte layout.
// A regular field captures its address. A stack view holds only the
// displacement and samples the current SP at every access.
// Captured frame cells use the stack access policy at an absolute guest
// address. Changing SP never rebases a captured cell.
template <unsigned Bits, bool StackRelative = false, bool StackAccess = StackRelative>
struct GuestField {
  static_assert(Bits == 8 || Bits == 16 || Bits == 32 || Bits == 64 || Bits == 128);
  static_assert(!StackRelative || StackAccess);
  static constexpr unsigned byte_width = Bits / 8;
  std::uint64_t address;

  template <class State>
  decltype(auto) load_le(State& state) const {
    return state.template load_le<Bits>(Location(state), StackAccess, !StackAccess);
  }
  template <class State>
  decltype(auto) load_be(State& state) const {
    return state.template load_be<Bits>(Location(state), StackAccess, !StackAccess);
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
    state.template store_le<Bits>(Location(state), value, StackAccess, !StackAccess);
  }
  template <class State, class Value>
  void store_be(State& state, Value value) const {
    state.template store_be<Bits>(Location(state), value, StackAccess, !StackAccess);
  }

 private:
  template <class State>
  constexpr std::uint64_t Location(State& state) const {
    if constexpr (StackRelative) return state.sp + address;
    else return address;
  }

  template <unsigned ResultBits>
  static constexpr auto Extend(std::uint64_t raw) {
    static_assert((ResultBits == 32 || ResultBits == 64) && Bits < ResultBits);
    using Result = std::conditional_t<ResultBits == 32, std::uint32_t, std::uint64_t>;
    constexpr auto sign = std::uint64_t{1} << (Bits - 1);
    constexpr auto mask = (sign << 1) - 1;
    return static_cast<Result>(((raw & mask) ^ sign) - sign);
  }
};

template <unsigned Bits>
using GuestStackSlot = GuestField<Bits, true>;

template <unsigned Bits>
using GuestFrameSlot = GuestField<Bits, false, true>;

// A word observed as a guest address. The caller still receives raw bits.
using GuestAddressField = GuestField<64>;

// Constructing a record never follows a pointer. Each explicit projection
// reads the slot exactly once and creates a view only after a successful load.
template <class View>
struct GuestPointerField : GuestAddressField {
  explicit constexpr GuestPointerField(std::uint64_t slot) : GuestAddressField{slot} {}
  template <class State>
  View load_view_le(State& state) const { return View{load_le(state)}; }
  template <class State>
  View load_view_be(State& state) const { return View{load_be(state)}; }
};

// A scalar element view, never a host pointer. Computing a subscript
// performs no access and preserves wrapping guest address arithmetic.
template <unsigned Bits>
using GuestArray = AddressArray<GuestField<Bits>::byte_width, GuestField<Bits>>;
}  // namespace abcd::native
