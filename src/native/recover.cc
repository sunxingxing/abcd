// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/operation.h"

namespace abcd::native {
bool Branch(Op op) {
  return op == Op::kBranch || op == Op::kZero || op == Op::kNonzero ||
         op == Op::kBitClear || op == Op::kBitSet || op == Op::kConditional;
}

Decoded DecodeWord(artifact::Bytes code, std::size_t at, Decoder decode) {
  if (at > code.size() || code.size() - at < 4)
    return Failure{at, "instruction_extent", artifact::Stage::kControl};
  std::uint32_t word = 0;
  for (unsigned j = 0; j < 4; ++j)
    word |= std::uint32_t{code[at + j]} << (8 * j);
  return decode(word, at);
}
}  // namespace abcd::native
