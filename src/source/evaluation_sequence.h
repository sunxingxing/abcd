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
  EvaluationSequence(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
                     TreeCheckBudget& budget)
      : graph_(graph), normal_(plan.flow == EvaluationFlow::kNormal) {
    using namespace analysis;
    std::size_t physical = 0;
    for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
      budget.Step();
      const auto& block = graph.blocks[b];
      RequireTree(block.first_op.value == physical && block.op_count <= graph.ops.size() - physical,
                  TreeStructureError::kOwnership);
      for (std::size_t n = 0; n < block.op_count; ++n) {
        budget.Step();
        const auto& op = graph.ops[physical++];
        RequireTree(op.block.value == b && op.order == n, TreeStructureError::kOwnership);
      }
    }
    RequireTree(physical == graph.ops.size(), TreeStructureError::kOwnership);
    // Without joins between execution corridors, physical order and the
    // validated block table already ARE the schedule and coordinate indexes.
    if (!normal_ || graph.blocks.size() <= 1) return;
    const SelectionCorridors corridors(graph, budget);
    budget.Step(corridors.previous.size());

    if (std::ranges::none_of(corridors.previous, [](const auto& previous) { return previous.has_value(); }))
      return;
    std::vector<std::uint8_t> copied;
    if (plan.phis) {
      budget.Array(copied, graph.edges.size());
      for (const auto& bundle : plan.phis->bundles) {
        budget.Step();
        if (const auto* edge = std::get_if<EdgeId>(&bundle.incoming))
          copied[edge->value] = !bundle.schedule.steps.empty();
      }
    }
    std::vector<std::optional<WorkBlockId>> next;
    std::vector<std::uint8_t> previous, visited;
    for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
      budget.Step();
      const auto before = corridors.previous[b];
      if (!before || (!copied.empty() && copied[graph.blocks[before->value].first_edge.value])) continue;
      if (next.empty()) {
        budget.Array(next, graph.blocks.size());
        budget.Array(previous, graph.blocks.size());
      }
      next[before->value] = WorkBlockId{static_cast<std::uint32_t>(b)};
      previous[b] = 1;
    }
    if (next.empty()) return;
    physical_ = false;
    budget.Array(operations_, graph.ops.size());
    budget.Array(position_, graph.ops.size());
    budget.Array(domain_, graph.ops.size());
    budget.Array(ends_, graph.blocks.size());
    budget.Array(visited, graph.blocks.size());
    std::size_t count = 0, groups = 0;
    for (std::size_t root = 0; root < graph.blocks.size(); ++root) {
      budget.Step();
      if (previous[root]) continue;
      auto b = root;
      for (;;) {
        budget.Step();
        RequireTree(!visited[b], TreeStructureError::kOwnership);
        visited[b] = 1;
        const auto& block = graph.blocks[b];
        for (std::size_t n = 0; n < block.op_count; ++n) {
          budget.Step();
          const auto op = block.first_op.value + n;
          operations_[count] = OpId{static_cast<std::uint32_t>(op)};
          position_[op] = count++;
          domain_[op] = groups;
        }
        if (!next[b]) break;
        b = next[b]->value;
      }
      ends_[groups++] = count;
    }
    RequireTree(count == graph.ops.size(), TreeStructureError::kOwnership);
    ends_.resize(groups);
  }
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
