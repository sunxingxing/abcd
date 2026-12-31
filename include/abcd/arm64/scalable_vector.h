// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/arm64/scalable_predicate.h"
#include "abcd/native/vector_layout.h"

namespace abcd::arm64 {
// Logical register bytes run from least significant to most significant.
// State owns Z and its V alias. A write consumes the entire active span.
using ScalableBytes = std::array<std::uint8_t, kMaxScalableVectorBits / 8>;

template <class State>
void BroadcastScalable(State& state, unsigned vector_bits, unsigned zd, unsigned element_bits,
                       std::uint64_t value) {
  ScalablePredicateBytes(vector_bits);
  const auto width = PredicateElementBits(element_bits);
  ScalableBytes result;
  for (unsigned i = 0; i < vector_bits / 8; ++i)
    result[i] = static_cast<std::uint8_t>(value >> (8 * (i % width)));
  state.write_sve_vector(zd, std::span<const std::uint8_t>(result.data(), vector_bits / 8));
}

struct ScalableVectorAddress {
  std::uint64_t base;
  std::int64_t byte_offset;
  unsigned element_bytes;
  bool stack, store, any_active, big_endian;
  constexpr bool TagChecked() const { return !stack; }
};

namespace detail {
// The context checks SP (including the implementation choice for an
// empty mask), forms the address and converts each memory element to or
// from a scalar using target byte order. No inactive lane requests data.
template <bool Store, bool SignExtend, class State>
void TransferScalableVector(State& state, unsigned vector_bits, unsigned zt, unsigned pg,
                            unsigned element_bits, unsigned memory_bits, std::uint64_t base,
                            int multiplier, bool stack, bool big_endian) {
  const auto width = PredicateElementBits(element_bits);
  const auto bytes = PredicateElementBits(memory_bits);
  static_assert(!Store || !SignExtend);
  if (width < bytes || (SignExtend && width == bytes) || multiplier < -8 || multiplier > 7)
    throw std::invalid_argument("invalid SVE contiguous transfer");
  ScalablePredicateBytes(vector_bits);
  const auto mask = ScalablePredicate::FromBytes(vector_bits, state.read_sve_predicate(pg, vector_bits));
  const auto lanes = vector_bits / element_bits;
  const auto active = [&](unsigned lane) {
    const auto bit = lane * width;
    return (mask.Bytes()[bit / 8] & (1u << (bit % 8))) != 0;
  };
  const bool any = ScalablePredicatePair(vector_bits, mask.Bytes(), mask.Bytes()).CountActive(element_bits) != 0;
  const auto access = state.begin_sve_vector_memory(ScalableVectorAddress{
      base, std::int64_t{multiplier} * lanes * bytes, bytes, stack, Store, any, big_endian});
  ScalableBytes data{};
  if constexpr (Store) {
    if (!any) return;
    const std::span<const std::uint8_t> source = state.read_sve_vector(zt, vector_bits);
    if (source.size() != vector_bits / 8) throw std::invalid_argument("wrong active SVE vector size");
    std::ranges::copy(source, data.begin());
  }
  const auto sequence = native::PredicatedVectorSequence(memory_bits);
  for (unsigned i = 0; i < lanes; ++i) {
    const auto step = sequence.ActiveLane(i, lanes, active(i));
    if (!step) continue;
    if constexpr (Store) {
      std::uint64_t value = 0;
      for (unsigned j = 0; j < bytes; ++j)
        value |= std::uint64_t{data[i * width + j]} << (8 * j);
      state.store_sve_element(access, step->offset, value);
    } else {
      const std::uint64_t value = state.load_sve_element(access, step->offset);
      for (unsigned j = 0; j < bytes; ++j)
        data[i * width + j] = static_cast<std::uint8_t>(value >> (8 * j));
      if constexpr (SignExtend) {
        if (data[i * width + bytes - 1] & 0x80)
          std::fill_n(data.begin() + i * width + bytes, width - bytes, std::uint8_t{0xff});
      }
    }
  }
  // Inactive lanes remain zero even for signed loads.
  if constexpr (!Store)
    state.write_sve_vector(zt, std::span<const std::uint8_t>(data.data(), vector_bits / 8));
}
}  // namespace detail

template <bool SignExtend = false, class State>
void LoadScalableVector(State& state, unsigned vector_bits, unsigned zt, unsigned pg,
                        unsigned element_bits, unsigned memory_bits, std::uint64_t base,
                        int multiplier, bool stack, bool big_endian) {
  detail::TransferScalableVector<false, SignExtend>(state, vector_bits, zt, pg, element_bits,
                                                  memory_bits, base, multiplier, stack, big_endian);
}

template <class State>
void StoreScalableVector(State& state, unsigned vector_bits, unsigned zt, unsigned pg,
                         unsigned element_bits, unsigned memory_bits, std::uint64_t base,
                         int multiplier, bool stack, bool big_endian) {
  detail::TransferScalableVector<true, false>(state, vector_bits, zt, pg, element_bits,
                                             memory_bits, base, multiplier, stack, big_endian);
}
}  // namespace abcd::arm64
