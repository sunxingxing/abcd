// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// An opaque visitor may change which distances are reachable. Check each
// event against array indices, independently of the adapter's addressing.
struct VisitEnvironment {
  static constexpr u64 target = 0x4000000000010000ull;
  unsigned mode, visits = 0;
  bool returned = false;
  bool call(RegisterState& s, u64 pc, u64 address) {
    const unsigned index = mode == 1 ? visits : visits * 2;
    const unsigned distance = index == 0 ? 11 : index == 1 ? 13 : 17;
    if (returned || pc != summary_site || address != target || s.x30 != pc + 4 ||
        s.x0 != 512 || index >= 3 || u32(s.x1) != index || u32(s.x2) != distance ||
        s.load_le<32>(512, false, true) != visits) throw 1;
    s.store_le<32>(512, ++visits, false, true);
    if (mode == 1) s.store_le<32>(1028, 13, false, true);
    if (mode == 2) s.store_le<32>(1032, ~0u, false, true);
    s.x0 = s.x1 = s.x2 = ~0ull;
    if (mode == 4) throw 4;
    return mode != 3;
  }
  void return_to(RegisterState& s, u64 address) {
    if (returned || address != 30 || s.sp != 16384) throw 1;
    returned = true;
  }
};

int main() {
  // The direct frontier helpers mutate the queue before and after each
  // dynamic cost query. City 2 can be reached directly or via city 1.
  constexpr u32 end = ~0u;
  constexpr u32 roads[][4] = {{1,3,4,1}, {2,9,0,end}, {2,2,0,3}, {3,20,0,end}, {3,5,1,end}};
  constexpr u32 heads[] = {0,2,4,end};
  constexpr u32 expected[][4] = {{0,3,5,10}, {0,19,9,18}, {0,end,9,end}};
  constexpr u64 costs[] = {travel_time_address, economical_address, avoid_tolls_address,
                           economical_address ^ (1ull << 48), travel_time_address};
  for (unsigned test = 0; test != path_trials; ++test) {
    DispatchState s{};
    s.sp = 16384;
    s.x0 = 256;
    s.x1 = 512;
    s.x2 = 0;
    s.x3 = costs[test];
    s.store_le<64>(256, 768, false, true);
    s.store_le<64>(264, 1024, false, true);
    s.store_le<64>(512, 2048, false, true);
    // With size optimization, the position array aliases the saved X19
    // in take_nearest, just below the 64-byte outer frame.
    s.store_le<64>(520, test == 4 ? s.sp - 80 : 3072, false, true);
    s.store_le<64>(528, 4096, false, true);
    s.store_le<32>(540, 4, false, true);
    for (unsigned i = 0; i < 4; ++i)
      s.store_le<32>(768 + i * 4, heads[i], false, true);
    for (unsigned i = 0; i < 5; ++i)
      for (unsigned j = 0; j < 4; ++j)
        s.store_le<32>(1024 + i * 16 + j * 4, roads[i][j], false, true);
    recovered_paths(s);
    if (test == 4) {
      if (!s.invalid || s.stop != end || s.sp != 16384 - 64 || u32(s.x19) != end) return 14;
      continue;
    }
    if (s.invalid || s.load_le<32>(536, false, true) != 0) return 10;
    if (test == 3) {
      if (s.stop != cost_offset || s.x0 != 1024 || s.sp >= 16384 ||
          s.load_le<32>(4096, false, true) != 0 || s.load_le<32>(4100, false, true) != end) return 11;
      continue;
    }
    if (s.stop != end || s.sp != 16384 || s.x30 != 30) return 12;
    for (unsigned i = 0; i < 4; ++i)
      if (s.load_le<32>(4096 + 4 * i, false, true) != expected[test][i] ||
          s.load_le<32>(3072 + 4 * i, false, true) != end) return 13;
  }
  DispatchState initial{};
  initial.sp = 16384;
  initial.x0 = 256;
  initial.x1 = 512;
  initial.x2 = visitor;
  initial.store_le<64>(256 + 16, 1024, false, true);
  initial.store_le<32>(256 + 28, 3, false, true);
  initial.store_le<32>(1024, 11, false, true);
  initial.store_le<32>(1028, ~0u, false, true);
  initial.store_le<32>(1032, 17, false, true);
  initial.store_le<64>(512, ~0ull, false, true);
  initial.accesses = 0;
  for (unsigned mode = 0; mode < 6; ++mode) {
    auto state = initial;
    state.x2 = VisitEnvironment::target;
    if (mode == 5) state.store_le<32>(284, 0, false, true);
    VisitEnvironment env{mode};
    try {
      open_summary(state, env);
      if (mode == 4) return 21;
    } catch (int error) {
      if (mode != 4 || error != 4) return 22;
    }
    constexpr unsigned counts[] = {2, 3, 1, 1, 1, 0};
    if (env.visits != counts[mode] || env.returned != (mode != 3 && mode != 4) ||
        state.load_le<32>(512, false, true) != counts[mode] ||
        state.load_le<32>(516, false, true) != 0 ||
        state.load_le<32>(1028, false, true) != (mode == 1 ? 13u : ~0u) ||
        state.load_le<32>(1032, false, true) != (mode == 2 ? ~0u : 17u)) return 23;
  }
  auto normal = initial;
  recovered_summary(normal);
  const auto count = normal.accesses;
  if (normal.stop != ~0u || normal.invalid || normal.sp != initial.sp || normal.x30 != initial.x30 ||
      normal.load_le<32>(512, false, true) != 2 || normal.load_le<32>(516, false, true) != 17 ||
      normal.load_le<32>(520, false, true) != 28 ||
      normal.load_le<32>(524, false, true) != ((11u * 257) ^ (2u * 65537) ^ (17u * 257))) return 1;

  auto unknown = initial;
  unknown.x2 ^= 1ull << 48;
  recovered_summary(unknown);
  if (unknown.invalid || unknown.stop != call_offset || unknown.x30 != initial.x30 ||
      unknown.load_le<64>(512, false, true) != 0) return 2;

  // Cover a complete save pair, including the topmost preserved register.
  auto overlap = initial;
  overlap.x1 = initial.sp - 16;
  recovered_summary(overlap);
  if (overlap.stop != ~0u || !overlap.invalid || overlap.sp != initial.sp) return 3;

  // Faults in both the receiver and visitor must bypass the normal return check.
  for (unsigned i = 0; i < count; ++i) {
    auto state = initial;
    state.fault = i;
    try {
      recovered_summary(state);
      return 4;
    } catch (int fault) {
      if (fault != 1 || state.invalid || state.stop != ~0u || state.accesses != i + 1) return 5;
    }
  }
}
