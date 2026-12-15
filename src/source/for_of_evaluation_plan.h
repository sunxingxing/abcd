// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FOR_OF_EVALUATION_PLAN_H_
#define ABCD_SOURCE_FOR_OF_EVALUATION_PLAN_H_
#include "for_of_events.h"
namespace abcd::source {
struct EvaluationPlan;
struct ForOfEvaluationPlan;
// Borrowed only for construction/verification. PhasedBody owns every referent.
struct ForOfEvaluationInput {
  ForOfEvaluationInput(const abc::MethodBody& body, analysis::PhasedValueInput input,
      const ExceptionPlan& regions, const ExceptionControl& control,
      const VerifiedProtocolRegionOwnership& ownership, SourceContract contract)
      : body(body), input(input), regions(regions), control(control), ownership(ownership), contract(contract) {}
  const abc::MethodBody& body;
  analysis::PhasedValueInput input;
  const ExceptionPlan& regions;
  const ExceptionControl& control;
  const VerifiedProtocolRegionOwnership& ownership;
  SourceContract contract;
  bool HasPreparedControl() const { return prepared_control_ == &control; }
  bool MatchesTreeEvaluation(const analysis::ValueProgram& graph, const EvaluationPlan& plan) const {
    return tree_evaluation_ == &plan && MatchesTreeGraph(graph);
  }
  bool MatchesTreeIteration(const analysis::ValueProgram& graph, const ForOfEvaluationPlan& plan) const {
    return tree_iteration_ == &plan && MatchesTreeGraph(graph);
  }
 private:
  friend class PhasedBody;
  friend class FunctionTreeEvaluationCheck;
  const ExceptionControl* prepared_control_ = nullptr;
  bool MatchesTreeGraph(const analysis::ValueProgram& graph) const {
    return tree_graph_ == &graph && tree_revision_ == graph.revision && tree_cfg_revision_ == graph.cfg_revision;
  }
  // The verified context is borrowed only inside one function-tree build.
  const analysis::ValueProgram* tree_graph_ = nullptr;
  const EvaluationPlan* tree_evaluation_ = nullptr;
  const ForOfEvaluationPlan* tree_iteration_ = nullptr;
  analysis::IrRevision tree_revision_{};
  analysis::CfgRevision tree_cfg_revision_{};
};
struct ForOfUseDisposition {
  std::optional<IteratorProtocolId> protocol;
  // Retained phi input. The original use still names its incoming edge; this
  // occurrence supplies its value through erased, verified register copies.
  std::optional<analysis::UseId> transport_source;
  // This incoming copy lies inside the native close without a source
  // placement. A retained normal entry edge can write its phi before close.
  bool implicit_close = false;
  // A normal edge carries this value from the close to retained control.
  bool close_exit = false;
  bool operator==(const ForOfUseDisposition&) const = default;
};
struct ForOfNativeOutput {
  analysis::ValueId value;
  analysis::UseId occurrence;
  bool operator==(const ForOfNativeOutput&) const = default;
};
// The physical RETURN arm of a native yield is already a certified iterator
// close. Only its NEXT edge participates in ordinary expression evaluation.
struct ForOfYieldReturn {
  analysis::OpId yield, predicate, branch;
  IteratorProtocolId protocol;
  ControlId close;
  std::optional<ControlId> continuation;  // Empty at the end of a structured arm.
  analysis::EdgeId next, returned;
  struct Preparation {
    analysis::OpId operation;
    analysis::EdgeId commit, successor;
    bool operator==(const Preparation&) const = default;
  };
  std::vector<Preparation> preparations;
  bool operator==(const ForOfYieldReturn&) const = default;
};
struct ForOfDelegateReturn {
  analysis::OpId yield;
  IteratorProtocolId protocol;
  bool operator==(const ForOfDelegateReturn&) const = default;
};
struct ForOfEvaluationPlan {
  std::shared_ptr<const CompletionPorts> completion_ports;
  ForOfIdentityIndex identity;
  ForOfIterationProof iteration;
  ForOfEvents events;
  std::vector<std::optional<ForOfMember>> operations, values;
  std::vector<ForOfUseDisposition> uses;
  std::vector<ForOfNativeOutput> outputs;
  std::vector<ForOfYieldReturn> yield_returns;
  std::vector<ForOfDelegateReturn> delegate_returns;
  // Ordinary source binding aliases, separately indexed from private protocol
  // values. Their storage survives a body evaluation, not the whole invocation.
  std::vector<std::optional<IteratorProtocolId>> bindings;
 private:
  friend class ForOfEvaluationPublication;
  friend class PhasedBody;
  // Identity only. Dereference comes from the caller's live prepared input.
  // A mutable copy or standalone proposal must be verified by reconstruction.
  const ForOfEvaluationPlan* sealed_ = nullptr;
  const analysis::ValueProgram* graph_ = nullptr;
  const ExceptionControl* control_ = nullptr;
  const VerifiedProtocolRegionOwnership* ownership_ = nullptr;
};
[[nodiscard]] std::variant<ForOfEvaluationPlan,ForOfIterationFailure> BuildForOfEvaluationPlan(
    const analysis::ValueProgram&,const ForOfEvaluationInput&);
[[nodiscard]] std::variant<std::uint64_t,ForOfIterationFailure> VerifyForOfEvaluationPlan(
    const analysis::ValueProgram&,const ForOfEvaluationInput&,const ForOfEvaluationPlan&);
}
#endif
