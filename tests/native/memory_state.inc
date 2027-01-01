// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <type_traits>

using u32 = std::uint32_t;
using u64 = unsigned long long;
enum class AtomicAction {
  Add,
  Clear,
  Xor,
  Set,
  SignedMax,
  SignedMin,
  UnsignedMax,
  UnsignedMin,
  Exchange,
  CompareExchange
};
enum class BarrierDomain {
  OuterShareable,
  NonShareable,
  InnerShareable,
  FullSystem
};
enum class BarrierAccess { Reads, Writes, All };
struct RegisterState {
  // The single-threaded oracle verifies placement and operands in the source.
  void data_sync_barrier(BarrierDomain, BarrierAccess) {}
#ifdef ABCD_TEST_BARRIER_TRACE
  unsigned barriers = 0, accesses_before_barrier = 0;
  BarrierDomain domain{};
  BarrierAccess scope{};
  void data_memory_barrier(BarrierDomain d, BarrierAccess a) {
    ++barriers;
    accesses_before_barrier = accesses;
    domain = d;
    scope = a;
  }
#else
  void data_memory_barrier(BarrierDomain, BarrierAccess) {}
#endif
  void instruction_sync_barrier() {}
  void speculation_barrier() {}
  void consumption_of_speculative_data_barrier() {}
  void data_gathering_hint() {}
  void yield_hint() {}
  void send_event() {}
  void send_local_event() {}
  void speculative_store_bypass_barrier() {}
  void physical_speculative_store_bypass_barrier() {}
  u64 x0 = 0xabcd1234cafe8123ull, x1 = 0x0123456789abcdefull, x2 = 0, x3 = 16,
      x4 = 16, x5 = 0, x6 = 0, x7 = 0, x8 = 0, x9 = 0, x10 = 0,
      x11 = 0, x12 = 0, x13 = 0, x14 = 0, x15 = 0, x16 = 0, x17 = 0, x18 = 0,
      x19 = 19, x20 = 20, x21 = 21, x22 = 22, x23 = 23, x24 = 24, x25 = 25,
      x26 = 26, x27 = 27, x28 = 28, x29 = 29, x30 = 30,
      sp = 128;
  std::array<std::array<u64, 2>, 32> vectors{};
#ifndef ABCD_TEST_MEMORY_BYTES
#define ABCD_TEST_MEMORY_BYTES 128
#endif
  std::array<unsigned char, ABCD_TEST_MEMORY_BYTES> memory{};
  bool n = false, z = false, c = false, v = false;
  bool last_tag_check = false;
  bool last_stack = false;
  unsigned accesses = 0;
  int fault = -1;
#ifdef ABCD_TEST_ACCESS_TRACE
  struct AccessObserver {
    virtual void Before(const RegisterState&, u64, unsigned, bool, std::array<u64, 2>) = 0;
  };
  AccessObserver* observer = nullptr;
#endif

