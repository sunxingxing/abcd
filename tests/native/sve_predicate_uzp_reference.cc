// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// Independent test oracle for predicate UZP. Built with general registers
// only, so it does not execute the disputed QEMU helper. Each loop copies
// one whole predicate element, bit by bit, from the even/odd subsequence.
extern "C" void reference_uzp(const unsigned char* left, const unsigned char* right,
                              unsigned char* result, unsigned bytes, unsigned group_bits,
                              unsigned part) {
  for (unsigned byte = 0; byte < bytes; ++byte) result[byte] = 0;
  unsigned to = 0;
  for (unsigned side = 0; side < 2; ++side) {
    const unsigned char* source = side ? right : left;
    for (unsigned from = part * group_bits; from < bytes * 8; from += 2 * group_bits) {
      for (unsigned bit = from; bit < from + group_bits; ++bit, ++to) {
        if (source[bit / 8] & (1u << (bit % 8)))
          result[to / 8] |= static_cast<unsigned char>(1u << (to % 8));
      }
    }
  }
}
