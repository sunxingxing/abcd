// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <type_traits>

#include "abcd/arm64/scalable_vector_length.h"
#include "abcd/native/predicate_logic.h"
#include "abcd/native/vector_layout.h"

namespace abcd::arm64 {
inline unsigned ScalablePredicateBytes(
    unsigned vector_bits,
    std::initializer_list<std::span<const std::uint8_t>> inputs = {}) {
  if (vector_bits < kMinScalableVectorBits || vector_bits > kMaxScalableVectorBits ||
      vector_bits % kMinScalableVectorBits)
    throw std::invalid_argument("invalid SVE vector length");
  const auto bytes = vector_bits / 64;
  for (const auto input : inputs)
    if (input.size() != bytes)
      throw std::invalid_argument("wrong active SVE predicate size");
  return bytes;
}

inline unsigned PredicateElementBits(unsigned element_bits) {
  if (element_bits < 8 || element_bits > 64 || !std::has_single_bit(element_bits))
    throw std::invalid_argument("invalid SVE predicate element width");
  return element_bits / 8;
}

// Borrow both active register views for this instruction only.
class ScalablePredicatePair {
 public:
  ScalablePredicatePair(unsigned vector_bits, std::span<const std::uint8_t> mask,
                        std::span<const std::uint8_t> operand)
      : mask_(mask), operand_(operand) {
    (void)ScalablePredicateBytes(vector_bits, {mask, operand});
  }

  unsigned CountActive(unsigned element_bits) const {
    const auto group_bits = PredicateElementBits(element_bits);
    // The stride divides eight, so each byte has the same element starts.
    const auto lanes = 0xffu / ((1u << group_bits) - 1);
    unsigned count = 0;
    for (std::size_t i = 0; i < mask_.size(); ++i)
      count += std::popcount(lanes & mask_[i] & operand_[i]);
    return count;
  }

  struct Flags { bool n = false, z = true, c = true; };
  // PTEST has byte elements. PNEXT only tests element-start bits.
  Flags Test(unsigned element_bits = 8) const {
    const auto lanes = 0xffu / ((1u << PredicateElementBits(element_bits)) - 1);
    Flags flags;
    bool seen = false;
    for (std::size_t i = 0; i < mask_.size(); ++i) {
      const auto active = lanes & mask_[i];
      if (!active) continue;
      const auto matches = active & operand_[i];
      if (!seen) flags.n = (matches & (1u << std::countr_zero(active))) != 0;
      seen = true;
      flags.z = flags.z && !matches;
      flags.c = !(matches & std::bit_floor(active));
    }
    return flags;
  }

 private:
  std::span<const std::uint8_t> mask_, operand_;
};

// A value in architectural bit order, independent of target memory order.
// Only the active bytes belong to the predicate register.
class ScalablePredicate {
 public:
  // Width zero clears the predicate. Otherwise select the first N elements,
  // placing a bit at the first byte of each (one predicate bit per vector byte).
  static ScalablePredicate Initialize(unsigned vector_bits, unsigned element_bits,
                                      unsigned pattern) {
    ScalablePredicate result;
    result.size_ = ScalablePredicateBytes(vector_bits);
    if (element_bits) {
      const auto group_bits = PredicateElementBits(element_bits);
      const auto count = CountScalableElements(vector_bits, element_bits, pattern, 1);
      result.FillPrefix(group_bits, count);
    }
    return result;
  }
  // Bias signed inputs into unsigned order. An inclusive maximum admits
  // every value, even after the architectural counter wraps.
  template<class Integer, bool Inclusive>
  static ScalablePredicate While(unsigned vector_bits, unsigned element_bits,
                                 std::make_unsigned_t<Integer> first,
                                 std::make_unsigned_t<Integer> limit) {
    static_assert(sizeof(Integer) == 4 || sizeof(Integer) == 8);
    ScalablePredicate result;
    result.size_ = ScalablePredicateBytes(vector_bits);
    const auto group_bits = PredicateElementBits(element_bits);
    const auto lanes = vector_bits / element_bits;
    if constexpr (std::is_signed_v<Integer>) {
      constexpr auto sign = std::make_unsigned_t<Integer>{1} << (sizeof(Integer) * 8 - 1);
      first ^= sign;
      limit ^= sign;
    }
    if (first <= limit) {
      const auto distance = limit - first;
      const bool all = Inclusive && limit == std::numeric_limits<decltype(limit)>::max();
      result.FillPrefix(group_bits, all || distance >= lanes ? lanes
                                                            : static_cast<unsigned>(distance) + Inclusive);
    }
    return result;
  }
  bool LastActive(unsigned element_bits) const {
    return (bytes_[size_ - 1] & (1u << (8 - PredicateElementBits(element_bits)))) != 0;
  }
  // Return an owned result so a store may alias any of the borrowed inputs.
  static ScalablePredicate Logic(unsigned vector_bits, native::PredicateLogic op,
                                 std::span<const std::uint8_t> mask,
                                 std::span<const std::uint8_t> left,
                                 std::span<const std::uint8_t> right) {
    ScalablePredicate result;
    result.size_ = ScalablePredicateBytes(vector_bits, {mask, left, right});
    for (unsigned i = 0; i < result.size_; ++i)
      result.bytes_[i] = native::ApplyPredicateLogic(op, mask[i], left[i], right[i]);
    return result;
  }

