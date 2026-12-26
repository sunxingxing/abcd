// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/arm64/scalable_predicate.h"
#include "abcd/native/predicate_memory.h"

namespace abcd::arm64 {
struct ScalablePredicateAddress {
  std::uint64_t base;
  std::int64_t byte_offset;
  bool stack;
  bool store;
  constexpr bool TagChecked() const { return !stack; }
  constexpr bool BaseAligned() const { return !(base & 1); }
};

inline ir::MemorySequence ScalablePredicateMemorySteps(unsigned vector_bits) {
  // Valid SVE lengths yield 2..32 steps of one byte. No overflow or empty
  // count is possible after this check.
  return *native::kScalablePredicateMemorySequence.BindCount(ScalablePredicateBytes(vector_bits));
}

// vector_bits is from the instruction's checked execution-state read.
// begin_sve_predicate_memory owns translation of the base and scaled
// displacement, checks SP/base alignment, and creates the target access
// descriptor. It transfers no data. Byte callbacks increment within that
// same address domain and perform the requested (possibly tagged) access.
template <class State>
void LoadScalablePredicate(State& state, unsigned vector_bits, unsigned pt,
                           std::uint64_t base, int multiplier, bool stack) {
  const auto steps = ScalablePredicateMemorySteps(vector_bits);
  const auto access = state.begin_sve_predicate_memory(ScalablePredicateAddress{
      base, std::int64_t{multiplier} * steps.Bytes(), stack, false});
  std::array<std::uint8_t, kMaxScalablePredicateBytes> result{};
  for (unsigned i = 0; i < steps.count; ++i) {
    const auto byte = steps.At(i)->offset;
    result[byte] = state.load_sve_predicate_byte(access, byte);
  }
  state.write_sve_predicate(pt, ScalablePredicate::FromBytes(vector_bits,
                                                             {result.data(), steps.count}));
}

template <class State>
void StoreScalablePredicate(State& state, unsigned vector_bits, unsigned pt,
                            std::uint64_t base, int multiplier, bool stack) {
  const auto steps = ScalablePredicateMemorySteps(vector_bits);
  const auto access = state.begin_sve_predicate_memory(ScalablePredicateAddress{
      base, std::int64_t{multiplier} * steps.Bytes(), stack, true});
  const auto saved = ScalablePredicate::FromBytes(vector_bits, state.read_sve_predicate(pt, vector_bits));
  const auto source = saved.Bytes();
  for (unsigned i = 0; i < steps.count; ++i) {
    const auto byte = steps.At(i)->offset;
    state.store_sve_predicate_byte(access, byte, source[byte]);
  }
}
}  // namespace abcd::arm64
