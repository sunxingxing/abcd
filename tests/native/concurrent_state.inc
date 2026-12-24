// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <cstdlib>
#include <thread>

using u32 = unsigned;
using u64 = unsigned long long;
enum class AtomicAction { Add, CompareExchange };
enum class BarrierDomain { InnerShareable };
enum class BarrierAccess { All };
constexpr unsigned workers = 4, rounds = 4096;
struct Shared {
  std::atomic<u64> value{0};
  std::barrier<> start{workers};
};
struct RegisterState {
  Shared& shared;
  u64 x0 = 0, x1 = 1, x2 = 0, x3 = 16, observed = 0;
  unsigned failures = 0, fences = 0;
  bool first = true, reserved = false;
  void validate(u64 address, bool stack, bool tag) {
    if (address != 16 || stack || !tag) std::abort();
  }
  void synchronize() {
    if (first) {
      first = false;
      shared.start.arrive_and_wait();
    }
  }
  void data_memory_barrier(BarrierDomain, BarrierAccess) {
    ++fences;
    std::atomic_thread_fence(std::memory_order_seq_cst);
  }
  template <unsigned bits>
  u64 load_acquire_le(u64 address, bool stack, bool tag) {
    static_assert(bits == 64);
    validate(address, stack, tag);
    const auto value = shared.value.load(std::memory_order_acquire);
    // Force the first round of all four readers to observe the same value.
    synchronize();
    return value;
  }
  template <unsigned bits>
  u64 load_exclusive_acquire_le(u64 address, bool stack, bool tag) {
    observed = load_acquire_le<bits>(address, stack, tag);
    reserved = true;
    return observed;
  }
  // The counter only increases, so value comparison detects all interfering
  // writes for this test. It is not a general exclusive monitor.
  template <unsigned bits>
  u32 store_exclusive_release_le(u64 address, u64 value, bool stack, bool tag) {
    static_assert(bits == 64);
    validate(address, stack, tag);
    if (!reserved) std::abort();
    reserved = false;
    if (shared.value.compare_exchange_strong(observed, value,
                                             std::memory_order_release))
      return 0;
    ++failures;
    return 1;
  }
  template <unsigned bits>
  u64 atomic_acquire_release_le(u64 address, AtomicAction action, u64 value,
                                bool stack, bool tag) {
    static_assert(bits == 64);
    validate(address, stack, tag);
    if (action != AtomicAction::Add) std::abort();
    synchronize();
    return shared.value.fetch_add(value, std::memory_order_acq_rel);
  }
  template <unsigned bits>
  u64 atomic_acquire_release_le(u64 address, AtomicAction action, u64 value,
                                u64 expected, bool stack, bool tag) {
    static_assert(bits == 64);
    validate(address, stack, tag);
    if (action != AtomicAction::CompareExchange) std::abort();
    if (!shared.value.compare_exchange_strong(expected, value,
                                              std::memory_order_acq_rel))
      ++failures;
    return expected;
  }
};

void exercise(void (*run)(RegisterState&), bool retry) {
  Shared shared;
  std::array<std::thread, workers> threads;
  std::array<unsigned, workers> failures{};
  std::array<u64, workers * rounds> tickets{};
  for (unsigned i = 0; i < workers; ++i)
    threads[i] = std::thread([&, i] {
      RegisterState s{shared};
      for (unsigned j = 0; j < rounds; ++j) {
        run(s);
        tickets[i * rounds + j] = s.x0;
      }
      if (s.fences != 2 * rounds || s.reserved) std::abort();
      failures[i] = s.failures;
    });
  for (auto& t : threads) t.join();
  unsigned lost = 0;
  for (auto n : failures) lost += n;
  if ((retry && lost < workers - 1) || shared.value.load() != tickets.size())
    std::abort();
  std::sort(tickets.begin(), tickets.end());
  for (unsigned i = 0; i < tickets.size(); ++i)
    if (tickets[i] != i) std::abort();
}
