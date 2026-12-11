// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_ENVIRONMENT_H_
#define ABCD_ANALYSIS_VALUE_ENVIRONMENT_H_

#include "abcd/analysis/environment_flow.h"
#include "abcd/analysis/value_ir.h"

namespace abcd::analysis {
enum class ValueEnvironmentSpace : std::uint8_t { kFrame, kSendableModule };
struct ValueEnvironments {
  IrRevision revision;
  CfgRevision cfg_revision;
  // before/bindings/allocations use OpId positions, never decoded instruction
  // positions after a rewrite. Index IDs are local to THIS result. Allocations
  // still denote sites with potentially many dynamic instances.
  EnvironmentFlow flow;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  // Present only for phased graphs: entry state of every work block, including
  // empty Commit/Catch blocks. A reachable phase can have no identity when
  // the shared environment demand proves it unobserved. Operation views
  // above retain OpId coordinates.
  std::vector<std::optional<EnvironmentRef>> phase_entries;
  // Successful completion state, OpId indexed. Before/exception paths keep
  // flow.before; allocation/pop never change that state prematurely. Absence
  // denotes unreachable execution, no normal completion, or an unobserved
  // environment at the successful Commit phase.
  std::vector<std::optional<EnvironmentRef>> normal_after;
  ValueEnvironmentSpace space = ValueEnvironmentSpace::kFrame;
};
enum class ValueEnvironmentError : std::uint8_t {
  kRevision, kFlow, kOrigin, kState, kAllocation, kBinding, kResourceLimit, kWorkLimit
};
struct SemanticSendableEnvironments {
  EnvironmentFlow flow;
  std::uint64_t work;
};
// Includes explicit frame effects and buffered literals that may capture it.
[[nodiscard]] bool ObservesValueEnvironment(const ValueOp& operation);
// Borrow the normal semantic CFG before value lowering. This is a separate
// storage domain from the ordinary lexical frames on that same CFG.
[[nodiscard]] std::variant<SemanticSendableEnvironments, ValueEnvironmentError>
BuildSemanticSendableEnvironments(const SemanticMethod&, SemanticBudget = {});
// Unchanged normal work graph with input/effect correspondence already proved.
// Computes cell/environment topology, not initialization, mutability, source
// scopes or capture permission. Removed operations must be proved pure elisions.
[[nodiscard]] std::variant<ValueEnvironments, ValueEnvironmentError> BuildValueEnvironments(
    const ValueProgram& graph, SemanticBudget budget = {});
// Checks the supplied state transitions, edge joins, allocation sites and exact
// lexical bindings against fresh flow. Does not rerun the environment planner.
[[nodiscard]] std::variant<std::uint64_t, ValueEnvironmentError> VerifyValueEnvironments(
    const ValueProgram& graph, const ValueEnvironments& environments, SemanticBudget budget = {});
// Phased counterpart: successful Commit changes the environment chain; Before
// binds lexical accesses and propagates the old chain on exceptional exits.
// Requires independently proved input/effect correspondence. Like the normal
// planner, this proves topology only, never initialization or capture permission.
[[nodiscard]] std::variant<ValueEnvironments, ValueEnvironmentError> BuildPhasedValueEnvironments(
    const ValueProgram& graph, SemanticBudget budget = {});
[[nodiscard]] std::variant<std::uint64_t, ValueEnvironmentError> VerifyPhasedValueEnvironments(
    const ValueProgram& graph, const ValueEnvironments& environments, SemanticBudget budget = {});
// Same topology proof for explicit SendableEnv effects. The index is separate
// from frame environments and no lexical catch projection applies to it.
// At Sendable class creation, flow.before describes the captured module head
// under this method's explicit effects. Hidden writes through invoked functions,
// dynamic instances, initialization and source binding still need proof.
[[nodiscard]] std::variant<ValueEnvironments, ValueEnvironmentError> BuildPhasedSendableEnvironments(
    const ValueProgram& graph, SemanticBudget budget = {});
[[nodiscard]] std::variant<std::uint64_t, ValueEnvironmentError> VerifyPhasedSendableEnvironments(
    const ValueProgram& graph, const ValueEnvironments& environments, SemanticBudget budget = {});
}  // namespace abcd::analysis
#endif
