// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FOR_OF_ITERATION_H_
#define ABCD_SOURCE_FOR_OF_ITERATION_H_
#include "for_of_identity.h"
#include "for_of_scope.h"
#include "abcd/source/for_of_failure.h"
namespace abcd::source {
struct ForOfIterationFailure {
  ForOfIterationError kind;
  std::optional<IteratorProtocolId> protocol;
  std::optional<analysis::OpId> operation;
  std::optional<ControlNodeId> node;
  std::optional<ControlArcId> edge;
  std::optional<analysis::ValueId> value;
  std::optional<ForOfScopeWitness> scope;
};
struct ForOfIteration {
  IteratorProtocolId protocol;
  ControlNodeId header, advance, value, decision;
  ControlArcId success, exhausted;
  std::optional<LoopId> loop;
  std::optional<ForOfScope> scope;
  bool operator==(const ForOfIteration&) const = default;
};
// A real scalar definition, not a source variable selection. Body statements
// and all other writers stay ordinary. The tree adapter must choose an actual
// binding and prove scope/activation and its live-out before native admission.
struct ForOfKeyDefinition {
  IteratorProtocolId protocol;
  analysis::OpId operation;
  analysis::ValueId value;
  analysis::SsaValueId original;
  std::optional<abc::RegisterId> reg; // absent denotes acc
  bool operator==(const ForOfKeyDefinition&) const = default;
};
// Actual operand occurrence, grounded in this activation rather than only in
// the SCC canonical identity. One occurrence may have several normal Commit
// roots on different original edges.
struct ForOfReference {
  IteratorProtocolId protocol;
  analysis::UseId use;
  analysis::OpId root;
  analysis::ValueId value;
  bool operator==(const ForOfReference&) const = default;
};
struct ForOfKeyPhi {
  IteratorProtocolId protocol;
  analysis::ValueId phi;
  analysis::UseId input;
  analysis::EdgeId edge;
  analysis::ValueId value;
  bool operator==(const ForOfKeyPhi&) const = default;
};
// Standalone evidence, NOT evaluation or tree admission. Count states are
// recomputed over B's immutable projection; source writes/phi inputs retain
// original identities. No symbols/temporaries or source expressions are made.
struct ForOfIterationProof {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::vector<ForOfIteration> iterations;
  std::vector<ForOfKeyDefinition> definitions;
  std::vector<ForOfKeyPhi> phis;
  std::vector<ForOfReference> references;
  std::size_t allocated_bytes=0, peak_bytes=0;
  std::uint64_t work=0;
};
// Checks the raw operand transport independently of native source ownership.
// The summary and identity must already be checked against this graph.
[[nodiscard]] std::variant<std::vector<ForOfReference>,ForOfIterationFailure> ProveOriginalForOfReferences(
    const analysis::ValueProgram&, const ForOfIdentityIndex&, const CloseCompletionSummary&,
    analysis::SemanticBudget = {});
[[nodiscard]] std::variant<ForOfIterationProof,ForOfIterationFailure> ProveForOfIterations(
    const abc::MethodBody&, const analysis::ValueProgram&, const analysis::PhasedValueInput&,
    const ExceptionPlan&, const ExceptionControl&, const VerifiedProtocolRegionOwnership&,
    SourceContract, const ForOfIdentityIndex&, analysis::SemanticBudget = {});
[[nodiscard]] std::variant<std::uint64_t,ForOfIterationFailure> VerifyForOfIterations(
    const abc::MethodBody&, const analysis::ValueProgram&, const analysis::PhasedValueInput&,
    const ExceptionPlan&, const ExceptionControl&, const VerifiedProtocolRegionOwnership&,
    SourceContract, const ForOfIdentityIndex&, const ForOfIterationProof&, analysis::SemanticBudget = {});
}
#endif
