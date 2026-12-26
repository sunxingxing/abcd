// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/artifact/frontend.h"
#include "abcd/ir/high_product.h"
#include "parameter_origin.h"
#include "scalar_transfer.h"

namespace abcd::native::detail {
// Physical interpretations and the normal result use independent domains.
// Losing the complete word kills its expression but can leave a low-word
// parameter origin usable by a later instruction.
struct ProductOrigin {
  using Expression = ir::HighProductExpression;
  ParameterOrigin parameter{};
  Expression expression{};

  static ProductOrigin Zero() { return {ParameterOrigin::Zero(), Expression::Zero()}; }
  static ProductOrigin Entry(unsigned slot) {
    const auto input = ParameterOrigin::Entry(slot);
    return {input, input.Known() ? Expression::Input(slot) : Expression{}};
  }
  bool Known() const { return parameter.Known() || expression.Known(); }
  bool operator==(const ProductOrigin&) const = default;

  ProductOrigin LowBits(unsigned bits) const {
    const auto low = parameter.LowBits(bits);
    if (low.IsZero()) return Zero();
    return {low, bits == 64 ? expression : Expression{}};
  }

  bool Merge(const ProductOrigin& other) {
    const bool changed = parameter.Merge(other.parameter);
    if (!expression.Known() || expression == other.expression) return changed;
    expression = {};
    return true;
  }

  // Evaluate lifted operations only. Operands refer to the pre-write state,
  // including a multiply whose destination is its accumulator.
  template <class Read>
  static Expression Evaluate(const Operation& op, const RegisterRoles& roles, Read read) {
    if (op.bits != 64 || op.left_extension.width || op.right_extension.width ||
        op.distance || op.immediate || !ScalarTransfer::Describe(op, roles)) return {};
    const auto left = read(op.left);
    if (op.op == Op::kSignedField || op.op == Op::kUnsignedField) {
      if (op.field.source != 63 || op.field.width != 1 || op.field.destination) return {};
      return op.op == Op::kSignedField ? left.SignMask() : left.SignBit();
    }
    const auto right = read(op.right);
    switch (op.op) {
      case Op::kUnsignedMultiplyHigh:
      case Op::kSignedMultiplyHigh:
        return left.High(right, op.op == Op::kSignedMultiplyHigh);
      case Op::kMultiplyAdd: return read(op.extra).Add(left.Multiply(right));
      case Op::kMultiplySub: return read(op.extra).Subtract(left.Multiply(right));
      case Op::kAdd: return left.Add(right);
      case Op::kSub: return left.Subtract(right);
      case Op::kAnd: return left.And(right);
      default: return {};
    }
  }
};

// A reachable but unproved exit vetoes a result. Blocks without a terminal
// and unreachable blocks contribute no observation.
struct ProductExit {
  bool reached = false;
  std::optional<artifact::HighProductResult> result;

  void Record(ProductOrigin value) {
    reached = true;
    const auto proven = value.expression.Result();
    if (proven)
      result = artifact::HighProductResult{static_cast<std::uint8_t>(proven->first),
                                           static_cast<std::uint8_t>(proven->second),
                                           proven->is_signed};
    else result.reset();
  }

  void Include(const ProductExit& other) {
    if (!other.reached) return;
    if (!reached) *this = other;
    else if (result != other.result) result.reset();
  }
};
}  // namespace abcd::native::detail
