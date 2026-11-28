#ifndef ABCD_ANALYSIS_VALUE_USE_TOPOLOGY_H_
#define ABCD_ANALYSIS_VALUE_USE_TOPOLOGY_H_

#include "abcd/analysis/value_ir.h"

namespace abcd::analysis {
struct ValueUseTopology {
  std::size_t live_phi_inputs = 0;
};

std::variant<ValueUseTopology, ValueGraphError> VerifyValueUseTopology(
    const ValueProgram& program, std::size_t scratch_bytes);

// A method can lend one immutable graph to its candidate builders and
// validators. The use proof carries no placement, handler or availability facts.
class ScopedValueUseTopology {
 public:
  explicit ScopedValueUseTopology(const ValueProgram& program)
      : program_(program), revision_(program.revision), cfg_(program.cfg_revision),
        previous_(active_) { active_ = this; }
  ~ScopedValueUseTopology() { active_ = previous_; }
  ScopedValueUseTopology(const ScopedValueUseTopology&) = delete;
  ScopedValueUseTopology& operator=(const ScopedValueUseTopology&) = delete;

 private:
  friend std::variant<ValueUseTopology, ValueGraphError> VerifyValueUseTopology(
      const ValueProgram&, std::size_t);
  inline static thread_local ScopedValueUseTopology* active_ = nullptr;
  const ValueProgram& program_;
  const IrRevision revision_;
  const CfgRevision cfg_;
  ScopedValueUseTopology* const previous_;
  std::optional<ValueUseTopology> checked_;
};
}  // namespace abcd::analysis

#endif
