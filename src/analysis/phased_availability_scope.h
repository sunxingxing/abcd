// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_PHASED_AVAILABILITY_SCOPE_H_
#define ABCD_ANALYSIS_PHASED_AVAILABILITY_SCOPE_H_

#include "value_flow.h"

namespace abcd::analysis {
struct GuardedReads;
// Evaluation proposals and their tree consumer can share availability for an
// immutable ValueProgram. Execution and exception plans are still checked
// independently. Reserve Bytes()/Work() before invoking consumers. A nested
// scope for the same graph borrows the proof and restores the prior binding.
class PhasedAvailabilityScope {
 public:
  PhasedAvailabilityScope(const ValueProgram&, SemanticBudget, const GuardedReads* = nullptr);
  ~PhasedAvailabilityScope();
  PhasedAvailabilityScope(const PhasedAvailabilityScope&) = delete;
  PhasedAvailabilityScope& operator=(const PhasedAvailabilityScope&) = delete;

  std::size_t Bytes() const { return owns_ ? retained_bytes_ : 0; }
  std::uint64_t Work() const { return work_; }
  static bool Verified(const ValueProgram& graph) { return Find(graph) != nullptr; }
  // Valid only while the enclosing scope owns this exact immutable revision.
  [[nodiscard]] static const DominatorTree* Dominators(const ValueProgram& graph) {
    const auto* scope = Find(graph);
    return scope ? scope->dominators_.get() : nullptr;
  }
  // Borrow the immutable read/guard facts retained by the same method owner.
  // A nested evaluation or verification scope inherits them for this graph.
  [[nodiscard]] static const GuardedReads* GuardedEvidence(const ValueProgram& graph) {
    const auto* scope = Find(graph);
    return scope ? scope->guarded_ : nullptr;
  }
  // An immutable result retained beyond the scope must reserve retained_bytes.
  [[nodiscard]] static std::shared_ptr<const DominatorTree> ShareDominators(
      const ValueProgram& graph, std::size_t& retained_bytes);

 private:
  friend std::variant<PhasedValueFlowProof, ValueAvailabilityError>
  VerifyPhasedValueFlow(const ValueProgram&, SemanticBudget);
  static const PhasedAvailabilityScope* Find(const ValueProgram&);
  inline static thread_local const PhasedAvailabilityScope* active_ = nullptr;
  const PhasedAvailabilityScope* previous_;
  const ValueProgram& graph_;
  const IrRevision revision_;
  const CfgRevision cfg_revision_;
  const GuardedReads* guarded_ = nullptr;
  std::shared_ptr<const DominatorTree> dominators_;
  std::size_t retained_bytes_ = 0;
  std::uint64_t work_ = 0;
  bool owns_ = false;
};
}  // namespace abcd::analysis
#endif
