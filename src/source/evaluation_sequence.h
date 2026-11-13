#ifndef ABCD_SOURCE_EVALUATION_SEQUENCE_H_
#define ABCD_SOURCE_EVALUATION_SEQUENCE_H_
#include "selection_consumer.h"
#include "tree_checks.h"

namespace abcd::source {
// Execution coordinates for the ordinary operand forest. Normal corridors
// prove equal execution counts; retained phi copies split them. Coordinates
// are not permission to fuse: reverse scheduling and an independent forward
// forest traversal must still account for every ordered event. O(B+E+O+P).
struct EvaluationSequence {
  bool normal = false;
  std::vector<analysis::OpId> operations;
  std::vector<std::size_t> position, domain, ends;
  EvaluationSequence(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
                     TreeCheckBudget& budget) {
    using namespace analysis;
    normal = plan.flow == EvaluationFlow::kNormal;
    budget.Array(operations, graph.ops.size());
    budget.Array(position, graph.ops.size());
    budget.Array(domain, graph.ops.size());
    budget.Array(ends, graph.blocks.size());
    std::vector<std::optional<WorkBlockId>> next;
    std::vector<std::uint8_t> previous, visited, copied;
    budget.Array(next, graph.blocks.size());
    budget.Array(previous, graph.blocks.size());
    budget.Array(visited, graph.blocks.size());
    budget.Array(copied, graph.edges.size());
    if (plan.flow == EvaluationFlow::kNormal) {
      SelectionCorridors corridors(graph, budget);
      if (plan.phis) for (const auto& bundle : plan.phis->bundles) {
        budget.Step();
        if (const auto* edge = std::get_if<EdgeId>(&bundle.incoming))
          copied[edge->value] = !bundle.schedule.steps.empty();
      }
      for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
        budget.Step();
        const auto before = corridors.previous[b];
        if (!before || copied[graph.blocks[before->value].first_edge.value]) continue;
        next[before->value] = WorkBlockId{static_cast<std::uint32_t>(b)};
        previous[b] = 1;
      }
    }
    std::size_t count = 0, groups = 0, physical = 0;
    for (const auto& block : graph.blocks) {
      budget.Step();
      RequireTree(block.first_op.value == physical && block.op_count <= graph.ops.size() - physical,
                  TreeStructureError::kOwnership);
      physical += block.op_count;
    }
    RequireTree(physical == graph.ops.size(), TreeStructureError::kOwnership);
    for (std::size_t root = 0; root < graph.blocks.size(); ++root) {
      budget.Step(); if (previous[root]) continue;
      auto b = root;
      for (;;) {
        budget.Step(); RequireTree(!visited[b], TreeStructureError::kOwnership); visited[b] = 1;
        const auto& block = graph.blocks[b];
        for (std::size_t n = 0; n < block.op_count; ++n) {
          budget.Step(); const auto op = block.first_op.value + n;
          RequireTree(graph.ops[op].block.value == b && graph.ops[op].order == n,
                      TreeStructureError::kOwnership);
          operations[count] = OpId{static_cast<std::uint32_t>(op)};
          position[op] = count++; domain[op] = groups;
        }
        if (!next[b]) break;
        b = next[b]->value;
      }
      ends[groups++] = count;
    }
    RequireTree(count == graph.ops.size(), TreeStructureError::kOwnership);
    ends.resize(groups);
  }
  bool Ordered(const analysis::ValueOp& op) const {
    const auto shape = DescribeEvaluation(op.operation);
    // An operand-free, nonthrowing normal control transfer has no language
    // observation. Its execution boundary is already represented by domains;
    // retaining it as an effect would make arbitrary CFG splitting observable.
    if (normal && shape && shape->control == ControlEvaluation::kNormal &&
        shape->Count() == 0 && op.use_count == 0 && !op.result &&
        op.normal == analysis::LanguageEffect::kNone &&
        op.before_throw == analysis::LanguageEffect::kNone &&
        op.exceptional == analysis::ExceptionalCompletion::kImpossible) return false;
    return OrderedEvaluation(op);
  }
  bool Before(analysis::OpId producer, analysis::OpId consumer) const {
    return domain[producer.value] == domain[consumer.value] &&
        position[producer.value] < position[consumer.value];
  }
};
}  // namespace abcd::source
#endif
