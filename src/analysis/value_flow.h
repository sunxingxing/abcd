// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_FLOW_H_
#define ABCD_ANALYSIS_VALUE_FLOW_H_

#include <memory>
#include "abcd/analysis/value_ir.h"
#include "abcd/analysis/dominators.h"

namespace abcd::analysis {
enum class ValueAvailabilityError : std::uint8_t {
  kInvalidGraph, kInvalidTerminator, kInvalidPhi, kUnavailableValue,
  kUnreachableBlock, kResumeFlow, kWorkLimit, kResourceLimit
};
struct ValueFlowProof {
  IrRevision revision;
  CfgRevision cfg_revision;
  std::uint64_t work;
  // Conservative simultaneous scratch charge, including dominator peak.
  std::size_t allocated_bytes = 0;
  DominatorTree dominators;
  [[nodiscard]] std::size_t RetainedBytes() const {
    return dominators.nodes.capacity() * sizeof(DominatorNode);
  }
};
struct PhasedValueFlowProof {
  IrRevision revision;
  CfgRevision cfg_revision;
  std::uint64_t work;
  std::size_t allocated_bytes = 0;
  DominatorTree dominators;
};
// A result returned to a read-only consumer either retains the method's
// verified tree or owns the tree produced by a standalone verification.
struct MethodOrder {
  const ValueProgram* graph;
  IrRevision revision;
  CfgRevision cfg_revision;
  std::shared_ptr<const DominatorTree> shared;
  DominatorTree owned;
  const DominatorTree& Tree() const & { return shared ? *shared : owned; }
  bool Matches(const ValueProgram& g) const {
    return graph == &g && revision == g.revision && cfg_revision == g.cfg_revision;
  }
};
[[nodiscard]] std::variant<MethodOrder, ValueAvailabilityError> VerifyMethodOrder(
    const ValueProgram& graph);
// Result type on normal completion, inferred from the value domain or the
// producing operation. This does not prove purity or execution availability.
[[nodiscard]] bool IsBooleanValue(const ValueProgram&, const ValueOperand&);
// Query an additional evaluation site using a fresh proof of this graph.
// Availability is after a successful Commit and at phi/catch block entry;
// it does not authorize moving effects or reading mutable source storage.
[[nodiscard]] bool ValueAvailableAt(const ValueProgram& graph,
    const DominatorTree& dominators, ValueId value, WorkBlockId block,
    std::uint32_t order);
// Availability across Before/Commit/Catch, not input/handler correspondence or
// permission to publish source. Disconnected phases must be marked dead and
// have no executable operations or edges; original reachability is separately
// checked by VerifyImportedPhases against immutable ExceptionFlow.
[[nodiscard]] std::variant<PhasedValueFlowProof, ValueAvailabilityError> VerifyPhasedValueFlow(
    const ValueProgram& graph);
// Validation-only consumers reuse a successful check of this immutable
// graph. The owning VerifyValueFlow API remains independent.
[[nodiscard]] std::optional<ValueAvailabilityError> CheckNormalValueFlow(const ValueProgram&);
// A value-only candidate rechecks all value and placement facts. Only the
// validated block/edge layout may borrow the original's dominance index.
[[nodiscard]] std::optional<ValueAvailabilityError> CheckValueOnlyRewrite(
    const ValueProgram& original, const ValueProgram& candidate);
// Normal-flow availability only, not an effects/input-identity certificate.  Tombstone orders stay
// stable. Unknown entries remain VM values, not JS locals.
[[nodiscard]] std::variant<ValueFlowProof, ValueAvailabilityError> VerifyValueFlow(
    const ValueProgram& graph);
}  // namespace abcd::analysis
#endif
