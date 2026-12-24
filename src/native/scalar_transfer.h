// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>

#include "abcd/native/operation.h"

namespace abcd::native::detail {
// Operands are read before any destination write. The same description
// drives slice selection, SSA uses and concrete address propagation.
struct ScalarTransfer {
  unsigned first = 0, second = 0, count = 0;

  static bool BitFieldTransfer(Op op) {
    return op == Op::kUnsignedField || op == Op::kSignedField ||
           op == Op::kMergeField;
  }
  static bool ReadsOldField(const Operation& op) {
    return op.op == Op::kMergeField && op.field.width != op.bits;
  }

  static std::optional<ScalarTransfer> Describe(const Operation& op,
                                                const RegisterRoles& roles) {
    if (!op.GeneralData() || op.left_view != RegisterView::kGeneral ||
        (op.bits != 32 && op.bits != 64) || op.symbolic_pc ||
        op.left_extension.width || op.right_extension.width > op.bits ||
        op.distance >= op.bits)
      return {};
    if (BitFieldTransfer(op.op)) {
      const auto [source, destination, width] = op.field;
      if (!width || source + width > op.bits || destination + width > op.bits ||
          op.left >= roles.size || op.dst >= roles.size)
        return {};
      return ScalarTransfer{op.left, op.dst, ReadsOldField(op) ? 2u : 1u};
    }
    switch (op.op) {
      case Op::kConstant:
        return ScalarTransfer{};
      case Op::kInsert:
        return ScalarTransfer{op.dst, 0, 1};
      case Op::kAdd:
      case Op::kSub:
      case Op::kOr:
      case Op::kXor:
      case Op::kAnd:
      case Op::kAndNot:
      case Op::kOrNot:
      case Op::kXorNot:
        if (op.left >= roles.size || (!op.immediate && op.right >= roles.size))
          return {};
        return ScalarTransfer{op.left, op.right, op.immediate ? 1u : 2u};
      default:
        return {};
    }
  }

  static bool Copy(const Operation& op, const RegisterRoles& roles) {
    return op.op == Op::kOr && !op.immediate && op.bits == 64 &&
           op.left == roles.zero && !op.distance && !op.right_extension.width;
  }

  // A section-relative address retains its base only through a full-width
  // identity or an immediate displacement. Absolute bit arithmetic requires
  // a known load address.
  static bool PreservesBase(const Operation& op, const RegisterRoles& roles) {
    return (Copy(op, roles) && op.right != roles.zero) ||
           (op.bits == 64 && op.immediate &&
            (op.op == Op::kAdd || op.op == Op::kSub) && op.left != roles.zero);
  }

  static std::uint64_t RightOperand(const Operation& op, std::uint64_t right) {
    const auto mask = op.bits == 32 ? std::uint64_t{UINT32_MAX} : UINT64_MAX;
    const auto extend = [](std::uint64_t x, unsigned width, bool sign) {
      const auto high = std::uint64_t{1} << (width - 1);
      x &= high | (high - 1);
      return sign ? (x ^ high) - high : x;
    };
    const auto shift = op.distance;
    if (op.immediate)
      right = op.value;
    else if (const auto ext = op.right_extension; ext.width)
      right = extend(right, ext.width, ext.sign) << shift;
    else if (shift) {
      right &= mask;
      switch (op.shift) {
        case Shift::kLeft:
          right <<= shift;
          break;
        case Shift::kRight:
          right >>= shift;
          break;
        case Shift::kArithmetic:
          right = extend(right >> shift, op.bits - shift, true);
          break;
        case Shift::kRotate:
          right = (right >> shift) | (right << (op.bits - shift));
          break;
      }
    }
    return right;
  }

  static std::uint64_t Evaluate(const Operation& op, std::uint64_t left,
                                std::uint64_t right) {
    const auto mask = op.bits == 32 ? std::uint64_t{UINT32_MAX} : UINT64_MAX;
    if (op.op == Op::kConstant) return op.value & mask;
    if (op.op == Op::kInsert)
      return ((left & ~(std::uint64_t{0xffff} << op.distance)) | op.value) &
             mask;
    if (BitFieldTransfer(op.op)) {
      const auto [source, destination, width] = op.field;
      const auto field_mask = UINT64_MAX >> (64 - width);
      auto field = (left >> source) & field_mask;
      if (op.op == Op::kSignedField) {
        const auto sign = std::uint64_t{1} << (width - 1);
        field = (field ^ sign) - sign;
      }
      const auto kept =
          ReadsOldField(op) ? right & ~(field_mask << destination) : 0;
      return ((field << destination) | kept) & mask;
    }
    right = RightOperand(op, right);
    switch (op.op) {
      case Op::kAdd:
        return (left + right) & mask;
      case Op::kSub:
        return (left - right) & mask;
      case Op::kOr:
        return (left | right) & mask;
      case Op::kAnd:
        return (left & right) & mask;
      case Op::kXor:
        return (left ^ right) & mask;
      case Op::kOrNot:
        return (left | ~right) & mask;
      case Op::kAndNot:
        return (left & ~right) & mask;
      case Op::kXorNot:
        return (left ^ ~right) & mask;
      default:
        throw std::logic_error("invalid scalar transfer");
    }
  }
};
}  // namespace abcd::native::detail
