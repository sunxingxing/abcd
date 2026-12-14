// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_USE_TOPOLOGY_H_
#define ABCD_ANALYSIS_VALUE_USE_TOPOLOGY_H_

#include "abcd/analysis/value_ir.h"

namespace abcd::analysis {
struct ValueUseTopology {
  std::size_t live_phi_inputs = 0;
  bool has_live_phi = false;
  bool has_module_reads = false;
};

std::variant<ValueUseTopology, ValueGraphError> VerifyValueUseTopology(
    const ValueProgram& program);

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
  [[nodiscard]] static bool ActiveFor(const ValueProgram& program) {
    return Match(program) != nullptr;
  }
  [[nodiscard]] static const ValueUseTopology* Checked(const ValueProgram& program) {
    const auto* scope = Match(program);
    return scope && scope->checked_ ? &*scope->checked_ : nullptr;
  }

 private:
  friend std::variant<ValueUseTopology, ValueGraphError> VerifyValueUseTopology(
      const ValueProgram&);
  inline static thread_local ScopedValueUseTopology* active_ = nullptr;
  static ScopedValueUseTopology* Match(const ValueProgram& program) {
    return active_ && &active_->program_ == &program && active_->revision_ == program.revision &&
        active_->cfg_ == program.cfg_revision ? active_ : nullptr;
  }
  const ValueProgram& program_;
  const IrRevision revision_;
  const CfgRevision cfg_;
  ScopedValueUseTopology* const previous_;
  std::optional<ValueUseTopology> checked_;
};
}  // namespace abcd::analysis

#endif
