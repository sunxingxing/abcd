// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_VALUE_USE_TOPOLOGY_H_
#define ABCD_ANALYSIS_VALUE_USE_TOPOLOGY_H_

#include <memory>
#include "value_flow.h"

namespace abcd::analysis {
namespace detail { class NormalValueImport; }
struct ValueUseTopology {
  std::size_t live_phi_inputs = 0;
  bool has_live_phi = false;
  bool has_module_reads = false;
};

std::variant<ValueUseTopology, ValueGraphError> VerifyValueUseTopology(
    const ValueProgram& program);

// Materialized only when a normal-flow consumer asks for availability.
// Predecessor counts are needed only for live phis.
struct NormalFlowAnalysis {
  DominatorTree dominators;
  std::shared_ptr<const DominatorTree> retained;
  const DominatorTree& Dominators() const { return retained ? *retained : dominators; }
  std::vector<std::size_t> predecessors;
};

// A method can lend one immutable graph to its candidate builders and
// validators. Use topology and availability are separate facts. Only a
// successful availability check can publish the latter.
class ScopedValueUseTopology {
 public:
  explicit ScopedValueUseTopology(const ValueProgram& program)
      : program_(program), revision_(program.revision), cfg_(program.cfg_revision),
        previous_(active_) { active_ = this; }
  ~ScopedValueUseTopology() { active_ = previous_; }
  ScopedValueUseTopology(const ScopedValueUseTopology&) = delete;
  ScopedValueUseTopology& operator=(const ScopedValueUseTopology&) = delete;
  // Only consumers that outlive the scope promote the tree to shared storage.
  [[nodiscard]] static std::shared_ptr<const DominatorTree> ShareNormalDominators(
      const ValueProgram& program);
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
  friend class detail::NormalValueImport;
  inline static thread_local ScopedValueUseTopology* active_ = nullptr;
  friend std::optional<ValueAvailabilityError> CheckNormalValueFlow(const ValueProgram&);
  friend std::optional<ValueAvailabilityError> CheckValueOnlyRewrite(
      const ValueProgram&, const ValueProgram&);
  static ScopedValueUseTopology* Match(const ValueProgram& program) {
    return active_ && &active_->program_ == &program && active_->revision_ == program.revision &&
        active_->cfg_ == program.cfg_revision ? active_ : nullptr;
  }
  const ValueProgram& program_;
  const IrRevision revision_;
  const CfgRevision cfg_;
  ScopedValueUseTopology* const previous_;
  mutable std::optional<ValueUseTopology> checked_;
  mutable std::optional<NormalFlowAnalysis> normal_;
};
}  // namespace abcd::analysis

#endif