  void check(u64 address, unsigned bytes, bool stack, bool tag) {
    last_tag_check = tag;
    last_stack = stack;
    if (stack && sp % 16) std::abort();
    if (!stack && !tag && address != literal) std::abort();
    if (int(accesses++) == fault) throw 1;
    if (address > memory.size() - bytes) std::abort();
  }
  u64 literal = ~0ull;
  u64 literal_pc = 8;
  u64 function_address(unsigned) const { return literal_pc; }
  template <unsigned bits>
  using Data = std::conditional_t<bits == 128, std::array<u64, 2>, u64>;
  template <unsigned bits, bool Big>
  Data<bits> read(u64 address, bool stack, bool tag) {
#ifdef ABCD_TEST_ACCESS_TRACE
    if (observer) observer->Before(*this, address, bits / 8, false, {});
#endif
    check(address, bits / 8, stack, tag);
    Data<bits> result{};
    for (unsigned i = 0; i < bits / 8; ++i) {
      auto byte = u64(memory.at(address + (Big ? bits / 8 - 1 - i : i)))
                  << (8 * (i % 8));
      if constexpr (bits == 128)
        result[i / 8] |= byte;
      else
        result |= byte;
    }
    return result;
  }
  template <unsigned bits, bool Big>
  void write(u64 address, Data<bits> value, bool stack, bool tag) {
#ifdef ABCD_TEST_ACCESS_TRACE
    if (observer) {
      std::array<u64, 2> data{};
      if constexpr (bits == 128) data = value;
      else data[0] = value;
      observer->Before(*this, address, bits / 8, true, data);
    }
#endif
    check(address, bits / 8, stack, tag);
    for (unsigned i = 0; i < bits / 8; ++i) {
      u64 word;
      if constexpr (bits == 128)
        word = value[i / 8];
      else
        word = value;
      memory.at(address + (Big ? bits / 8 - 1 - i : i)) =
          static_cast<unsigned char>(word >> (8 * (i % 8)));
    }
  }
  template <unsigned bits>
  Data<bits> load_le(u64 address, bool stack, bool tag) {
    return read<bits, false>(address, stack, tag);
  }
  template <unsigned bits>
  Data<bits> load_be(u64 address, bool stack, bool tag) {
    return read<bits, true>(address, stack, tag);
  }
  template <unsigned bits>
  void store_le(u64 address, Data<bits> value, bool stack, bool tag) {
    write<bits, false>(address, value, stack, tag);
  }
  template <unsigned bits>
  void store_be(u64 address, Data<bits> value, bool stack, bool tag) {
    write<bits, true>(address, value, stack, tag);
  }
  // User-mode data oracle. Record the request separately so a denied
  // access can be checked before any destination or memory commit.
  bool deny_unprivileged = false;
  template <unsigned bits>
  Data<bits> load_unprivileged_le(u64 address, bool stack, bool tag) {
    if (deny_unprivileged) throw 2;
    return read<bits, false>(address, stack, tag);
  }
  template <unsigned bits>
  void store_unprivileged_le(u64 address, Data<bits> value, bool stack, bool tag) {
    if (deny_unprivileged) throw 2;
    write<bits, false>(address, value, stack, tag);
  }
  template <unsigned bits>
  Data<bits> load_unprivileged_be(u64 address, bool stack, bool tag) {
    if (deny_unprivileged) throw 2;
    return read<bits, true>(address, stack, tag);
  }
  template <unsigned bits>
  void store_unprivileged_be(u64 address, Data<bits> value, bool stack, bool tag) {
    if (deny_unprivileged) throw 2;
    write<bits, true>(address, value, stack, tag);
  }
  // Deterministic local monitor for the single-threaded execution fixtures.
  u64 reserved_address = 0;
  unsigned reserved_bytes = 0;
  bool lose_once = false;
  void clear_exclusive(unsigned) { reserved_bytes = 0; }
  void reserve(u64 address, unsigned bytes) {
    reserved_address = address;
    reserved_bytes = bytes;
  }
  bool consume(u64 address, unsigned bytes) {
    const bool success =
        reserved_bytes == bytes && reserved_address == address && !lose_once;
    reserved_bytes = 0;
    lose_once = false;
    return success;
  }
  template <unsigned bits>
  u64 load_exclusive_le(u64 a, bool stack, bool tag) {
    auto value = load_le<bits>(a, stack, tag);
    reserve(a, bits / 8);
    return value;
  }
  template <unsigned bits>
  auto load_exclusive_pair_le(u64 a, bool stack, bool tag) {
    auto values = load_pair_le<bits>(a, stack, tag);
    reserve(a, bits / 4);
    return values;
  }
  template <unsigned bits>
  unsigned store_exclusive_le(u64 a, u64 value, bool stack, bool tag) {
    if (!consume(a, bits / 8)) return 1;
    store_le<bits>(a, value, stack, tag);
    return 0;
  }
  template <unsigned bits>
  unsigned store_exclusive_pair_le(u64 a, u64 first, u64 second, bool stack,
                                   bool tag) {
    if (!consume(a, bits / 4)) return 1;
    check(a, bits / 4, stack, tag);
    write_pair_bytes<bits,false>(a, first, second);
    return 0;
  }
  template <unsigned bits, class... Args>
  auto load_exclusive_acquire_le(Args... args) {
    return load_exclusive_le<bits>(args...);
  }
  template <unsigned bits, class... Args>
  auto load_exclusive_pair_acquire_le(Args... args) {
    return load_exclusive_pair_le<bits>(args...);
  }
  template <unsigned bits, class... Args>
  auto store_exclusive_release_le(Args... args) {
    return store_exclusive_le<bits>(args...);
  }
  template <unsigned bits, class... Args>
  auto store_exclusive_pair_release_le(Args... args) {
    return store_exclusive_pair_le<bits>(args...);
  }
  template <unsigned bits>
  u64 load_exclusive_be(u64 a, bool stack, bool tag) {
    auto value = load_be<bits>(a, stack, tag);
    reserve(a, bits / 8);
    return value;
  }
  template <unsigned bits>
  auto load_exclusive_pair_be(u64 a, bool stack, bool tag) {
    auto values = load_pair_be<bits>(a, stack, tag);
    reserve(a, bits / 4);
    return values;
  }
  template <unsigned bits>
  unsigned store_exclusive_be(u64 a, u64 value, bool stack, bool tag) {
    if (!consume(a, bits / 8)) return 1;
    store_be<bits>(a, value, stack, tag);
    return 0;
  }
  template <unsigned bits>
  unsigned store_exclusive_pair_be(u64 a, u64 first, u64 second, bool stack, bool tag) {
    if (!consume(a, bits / 4)) return 1;
    check(a, bits / 4, stack, tag);
    write_pair_bytes<bits,true>(a, first, second);
    return 0;
  }
  template <unsigned bits, class... Args>
  auto load_exclusive_acquire_be(Args... args) {
    return load_exclusive_be<bits>(args...);
  }
  template <unsigned bits, class... Args>
  auto load_exclusive_pair_acquire_be(Args... args) {
    return load_exclusive_pair_be<bits>(args...);
  }
  template <unsigned bits, class... Args>
  auto store_exclusive_release_be(Args... args) {
    return store_exclusive_be<bits>(args...);
  }
  template <unsigned bits, class... Args>
  auto store_exclusive_pair_release_be(Args... args) {
    return store_exclusive_pair_be<bits>(args...);
  }
  // A single fault point and a single access event, including for failed CAS.
  template <unsigned bits, bool Big>
  u64 atomic_update(u64 a, AtomicAction action, u64 input, u64 expected, bool stack,
                bool tag) {
    const u64 mask = ~0ull >> (64 - bits), sign = 1ull << (bits - 1);
    const auto old = read<bits,Big>(a, stack, tag);
    input &= mask;
    auto next = input;
    switch (action) {
      case AtomicAction::Add:
        next = old + input;
        break;
      case AtomicAction::Clear:
        next = old & ~input;
        break;
      case AtomicAction::Xor:
        next = old ^ input;
        break;
      case AtomicAction::Set:
        next = old | input;
        break;
      case AtomicAction::SignedMax:
        if ((old ^ sign) > (input ^ sign)) next = old;
        break;
      case AtomicAction::SignedMin:
        if ((old ^ sign) < (input ^ sign)) next = old;
        break;
      case AtomicAction::UnsignedMax:
        if (old > input) next = old;
        break;
      case AtomicAction::UnsignedMin:
        if (old < input) next = old;
        break;
      case AtomicAction::Exchange:
        break;
      case AtomicAction::CompareExchange:
        if (old != (expected & mask)) return old;
        break;
    }
    for (unsigned i = 0; i < bits / 8; ++i)
      memory.at(a + i) = static_cast<unsigned char>(next >> (8 * (Big ? bits / 8 - 1 - i : i)));
    return old;
  }
  template <unsigned bits, bool Big>
  u64 atomic_update(u64 a, AtomicAction action, u64 input, bool stack, bool tag) {
    if (action == AtomicAction::CompareExchange) std::abort();
    return atomic_update<bits,Big>(a, action, input, 0, stack, tag);
  }
  template <unsigned bits, bool Big>
  std::array<u64, 2> atomic_pair_update(u64 a, AtomicAction action, u64 low,
                                    u64 high, u64 expected0, u64 expected1,
                                    bool stack, bool tag) {
    constexpr unsigned bytes = bits / 8;
    constexpr u64 mask = ~0ull >> (64 - bits);
    if (action != AtomicAction::CompareExchange || a % (2 * bytes))
      std::abort();
    check(a, 2 * bytes, stack, tag);
    std::array<u64, 2> old{};
    for (unsigned i = 0; i < 2 * bytes; ++i)
      old[i / bytes] |= u64(memory.at(a + i)) << (8 * (Big ? bytes - 1 - i % bytes : i % bytes));
    if (old[0] == (expected0 & mask) && old[1] == (expected1 & mask))
      write_pair_bytes<bits,Big>(a, low, high);
    return old;
  }
  template <unsigned bits, bool Big>
  void write_pair_bytes(u64 a, u64 first, u64 second) {
    // Big endian reverses bytes inside each element, never register order.
    constexpr unsigned bytes = bits / 8;
    for (unsigned i = 0; i < 2 * bytes; ++i) {
      const auto shift = 8 * (Big ? bytes - 1 - i % bytes : i % bytes);
      memory.at(a + i) = static_cast<unsigned char>((i < bytes ? first : second) >> shift);
    }
  }
  template <unsigned bits, class... Args>
  auto atomic_le(Args... args) {
    return atomic_update<bits,false>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_acquire_le(Args... args) {
    return atomic_update<bits,false>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_release_le(Args... args) {
    return atomic_update<bits,false>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_acquire_release_le(Args... args) {
    return atomic_update<bits,false>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_pair_le(Args... args) {
    return atomic_pair_update<bits,false>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_pair_acquire_le(Args... args) {
    return atomic_pair_update<bits,false>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_pair_release_le(Args... args) {
    return atomic_pair_update<bits,false>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_pair_acquire_release_le(Args... args) {
    return atomic_pair_update<bits,false>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_be(Args... args) {
    return atomic_update<bits,true>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_acquire_be(Args... args) {
    return atomic_update<bits,true>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_release_be(Args... args) {
    return atomic_update<bits,true>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_acquire_release_be(Args... args) {
    return atomic_update<bits,true>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_pair_be(Args... args) {
    return atomic_pair_update<bits,true>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_pair_acquire_be(Args... args) {
    return atomic_pair_update<bits,true>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_pair_release_be(Args... args) {
    return atomic_pair_update<bits,true>(args...);
  }
  template <unsigned bits, class... Args>
  auto atomic_pair_acquire_release_be(Args... args) {
    return atomic_pair_update<bits,true>(args...);
  }
  // Single-threaded value oracle. The test checks each ordering contract
  // separately in the emitted source, not by inferring it from these bytes.
  template <unsigned bits>
  u64 load_acquire_le(u64 a, bool stack, bool tag) {
    return load_le<bits>(a, stack, tag);
  }
  template <unsigned bits>
  u64 load_limited_acquire_le(u64 a, bool stack, bool tag) {
    return load_le<bits>(a, stack, tag);
  }
  template <unsigned bits>
  u64 load_acquire_be(u64 a, bool stack, bool tag) {
    return load_be<bits>(a, stack, tag);
  }
  template <unsigned bits>
  u64 load_limited_acquire_be(u64 a, bool stack, bool tag) {
    return load_be<bits>(a, stack, tag);
  }
  template <unsigned bits>
  Data<bits> load_acquire_rcpc_le(u64 a, bool stack, bool tag) {
    return load_le<bits>(a, stack, tag);
  }
  template <unsigned bits>
  void store_release_le(u64 a, Data<bits> value, bool stack, bool tag) {
    store_le<bits>(a, value, stack, tag);
  }
  template <unsigned bits>
  Data<bits> load_acquire_rcpc_be(u64 a, bool stack, bool tag) {
    return load_be<bits>(a, stack, tag);
  }
  template <unsigned bits>
  void store_release_be(u64 a, Data<bits> value, bool stack, bool tag) {
    store_be<bits>(a, value, stack, tag);
  }
  template <unsigned bits, bool Big>
  std::array<u64, 2> ordered_pair_read(u64 address, bool stack, bool tag) {
    const auto data = read<bits*2, Big>(address, stack, tag);
    if constexpr (bits == 64)
      return {data[Big],data[!Big]};
    else
      return {u32(data >> (Big ? 32 : 0)),u32(data >> (Big ? 0 : 32))};
  }
  template <unsigned bits, bool Big>
  void ordered_pair_write(u64 address, u64 a, u64 b, bool stack, bool tag) {
    if constexpr (Big) std::swap(a,b);
    if constexpr (bits == 64)
      write<128,Big>(address, {a,b}, stack, tag);
    else
      write<64,Big>(address, u32(a) | (b << 32), stack, tag);
  }
  template <unsigned bits, class... Args>
  auto load_pair_combined_le(Args... args) { return ordered_pair_read<bits,false>(args...); }
  template <unsigned bits, class... Args>
  auto load_pair_combined_be(Args... args) { return ordered_pair_read<bits,true>(args...); }
  template <unsigned bits, class... Args>
  auto load_pair_acquire_le(Args... args) { return ordered_pair_read<bits,false>(args...); }
  template <unsigned bits, class... Args>
  auto load_pair_acquire_be(Args... args) { return ordered_pair_read<bits,true>(args...); }
  template <unsigned bits, class... Args>
  auto load_pair_acquire_rcpc_le(Args... args) { return ordered_pair_read<bits,false>(args...); }
  template <unsigned bits, class... Args>
  auto load_pair_acquire_rcpc_be(Args... args) { return ordered_pair_read<bits,true>(args...); }
  template <unsigned bits, class... Args>
  void store_pair_release_le(Args... args) { ordered_pair_write<bits,false>(args...); }
  template <unsigned bits, class... Args>
  void store_pair_release_be(Args... args) { ordered_pair_write<bits,true>(args...); }
  template <unsigned bits, class... Args>
  void store_pair_release_high_first_le(Args... args) { ordered_pair_write<bits,false>(args...); }
  template <unsigned bits, class... Args>
  void store_pair_release_high_first_be(Args... args) { ordered_pair_write<bits,true>(args...); }
  template <unsigned bits>
  void store_limited_release_le(u64 a, u64 value, bool stack, bool tag) {
    store_le<bits>(a, value, stack, tag);
  }
  template <unsigned bits>
  void store_limited_release_be(u64 a, u64 value, bool stack, bool tag) {
    store_be<bits>(a, value, stack, tag);
  }
  template <unsigned bits>
  std::array<Data<bits>, 2> load_pair_le(u64 address, bool stack, bool tag) {
    return {load_le<bits>(address, stack, tag),
            load_le<bits>(address + bits / 8, stack, tag)};
  }
  template <unsigned bits>
  void store_pair_le(u64 address, Data<bits> first, Data<bits> second,
                     bool stack, bool tag) {
    store_le<bits>(address, first, stack, tag);
    store_le<bits>(address + bits / 8, second, stack, tag);
  }
  template <unsigned bits>
  std::array<Data<bits>, 2> load_pair_be(u64 address, bool stack, bool tag) {
    return {load_be<bits>(address, stack, tag),
            load_be<bits>(address + bits / 8, stack, tag)};
  }
  template <unsigned bits>
  void store_pair_be(u64 address, Data<bits> first, Data<bits> second,
                     bool stack, bool tag) {
    store_be<bits>(address, first, stack, tag);
    store_be<bits>(address + bits / 8, second, stack, tag);
  }
  // Value/fault oracle only. The source assertions check that the
  // non-temporal hint survives independently of these memory bytes.
  template <unsigned bits, class... Args>
  auto load_pair_non_temporal_le(Args... args) {
    return load_pair_le<bits>(args...);
  }
  template <unsigned bits, class... Args>
  auto load_pair_non_temporal_be(Args... args) {
    return load_pair_be<bits>(args...);
  }
  template <unsigned bits, class... Args>
  void store_pair_non_temporal_le(Args... args) {
    store_pair_le<bits>(args...);
  }
  template <unsigned bits, class... Args>
  void store_pair_non_temporal_be(Args... args) {
    store_pair_be<bits>(args...);
  }
};
using Procedure = void (*)(RegisterState&);
void compare(Procedure run, bool seed = false, unsigned pair_bytes = 0,
             bool cleared = false, u64 index = 1) {
  RegisterState state;
  if (seed) {
    state.x2 = index;
    for (unsigned i = 0; i < 8; ++i) {
      state.memory[16 + i] = state.x1 >> (8 * i);
      state.memory[24 + i] = ~state.x0 >> (8 * i);
    }
  }
  if (cleared) state.x2 = 0;
  if (pair_bytes) {
    for (unsigned i = 0; i < pair_bytes; ++i) {
      state.memory[16 + i] = state.x0 >> (8 * i);
      state.memory[16 + pair_bytes + i] = state.x1 >> (8 * i);
    }
  }
  run(state);
  if (state.sp != 128 || state.x19 != 19 || state.x20 != 20 ||
      state.x29 != 29 || state.x30 != 30)
    std::abort();
  u64 result[]{state.x0, state.x1, state.x2, state.x3 - 16};
  if (std::fwrite(result, 8, 4, stdout) != 4 ||
      std::fwrite(state.memory.data(), 1, 48, stdout) != 48)
    std::abort();
}
