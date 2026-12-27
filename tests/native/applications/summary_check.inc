// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

int main() {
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
