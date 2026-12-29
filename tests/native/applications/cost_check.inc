// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

int main() {
  // An indirect call nested in a direct callee. No edge means no target
  // check. An unknown target on a taken edge must stop both continuations.
  for (unsigned trial = 0; trial < 3; ++trial) {
    RegisterState s;
    s.sp = 16384;
    s.x0 = 256;
    s.x1 = 512;
    s.x2 = 0;
    s.x3 = trial ? 0 : costs[0];
    s.store_le<64>(256, 768, false, true);
    s.store_le<64>(264, 1024, false, true);
    s.store_le<64>(512, 2048, false, true);
    s.store_le<64>(520, 3072, false, true);
    s.store_le<64>(528, 4096, false, true);
    s.store_le<32>(540, 2, false, true);
    s.store_le<32>(768, trial == 2 ? ~0u : 0u, false, true);
    s.store_le<32>(772, ~0u, false, true);
    s.store_le<32>(1024, 1, false, true);
    s.store_le<32>(1028, 7, false, true);
    s.store_le<32>(1036, ~0u, false, true);
    if (run_paths(s) != (trial != 1)) return 11;
    if (trial == 1 ? s.sp >= 16384 - 64 || s.x0 != 1024 : s.sp != 16384 || s.x30 != 30) return 12;
    if (s.load_le<32>(4096, false, true) != 0 ||
        s.load_le<32>(4100, false, true) != (trial ? ~0u : 7u)) return 13;
  }
  for (unsigned trial = 0; trial < 5; ++trial) {
    CostState s;
    s.sp = 16384;
    s.x30 = 30;
    s.x0 = 256;
    s.x1 = 512;
    s.x2 = 10;
    s.x3 = costs[trial == 4 ? 0 : trial];
    // The final trial redirects a distance write into the saved link of
    // the first checked callee. It must stop before the outer epilogue.
    const u64 distance = trial == 4 ? s.sp - 64 - 8 : 1024;
    s.store_le<64>(256, 768, false, true);
    s.store_le<64>(264, 896, false, true);
    s.store_le<64>(272, distance, false, true);
    s.store_le<32>(280, 0, false, true);
    s.store_le<32>(284, 1, false, true);
    s.store_le<32>(512, 0, false, true);
    s.store_le<32>(516, 5, false, true);
    s.store_le<32>(520, 2, false, true);
    s.store_le<32>(896, ~0u, false, true);
    s.store_le<32>(distance, ~0u, false, true);
    run_cost(s);
    if (trial == 3) {
      if (s.stop != site || s.invalid || s.x30 != 30 || s.load_le<32>(280, false, true)) return 1;
    } else if (trial == 4) {
      if (!s.invalid || s.stop != ~0u || s.sp != 16384 - 64 || s.x30 != 15) return 2;
    } else {
      const u32 expected[] = {15, 23, ~0u};
      if (s.stop != ~0u || s.invalid || s.sp != 16384 || s.x30 != 30 ||
          s.x0 != (trial != 2) || s.load_le<32>(280, false, true) != (trial != 2) ||
          s.load_le<32>(1024, false, true) != expected[trial]) return 3;
    }
  }
  // Normal visits, unknown address, field alias with the target slot,
  // visitor save corruption and an empty iteration space.
  for (unsigned trial = 0; trial < 5; ++trial) {
    CostState s;
    s.sp = 16384;
    s.x30 = 30;
    s.x0 = 256;
    // Place the target in the upper half of the result. The result pointer
    // itself lives at frame +16 and must stay intact during initialization.
    s.x1 = trial == 2 ? s.sp - 48 : trial == 3 ? s.sp - 48 - 16 : 512;
    s.x2 = trial == 1 ? visitor ^ (1ull << 48) : visitor;
    s.store_le<64>(272, 1024, false, true);
    s.store_le<32>(284, trial == 4 ? 0 : 3, false, true);
    s.store_le<32>(1024, 11, false, true);
    s.store_le<32>(1028, ~0u, false, true);
    s.store_le<32>(1032, 17, false, true);
    run_summary(s);
    if (trial == 1 || trial == 2) {
      if (s.stop != visit_site || s.invalid || s.x30 != 30 ||
          s.x8 != (trial == 2 ? 0 : visitor ^ (1ull << 48))) return 4;
    } else if (trial == 3) {
      if (!s.invalid || s.stop != ~0u || s.sp != 16384 - 48) return 5;
    } else if (s.stop != ~0u || s.invalid || s.sp != 16384 || s.x30 != 30 ||
               s.load_le<32>(512, false, true) != (trial ? 0u : 2u) ||
               s.load_le<32>(516, false, true) != (trial ? 0u : 17u) ||
               s.load_le<32>(520, false, true) != (trial ? 0u : 28u) ||
               s.load_le<32>(524, false, true) != (trial ? 0u : (11u * 257) ^ (2u * 65537) ^ (17u * 257)))
      return 6;
  }
  return 0;
}
