// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

int main() {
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
  return 0;
}
