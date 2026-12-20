// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_STATEMENTS_H_
#define ABCD_SOURCE_FLOW_STATEMENTS_H_
#include "flow_cycles.h"
namespace abcd::source {
struct FlowDemand;
struct StatementObservations {
  ExpressionEvaluation evaluation : 1 = ExpressionEvaluation::kInert;
  bool definitions : 1 = false;
  bool abrupt : 1 = false;
  bool cleanup : 1 = false;
  bool repetition : 1 = false;
  bool suspension : 1 = false;
  bool demanded : 1 = false;
  [[nodiscard]] bool Inert() const {
    return evaluation==ExpressionEvaluation::kInert&&!definitions&&!abrupt&&!cleanup&&!repetition&&!suspension&&!demanded;
  }
};
struct FlowStatements {
  // Updates normally touch both summaries for the same statement. The
  // residual excludes only this statement's adapter-owned entry evaluation.
  struct Row {
    StatementObservations full;
    StatementObservations residual;
  };
  std::vector<Row> rows;
};
// Consume retained flow events, definitions and language ownership once. All
// syntax, including unreachable declarations, retains its binding obligation.
// This analysis proves finite normal effect-free completion only; independent
// demand analysis owns deleting writes/initializations. Cleanup/repetition
// precision without cycle/boundary evidence is conservative. Local jump targets
// discharge only their owning normal-completion region, independently of shape.
[[nodiscard]] std::variant<FlowStatements,TreeStructureError> AnalyzeFlowStatements(
    const RecoveryFlow&);
[[nodiscard]] std::variant<FlowStatements,TreeStructureError> AnalyzeFlowStatements(
    const RecoveryFlow&, const FlowCycles&, const FlowDemand* = nullptr);
}
#endif