  enum class Boundary { kBefore, kAfter };
  static ScalablePredicate Break(unsigned vector_bits, Boundary boundary,
                                 std::span<const std::uint8_t> mask,
                                 std::span<const std::uint8_t> source,
                                 std::optional<std::span<const std::uint8_t>> previous = std::nullopt) {
    ScalablePredicate result;
    result.size_ = ScalablePredicateBytes(vector_bits, {mask, source, previous.value_or(mask)});
    bool stopped = false;
    for (unsigned i = 0; i < result.size_; ++i) {
      unsigned active = stopped ? 0 : mask[i];
      if (const unsigned hits = active & source[i]) {
        const unsigned first = 1u << std::countr_zero(hits);
        active &= boundary == Boundary::kBefore ? first - 1 : 2 * first - 1;
        stopped = true;
      }
      // Merging still reads inactive bits beyond the break.
      if (previous) active |= (*previous)[i] & ~mask[i];
      result.bytes_[i] = static_cast<std::uint8_t>(active);
    }
    return result;
  }

  static ScalablePredicate First(unsigned vector_bits, std::span<const std::uint8_t> mask,
                                 std::span<const std::uint8_t> previous) {
    ScalablePredicate result;
    result.size_ = ScalablePredicateBytes(vector_bits, {mask, previous});
    std::copy(previous.begin(), previous.end(), result.bytes_.begin());
    for (unsigned i = 0; i < result.size_; ++i) {
      if (!mask[i]) continue;
      result.bytes_[i] |= 1u << std::countr_zero(mask[i]);
      break;
    }
    return result;
  }
  static ScalablePredicate Next(unsigned vector_bits, unsigned element_bits,
                                std::span<const std::uint8_t> mask,
                                std::span<const std::uint8_t> previous) {
    ScalablePredicate result;
    result.size_ = ScalablePredicateBytes(vector_bits, {mask, previous});
    const auto stride = PredicateElementBits(element_bits);
    // The last selected lane in the old destination determines the
    // starting point even when that lane is outside the governing mask.
    unsigned start = vector_bits / 8;
    while (start) {
      const auto bit = start - stride;
      if (previous[bit / 8] & (1u << (bit % 8))) break;
      start = bit;
    }
    for (auto bit = start; bit < vector_bits / 8; bit += stride) {
      const auto flag = 1u << (bit % 8);
      if (!(mask[bit / 8] & flag)) continue;
      result.bytes_[bit / 8] = static_cast<std::uint8_t>(flag);
      break;
    }
    return result;
  }

  static ScalablePredicate Unpack(unsigned vector_bits, bool upper,
                                  std::span<const std::uint8_t> input) {
    ScalablePredicate result;
    result.size_ = ScalablePredicateBytes(vector_bits, {input});
    const auto half = result.size_ / 2;
    // Each source nibble supplies four two-bit groups with clear high bits.
    constexpr std::array<std::uint8_t, 16> spread{
        0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15,
        0x40, 0x41, 0x44, 0x45, 0x50, 0x51, 0x54, 0x55};
    for (unsigned i = 0; i < half; ++i) {
      const auto byte = input[(upper ? half : 0) + i];
      result.bytes_[2 * i] = spread[byte & 15];
      result.bytes_[2 * i + 1] = spread[byte >> 4];
    }
    return result;
  }

  static ScalablePredicate Permute(unsigned vector_bits, unsigned element_bits,
                                   native::LanePermutation permutation,
                                   std::span<const std::uint8_t> left,
                                   std::span<const std::uint8_t> right = {}) {
    using Order = native::LanePermutation::Order;
    if (permutation.order == Order::kReverse && !permutation.offset && right.empty())
      right = left;
    else if (permutation.offset > 1 || (permutation.order != Order::kZip &&
        permutation.order != Order::kUnzip && permutation.order != Order::kTranspose))
      throw std::invalid_argument("invalid SVE predicate permutation");
    ScalablePredicate result;
    result.size_ = ScalablePredicateBytes(vector_bits, {left, right});
    const auto group_bits = PredicateElementBits(element_bits);
    const auto lanes = vector_bits / element_bits;
    const auto mask = (1u << group_bits) - 1;
    // Widths 1, 2, 4 and 8 never straddle a byte. Copy the entire group,
    // not just the bit used to test whether a lane is governed.
    for (unsigned i = 0; i < lanes; ++i) {
      const auto index = permutation(i, lanes);
      const auto source = index < lanes ? left : right;
      const auto from = (index % lanes) * group_bits;
      const auto to = i * group_bits;
      const auto group = (source[from / 8] >> (from % 8)) & mask;
      result.bytes_[to / 8] |= static_cast<std::uint8_t>(group << (to % 8));
    }
    return result;
  }
  static ScalablePredicate FromBytes(unsigned vector_bits, std::span<const std::uint8_t> input) {
    ScalablePredicate result;
    result.size_ = ScalablePredicateBytes(vector_bits, {input});
    std::copy(input.begin(), input.end(), result.bytes_.begin());
    return result;
  }
  std::span<const std::uint8_t> Bytes() const & { return {bytes_.data(), size_}; }
  std::span<const std::uint8_t> Bytes() const && = delete;

 private:
  ScalablePredicate() = default;
  void FillPrefix(unsigned group_bits, unsigned count) {
    for (unsigned lane = 0; lane < count; ++lane) {
      const auto bit = lane * group_bits;
      bytes_[bit / 8] |= std::uint8_t{1} << (bit % 8);
    }
  }
  std::array<std::uint8_t, kMaxScalablePredicateBytes> bytes_{};
  unsigned size_ = 0;
};
}  // namespace abcd::arm64
