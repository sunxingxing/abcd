// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EVALUATION_OPERANDS_H_
#define ABCD_SOURCE_EVALUATION_OPERANDS_H_

#include "member_update.h"
#include "evaluation_plan.h"
#include "../analysis/value_call.h"

namespace abcd::source {
// One borrowed projection for this operation in one evaluation walk.
// Revisiting a plan for verification must resolve the current graph again.
class EvaluationReads {
 public:
  bool Bind(const analysis::ValueProgram& graph, analysis::OpId id, const EvaluationShape& shape) {
    if (!shape.ordered_call_reads) return true;
    const auto origin = analysis::ResolveCallReads(graph, id);
    if (!origin) return false;
    const auto& op = graph.ops[id.value];
    const auto purpose = shape.inputs == InputEvaluation::kInvocationConstructor ?
        analysis::ReadPurpose::kProtocol : analysis::ReadPurpose::kOperand;
    call_ = {std::span(graph.uses).subspan(op.first_use.value, op.use_count), id,
             {shape.roles, shape.arguments, purpose}, *origin};
    return true;
  }

  std::optional<EvaluationFailure> Check(const analysis::ValueProgram& graph,
      const analysis::OperandUse& use, const EvaluationShape& shape, std::uint32_t ordinal) const {
    if (!shape.ordered_call_reads) return CheckEvaluationUse(graph, use, shape, ordinal);
    if (use.purpose != call_.layout.purpose) return EvaluationError::kProtocolOperand;
    if (call_.At(ordinal) != &use) return EvaluationError::kInvalidGraph;
    return {};
  }
 private:
  analysis::ValueCallInputs call_;
};

// A native update evaluates the reference base, computed key and compound RHS
// once in source order. The repeated bytecode operands of the Set are internal.
struct EvaluationOperands {
  const analysis::ValueOp& operation;
  const MemberUpdate* update;
  std::uint32_t Size() const {
    return update ? 1U + update->key.has_value() + update->rhs.has_value() : operation.use_count;
  }
  analysis::UseId operator[](std::uint32_t index) const {
    if (!update) return {operation.first_use.value + index};
    if (index == 0) return update->base;
    if (index == 1 && update->key) return *update->key;
    return *update->rhs;
  }
};
}  // namespace abcd::source
#endif
