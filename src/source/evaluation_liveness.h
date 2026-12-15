// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EVALUATION_LIVENESS_H_
#define ABCD_SOURCE_EVALUATION_LIVENESS_H_

#include "evaluation_plan.h"
#include <map>

namespace abcd::source {
// Local to one immutable graph/plan traversal. Source spelling follows
// erased moves, while availability and exception proofs keep the original use.
class SourceOperands {
 public:
  SourceOperands(const analysis::ValueProgram& graph, const EvaluationPlan& plan)
      : graph_(graph), plan_(plan) {}
  analysis::ValueOperand Resolve(analysis::ValueOperand operand);
 private:
  const analysis::ValueProgram& graph_;
  const EvaluationPlan& plan_;
  std::map<analysis::ValueId, analysis::ValueOperand> spills_;
};
// Source demand after phi projection. Native-owned copies can have no source
// read, while the original use remains available to the exception proof.
std::optional<analysis::ValueOperand> PhiInputDemand(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::UseId use);
// Representation fact after original availability/phi-copy verification: a
// value already has stable source storage and can be read without replaying
// its producer. This is not dominance or permission to move its definition.
[[nodiscard]] bool HasRetainedEvaluationValue(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::ValueId);
// A private exceptional slot may also read a retained token of the checked
// Hole protocol. It still needs ordinary storage and original availability.
[[nodiscard]] bool HasRetainedCatchSnapshotValue(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::ValueId);
// Lifetime of retained storage, not the exact lexical owner: private slots,
// native formals/receiver/self and phi storage survive the invocation. A native
// catch parameter survives only its handler, and each native loop key or value
// belongs to one iteration. The caller still proves the use's exact scope.
enum class EvaluationStorageLifetime : std::uint8_t { kInvocation, kHandler, kIteration };
[[nodiscard]] std::optional<EvaluationStorageLifetime> RetainedEvaluationLifetime(
    const analysis::ValueProgram&, const EvaluationPlan&, analysis::ValueId);
// No language event when unobserved: pure computation, or a nonthrowing
// initialized lexical read with fresh cell/owner proof. Does not prove liveness.
[[nodiscard]] bool CanElideEvaluation(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::OpId);
// An independently saved immutable literal can be written at its original
// uses after their owning intervals are proved.
[[nodiscard]] bool IsRetainedImmediateCopy(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::OpId);
[[nodiscard]] std::optional<analysis::ValueOperand> RepeatedEvaluationOperand(
    const analysis::ValueProgram&, const EvaluationPlan&, const analysis::ValueOperand&);
// An original phi edge can forward retained storage or a verified repeatable
// immediate. The selection still owns that exact input and its control edge.
[[nodiscard]] bool HasForwardableSelectionValue(const analysis::ValueProgram&,
    const EvaluationPlan&, analysis::ValueId);
// A verified array construction checks this cursor internally; it is absent
// from the native array expression's source operands.
[[nodiscard]] bool IsArrayCursorInput(const analysis::ValueProgram&,
    const EvaluationPlan&, const analysis::OperandUse&);
struct EvaluationLivenessCost {
  std::size_t bytes;
  std::uint64_t work;
};
// Internal: requires freshly verified availability/uses and a sized empty plan.
// Preserve the immutable input graph. Material phi copies remain roots,
// including exceptional snapshots. Identity reads use the certified binding.
[[nodiscard]] std::variant<EvaluationLivenessCost, EvaluationFailure> ElidePureEvaluations(
    const analysis::ValueProgram& graph, EvaluationPlan& plan);
// Independently check a proposed dead subgraph before its operands stop counting
// as literal observations. Requires fresh value availability/use integrity.
// No observable operation, retained input or identity root may enter the dead closure.
[[nodiscard]] std::variant<std::uint64_t, EvaluationFailure> VerifyElidedPureEvaluations(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan);
}  // namespace abcd::source
#endif
