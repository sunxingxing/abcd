// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SELECTION_PREDICATE_H_
#define ABCD_SOURCE_SELECTION_PREDICATE_H_

#include "evaluation_plan.h"
#include "logical_regions.h"
#include "predicate_facts.h"

namespace abcd::source {
enum class ConstantEvidence { kResolvedOperand, kAllowSelectionCopy };
struct NullishTest {
  analysis::UseId input;
  analysis::SpecialValue constant;
  bool true_on_equal;
};

// Preserve occurrence identity even when the SSA values alias. The caller
// separately proves purity, scheduling, receiver identity and the guarded
// evaluation domain. Only consumers with a copy certificate may follow a
// phased load of the constant.
inline std::optional<NullishTest> InspectNullishTest(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, const analysis::ValueOp& op, ConstantEvidence evidence,
    const analysis::OperandUse* input = nullptr) {
  const auto polarity = TruthOnEquality(op);
  if (!polarity) return {};
  for (std::uint32_t side = 0; side < 2; ++side) {
    const analysis::UseId subject{op.first_use.value + 1 - side};
    if (input && &graph.uses[subject.value] != input) continue;
    auto operand = ResolveEvaluationOperand(plan, graph.uses[op.first_use.value + side].operand);
    if (evidence == ConstantEvidence::kAllowSelectionCopy) {
      if (const auto* value = std::get_if<analysis::ValueId>(&operand)) {
        const auto* load = std::get_if<analysis::OpResult>(&graph.values[value->value].origin);
        if (load && IsSelectionConstant(graph, load->op))
          operand = graph.uses[graph.ops[load->op.value].first_use.value].operand;
      }
    }
    const auto* constant = std::get_if<analysis::SpecialValue>(&operand);
    if (constant && (*constant == analysis::SpecialValue::kNull ||
                     *constant == analysis::SpecialValue::kUndefined))
      return NullishTest{subject, *constant, *polarity};
  }
  return {};
}
}  // namespace abcd::source
#endif
