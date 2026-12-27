// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// Replay the application's key stream through the recovered entry. The oracle
// keeps array indices, independent of the generated code's pointer arithmetic.
int main() {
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
}
