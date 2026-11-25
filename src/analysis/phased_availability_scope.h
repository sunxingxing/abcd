#ifndef ABCD_ANALYSIS_PHASED_AVAILABILITY_SCOPE_H_
#define ABCD_ANALYSIS_PHASED_AVAILABILITY_SCOPE_H_

#include "value_flow.h"

namespace abcd::analysis {
// A synchronous evaluation may try several proposals against the same
// immutable ValueProgram. Full-flow availability belongs to that input,
// while execution/exception plans still check each proposal independently.
// Keep the verified tree in this scope and reserve Bytes()/Work() before
// invoking consumers. Nested scopes restore the prior worker-local binding.
class PhasedAvailabilityScope {
 public:
  PhasedAvailabilityScope(const ValueProgram&, SemanticBudget);
  ~PhasedAvailabilityScope();
  PhasedAvailabilityScope(const PhasedAvailabilityScope&) = delete;
  PhasedAvailabilityScope& operator=(const PhasedAvailabilityScope&) = delete;

  std::size_t Bytes() const;
  std::uint64_t Work() const { return proof_ ? proof_->work : 0; }

 private:
  friend std::variant<PhasedValueFlowProof, ValueAvailabilityError>
  VerifyPhasedValueFlow(const ValueProgram&, SemanticBudget);
  inline static thread_local const PhasedAvailabilityScope* active_ = nullptr;
  const PhasedAvailabilityScope* previous_;
  const ValueProgram& graph_;
  std::optional<ValueFlowProof> proof_;
};
}  // namespace abcd::analysis
#endif
