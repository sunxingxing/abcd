// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EVALUATION_SEQUENCE_H_
#define ABCD_SOURCE_EVALUATION_SEQUENCE_H_

#include <algorithm>

#include "selection_consumer.h"
#include "tree_checks.h"

namespace abcd::source {
// Execution coordinates for the ordinary operand forest. Normal corridors
// prove equal execution counts; retained phi copies split them. Coordinates
// are not permission to fuse: reverse scheduling and an independent forward
// forest traversal must still account for every ordered event. O(B+E+O+P).
struct EvaluationSequence {
  EvaluationSequence(const analysis::ValueProgram& graph, const EvaluationPlan& plan);
  [[nodiscard]] std::size_t Groups() const {
    return physical_ ? graph_.blocks.size() : ends_.size();
  }
  [[nodiscard]] std::size_t End(std::size_t group) const {
    if (!physical_) return ends_[group];
    const auto& block = graph_.blocks[group];
    return std::size_t{block.first_op.value} + block.op_count;
  }
  [[nodiscard]] analysis::OpId At(std::size_t cursor) const {
    return physical_ ? analysis::OpId{static_cast<std::uint32_t>(cursor)} : operations_[cursor];
  }
  [[nodiscard]] std::size_t Position(analysis::OpId operation) const {
    return physical_ ? operation.value : position_[operation.value];
  }
  bool Ordered(const analysis::ValueOp& op) const {
    // An operand-free, nonthrowing normal control transfer has no language
    // observation. Its execution boundary is already represented by domains;
    // retaining it as an effect would make arbitrary CFG splitting observable.
    if (normal_ && op.use_count == 0 && !op.result &&
        op.normal == analysis::LanguageEffect::kNone &&
        op.before_throw == analysis::LanguageEffect::kNone &&
        op.exceptional == analysis::ExceptionalCompletion::kImpossible) {
      const auto shape = DescribeEvaluation(op.operation);
      if (shape && shape->control == ControlEvaluation::kNormal && shape->Count() == 0) return false;
    }
    return OrderedEvaluation(op);
  }
  bool Before(analysis::OpId producer, analysis::OpId consumer) const {
    if (physical_)
      return producer < consumer && graph_.ops[producer.value].block == graph_.ops[consumer.value].block;
    return domain_[producer.value] == domain_[consumer.value] &&
        position_[producer.value] < position_[consumer.value];
  }

 private:
  const analysis::ValueProgram& graph_;
  bool normal_;
  bool physical_ = true;
  std::vector<analysis::OpId> operations_;
  std::vector<std::size_t> position_, domain_, ends_;
};
}  // namespace abcd::source
#endif
