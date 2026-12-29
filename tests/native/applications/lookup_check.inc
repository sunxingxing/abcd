// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// A callback outside the guarded set can change the very next edge in
// the chain. The reference counts dynamic visits independently of the CFG.
struct ScanEnvironment {
  static constexpr u64 target = 0x1234000000000100ull;
  unsigned mode, visits = 0;
  bool returned = false;
  bool call(RegisterState& s, u64 pc, u64 address) {
    if (returned || pc != scan_site || s.x30 != pc + 4 || address != target ||
        visits >= 2 || s.x0 != 1024 + visits * 24) throw 1;
    ++visits;
    s.store_le<32>(s.x0 + 4, visits, false, true);
    if (mode == 1) s.store_le<64>(s.x0 + 16, 0, false, true);
    s.x0 = visits == 1 ? 0xffffffffu : 7u;
    if (mode == 3) throw 3;
    return mode != 2;
  }
  void return_to(RegisterState& s, u64 address) {
    if (returned || address != 30 || s.sp != 16384) throw 1;
    returned = true;
  }
};

// Replay the application's key stream through the recovered entry. The oracle
// keeps array indices, independent of the generated code's pointer arithmetic.
int main() {
  for (unsigned mode = 0; mode < 5; ++mode) {
    RegisterState s{};
    s.sp = 16384;
    s.x0 = 256;
    s.x1 = ScanEnvironment::target;
    if (mode != 4) s.store_le<64>(256, 1024, false, true);
    s.store_le<64>(1040, 1048, false, true);
    ScanEnvironment env{mode};
    try {
      open_scan(s, env);
      if (mode == 3) return 31;
    } catch (int error) {
      if (error != 3 || mode != 3) return 32;
    }
    const unsigned visits = mode == 4 ? 0 : mode == 0 ? 2 : 1;
    if (env.visits != visits || env.returned != (mode != 2 && mode != 3) ||
        s.load_le<32>(1028, false, true) != (visits ? 1u : 0u) ||
        s.load_le<32>(1052, false, true) != (visits == 2 ? 2u : 0u)) return 33;
    if (env.returned && s.x0 != (visits == 2 ? 6u : visits ? 0xffffffffu : 0u)) return 34;
  }
#ifdef ABCD_TEST_POST
  // A miss still allocates a node before the call. Unknown actions must
  // preserve that insertion but never execute the event increment.
  const auto missing = credit_address ^ (1ull << 48);
  for (auto target : {credit_address, debit_address, rebate_address, missing, 0ull}) {
    DispatchState s{};
    s.x0 = 256;
    s.x1 = 7;
    s.x2 = 19;
    s.x3 = target;
    s.sp = 16384;
    s.store_le<64>(256 + 248, 1024, false, true);
    s.store_le<32>(256 + 260, target ? 1u : 0u, false, true);
    recovered_post(s);
    if (s.invalid) return 20;
    if (target == missing) {
      if (s.stop != post_offset || s.x0 != 1028 || s.x1 != 19) return 21;
      // A preceding direct lookup may already have updated the link.
      if (s.x30 != 30 && (s.x30 < post_va || s.x30 > post_va + post_offset)) return 24;
    } else if (s.stop != ~0u || s.x0 != (target != 0) || s.sp != 16384 || s.x30 != 30) return 22;
    if (s.load_le<32>(256 + 256, false, true) != (target != 0) ||
        s.load_le<32>(1024, false, true) != (target ? 7u : 0u) ||
        s.load_le<32>(1028, false, true) != (target == credit_address ? 19 : target == rebate_address ? 4 : 0) ||
        s.load_le<32>(1032, false, true) != (target == debit_address || target == rebate_address ? 19 : 0) ||
        s.load_le<32>(1036, false, true) != (target && target != missing)) return 23;
  }
#endif
  // Equal low halves must not turn an unknown pointer into a known target.
  const auto unknown = net_address ^ (1ull << 48);
  for (auto target : {net_address, fingerprint_address, unknown}) {
    for (bool empty : {false, true}) {
      DispatchState s{};
      s.sp = 16384;
      s.x0 = 256;
      s.x1 = target;
      u32 expected = 0;
      if (!empty) {
        s.store_le<64>(256, 1024, false, true);
        s.store_le<64>(256 + 30 * 8, 1072, false, true);
        for (u32 i = 1; i <= 3; ++i) {
          const auto node = 1024 + 24 * (i - 1);
          s.store_le<32>(node, i, false, true);
          s.store_le<32>(node + 4, i * 7, false, true);
          s.store_le<32>(node + 8, i * 11, false, true);
          s.store_le<32>(node + 12, i * i, false, true);
          s.store_le<64>(node + 16, i == 1 ? 1048 : 0, false, true);
          const u32 net = i * 7 - i * 11;
          expected += target == net_address ? net : (i * 65537u + net) ^ (i * i * 8191u);
        }
      }
      recovered_scan(s);
      if (!empty && target == unknown) {
        if (s.stop != call_offset || s.x0 != 1024 || s.x30 != 30 || s.sp >= 16384) return 11;
      } else if (s.stop != ~0u || s.x0 != expected || s.sp != 16384 || s.x30 != 30) return 12;
    }
  }
#ifdef ABCD_TEST_LOOKUP
  constexpr u64 base = 256, storage = 1024;
  for (u32 batch = 0; batch < 16; ++batch) {
    RegisterState state{};
    state.sp = base;
    const u32 capacity = batch % 2 ? 73 : 1021;
    state.store_le<64>(base + 248, storage, false, true);
    state.store_le<32>(base + 260, capacity, false, true);
    std::array<u32, 1021> index{}, next{}, keys{}, events{};
    std::array<u32, 31> head{};
    auto address = [](u32 slot) -> u64 { return slot ? storage + 24 * (slot - 1) : 0; };
    u32 used = 0, seed = batch * 773;
    for (u32 i = 0; i < batch * 503; ++i) {
      seed = seed * 1664525u + 1013904223u;
      const u32 id = (seed >> 16) % 1021, bucket = (id * 2654435761u) % 31;
      if (!index[id] && used < capacity) {
        index[id] = ++used;
        keys[used - 1] = id;
        next[used - 1] = head[bucket];
        head[bucket] = used;
      }
      state.x0 = base;
      state.x1 = id;
      recovered_lookup(state);
      if (state.x0 != address(index[id]) || state.sp != base ||
          state.load_le<32>(base + 256, false, true) != used) return 1;
      if (state.x0) {
        auto count = state.load_le<32>(state.x0 + 12, false, true);
        if (count != events[id]++) return 4;
        state.store_le<32>(state.x0 + 12, count + 1, false, true);
      }
    }
    for (u32 i = 0; i < head.size(); ++i)
      if (state.load_le<64>(base + 8 * i, false, true) != address(head[i])) return 2;
    for (u32 i = 0; i < used; ++i) {
      const auto node = address(i + 1);
      if (state.load_le<32>(node, false, true) != keys[i] ||
          state.load_le<64>(node + 4, false, true) != 0 ||
          state.load_le<32>(node + 12, false, true) != events[keys[i]] ||
          state.load_le<64>(node + 16, false, true) != address(next[i])) return 3;
    }
  }
#endif
}
