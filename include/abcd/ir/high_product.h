// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <optional>
#include <utility>

namespace abcd::ir {
// Full 64-bit values only. A caller must invalidate the expression on
// truncation or any transformation not proved by the operations below.
class HighProductExpression {
 public:
  struct Product {
    unsigned first, second;
    bool is_signed;
    constexpr bool operator==(const Product&) const = default;
  };

  constexpr HighProductExpression() = default;
  constexpr bool operator==(const HighProductExpression&) const = default;
  constexpr bool Known() const { return kind_ != Kind::kUnknown; }

  static constexpr HighProductExpression Zero() { return {Kind::kZero, 0}; }
  static constexpr HighProductExpression Input(unsigned slot) {
    if (slot > UINT8_MAX) return {};
    return {Kind::kInput, static_cast<std::uint8_t>(slot)};
  }
  constexpr HighProductExpression SignBit() const {
    if (kind_ == Kind::kZero || kind_ == Kind::kBit) return Zero();
    if (kind_ == Kind::kInput || kind_ == Kind::kMask) return {Kind::kBit, first_};
    return {};
  }
  constexpr HighProductExpression SignMask() const {
    if (kind_ == Kind::kZero || kind_ == Kind::kBit) return Zero();
    if (kind_ == Kind::kInput || kind_ == Kind::kMask) return {Kind::kMask, first_};
    return {};
  }
  constexpr HighProductExpression High(HighProductExpression other, bool is_signed) const {
    if (kind_ == Kind::kZero || other.kind_ == Kind::kZero) return Zero();
    if (kind_ != Kind::kInput || other.kind_ != Kind::kInput) return {};
    const int correction = is_signed ? -1 : 0;
    return Terms(first_, other.first_, 1, correction, correction);
  }
  constexpr HighProductExpression Multiply(HighProductExpression other) const {
    if (kind_ == Kind::kZero || other.kind_ == Kind::kZero) return Zero();
    if (kind_ == Kind::kInput) return other.Correction(first_);
    if (other.kind_ == Kind::kInput) return Correction(other.first_);
    return {};
  }
  constexpr HighProductExpression And(HighProductExpression other) const {
    if (kind_ == Kind::kZero || other.kind_ == Kind::kZero) return Zero();
    // Only an all-bits mask selects the complete factor.
    if (kind_ == Kind::kMask && other.kind_ == Kind::kInput)
      return Terms(first_, other.first_, 0, 1, 0);
    if (other.kind_ == Kind::kMask && kind_ == Kind::kInput)
      return Terms(other.first_, first_, 0, 1, 0);
    return {};
  }
  constexpr HighProductExpression Add(HighProductExpression other) const {
    return Combine(other, 1);
  }
  constexpr HighProductExpression Subtract(HighProductExpression other) const {
    return Combine(other, -1);
  }
  constexpr std::optional<Product> Result() const {
    if (kind_ != Kind::kTerms || high_ != 1) return {};
    if (!left_ && !right_) return Product{first_, second_, false};
    if (first_ == second_ ? left_ == -2 : left_ == -1 && right_ == -1)
      return Product{first_, second_, true};
    return {};
  }

 private:
  enum class Kind : std::uint8_t { kUnknown, kZero, kInput, kBit, kMask, kTerms };
  constexpr HighProductExpression(Kind kind, std::uint8_t slot)
      : kind_(kind), first_(slot) {}

  // In the ring modulo 2^64, for sign bits s(x) in {0,1}, use the basis
  // unsigned_high(a,b), s(a)*b, s(b)*a. A signed high half subtracts
  // both corrections. For a square the two correction terms coincide.
  static constexpr HighProductExpression Terms(std::uint8_t a, std::uint8_t b,
                                               int high, int left, int right) {
    if (a > b) {
      std::swap(a, b);
      std::swap(left, right);
    }
    if (a == b) {
      left += right;
      right = 0;
    }
    if (!high && !left && !right) return Zero();
    const auto fits = [](int value) { return value >= INT8_MIN && value <= INT8_MAX; };
    if (!fits(high) || !fits(left) || !fits(right)) return {};
    HighProductExpression result{Kind::kTerms, a};
    result.second_ = b;
    result.high_ = static_cast<std::int8_t>(high);
    result.left_ = static_cast<std::int8_t>(left);
    result.right_ = static_cast<std::int8_t>(right);
    return result;
  }
  constexpr HighProductExpression Correction(std::uint8_t factor) const {
    if (kind_ == Kind::kBit) return Terms(first_, factor, 0, 1, 0);
    if (kind_ == Kind::kMask) return Terms(first_, factor, 0, -1, 0);
    return {};
  }
  constexpr HighProductExpression Combine(HighProductExpression other, int sign) const {
    if (!Known() || !other.Known()) return {};
    if (other.kind_ == Kind::kZero) return *this;
    if (kind_ == Kind::kZero) {
      if (sign == 1) return other;
      if (other.kind_ == Kind::kBit) return {Kind::kMask, other.first_};
      if (other.kind_ == Kind::kMask) return {Kind::kBit, other.first_};
      if (other.kind_ != Kind::kTerms) return {};
      return Terms(other.first_, other.second_, -other.high_, -other.left_, -other.right_);
    }
    if (sign == -1 && *this == other) return Zero();
    if (kind_ != Kind::kTerms || other.kind_ != Kind::kTerms ||
        first_ != other.first_ || second_ != other.second_) return {};
    return Terms(first_, second_, high_ + sign * other.high_,
                 left_ + sign * other.left_, right_ + sign * other.right_);
  }

  Kind kind_ = Kind::kUnknown;
  std::uint8_t first_ = 0, second_ = 0;
  std::int8_t high_ = 0, left_ = 0, right_ = 0;
};
}  // namespace abcd::ir
