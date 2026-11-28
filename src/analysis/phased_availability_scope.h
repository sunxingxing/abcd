#ifndef ABCD_ANALYSIS_PHASED_AVAILABILITY_SCOPE_H_
#define ABCD_ANALYSIS_PHASED_AVAILABILITY_SCOPE_H_

#include "value_flow.h"

namespace abcd::analysis {
// Evaluation proposals and their tree consumer can share availability for an
// immutable ValueProgram. Execution and exception plans are still checked
// independently. Reserve Bytes()/Work() before invoking consumers. A nested
// scope for the same graph borrows the proof and restores the prior binding.
class PhasedAvailabilityScope {
 public:
  PhasedAvailabilityScope(const ValueProgram&, SemanticBudget);
  ~PhasedAvailabilityScope();
  PhasedAvailabilityScope(const PhasedAvailabilityScope&) = delete;
  PhasedAvailabilityScope& operator=(const PhasedAvailabilityScope&) = delete;

  std::size_t Bytes() const;
  std::uint64_t Work() const { return owned_ ? owned_->work : 0; }
  static bool Verified(const ValueProgram& graph) { return Find(graph) != nullptr; }
  // Valid only while the enclosing scope owns this exact immutable revision.
  [[nodiscard]] static const DominatorTree* Dominators(const ValueProgram& graph) {
    const auto* proof = Find(graph);
    return proof ? &proof->dominators : nullptr;
  }

 private:
  friend std::variant<PhasedValueFlowProof, ValueAvailabilityError>
  VerifyPhasedValueFlow(const ValueProgram&, SemanticBudget);
  static const ValueFlowProof* Find(const ValueProgram&);
  inline static thread_local const PhasedAvailabilityScope* active_ = nullptr;
  const PhasedAvailabilityScope* previous_;
  const ValueProgram& graph_;
  std::optional<ValueFlowProof> owned_;
  const ValueFlowProof* proof_ = nullptr;
};
}  // namespace abcd::analysis
#endif
