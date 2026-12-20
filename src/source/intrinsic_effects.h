// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_INTRINSIC_EFFECTS_H_
#define ABCD_SOURCE_INTRINSIC_EFFECTS_H_

#include "abcd/source/source_contract.h"
#include "expression_observation.h"
#include <memory_resource>
#include <vector>

namespace abcd::source {
// Memoize only NormalValueEffects on the frozen syntax arena. Never store
// projected retention, a raw proof intersection, TDZ or an executable edge.
// A different resource contract (notably parameter initialization) evaluates
// independently, leaving the ordinary row intact.
class IntrinsicEffectsIndex {
 public:
  explicit IntrinsicEffectsIndex(const FunctionTree& tree, std::pmr::memory_resource* memory)
      : tree_(tree), rows_(memory) {}

  SourceEffects Resolve(const FunctionTree& tree, ExprId id,
                        std::span<const analysis::ValueKinds> kinds,
                        ResourceFailureScope resources,
                        analysis::ValueKinds captured = analysis::ValueKinds::Language()) {
    const auto& node = tree.expressions[id.value].expression;
    if (&tree != &tree_ || resources != kSourceResourceFailures || kinds.empty())
      return NormalValueEffects(node, kinds, resources, captured);
    auto& row = Get(id);
    analysis::ValueKinds left, right;
    switch (row.inputs) {
      case Inputs::kUnary:
        left = kinds[std::get<UnaryExpr>(node).operand.value];
        break;
      case Inputs::kBinary: {
        const auto& binary = std::get<BinaryExpr>(node);
        left = kinds[binary.left.value];
        right = kinds[binary.right.value];
        break;
      }
      case Inputs::kCaptured:
        left = captured;
        break;
      default:
        if (row.valid) return row.output;
        break;
    }
    if (!row.valid || row.left != left || row.right != right) {
      row.output = NormalValueEffects(node, kinds, resources, captured);
      row.left = left;
      row.right = right;
      row.valid = true;
    }
    return row.output;
  }

  // Readiness and revocation remain independent of kind sensitivity.
  bool NeedsOperands(ExprId id) { return Get(id).inputs != Inputs::kAggregate; }
  bool ReadsKinds(ExprId id) {
    const auto inputs = Get(id).inputs;
    return inputs == Inputs::kUnary || inputs == Inputs::kBinary || inputs == Inputs::kCaptured;
  }

 private:
  enum class Inputs : std::uint8_t { kUnknown, kConstant, kAggregate, kUnary, kBinary, kCaptured };
  struct Row {
    SourceEffects output;
    analysis::ValueKinds left, right;
    Inputs inputs = Inputs::kUnknown;
    bool valid = false;
  };
  Row& Get(ExprId id) {
    if (rows_.empty()) rows_.resize(tree_.expressions.size());
    auto& row = rows_[id.value];
    if (row.inputs == Inputs::kUnknown) {
      const auto& node = tree_.expressions[id.value].expression;
      if (const auto* unary = std::get_if<UnaryExpr>(&node)) {
        row.inputs = unary->operation == TreeUnary::kNot || unary->operation == TreeUnary::kTypeof
            ? Inputs::kConstant : Inputs::kUnary;
      } else if (const auto* binary = std::get_if<BinaryExpr>(&node)) {
        using Op = analysis::BinaryOperator;
        switch (binary->operation) {
          case Op::kStrictEqual: case Op::kStrictNotEqual:
          case Op::kIn: case Op::kInstanceOf:
            row.inputs = Inputs::kConstant;
            break;
          default:
            row.inputs = Inputs::kBinary;
        }
      } else if (std::holds_alternative<UpdateExpr>(node)) row.inputs = Inputs::kCaptured;
      else row.inputs = NormalValueEffectsReadOperands(node) ? Inputs::kConstant : Inputs::kAggregate;
    }
    return row;
  }
  const FunctionTree& tree_;
  std::pmr::vector<Row> rows_;
};
}  // namespace abcd::source
#endif
