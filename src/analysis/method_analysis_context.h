// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_METHOD_ANALYSIS_CONTEXT_H_
#define ABCD_ANALYSIS_METHOD_ANALYSIS_CONTEXT_H_

#include <memory>
#include "abcd/graph/phi_incoming.h"
#include "phased_availability_scope.h"
#include "value_phi.h"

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
// Incoming-edge slots are needed only for live phis.
struct NormalFlowAnalysis {
  DominatorTree dominators;
  std::shared_ptr<const DominatorTree> retained;
  const DominatorTree& Dominators() const { return retained ? *retained : dominators; }
  graph::PhiIncoming phi_incoming;
};

// Per active method occurrence. No cache lives on the worker between
// methods. A suspended family retains the method input, never this scratch.
// Standalone callers establish a local context. Nested work for a different
// graph cannot match the parent, even at the same revision.
class MethodAnalysisContext final {
 public:
  // The source planner may run after ValueProgram has been released.
  // Its continuation is scoped to one immutable FunctionTree, never TLS.
  class Recovery;
  // Immutable control view and its region-reduction workspace. Each
  // loop/exception projection has an independent vertex namespace.
  class StructuralRecovery;
  // Defined in the source layer. Only the immutable entry-zero forest
  // belongs here. Candidate loop nesting and port ownership stay local.
  class NormalLoops;
  explicit MethodAnalysisContext(const ValueProgram& program)
      : program_(program), revision_(program.revision), cfg_(program.cfg_revision),
        previous_(active_) { active_ = this; }
  ~MethodAnalysisContext() { active_ = previous_; }
  MethodAnalysisContext(const MethodAnalysisContext&) = delete;
  MethodAnalysisContext& operator=(const MethodAnalysisContext&) = delete;
  void EnsurePhased(const GuardedReads* guarded = nullptr) {
    if (!phased_ && Match(program_) == this && !program_.phases.empty())
      phased_.emplace(program_, guarded);
  }
  // End the analysis phase as soon as its consumers have finished. The
  // checked use topology remains valid until the method scope ends.
  void ReleaseFlow() {
    ingress_.reset();
    phased_.reset();
    commits_.reset();
    normal_loops_.reset();
    control_dominators_.reset();
    normal_.reset();
    postdominators_.reset();
    components_.reset();
  }
  // Only the base copy/Phi SCC map of this immutable graph. A borrow ends
  // at ReleaseFlow or scope exit. Outside a matching scope the caller owns
  // the result. Candidate identities and refined equations never seed it.
  [[nodiscard]] static std::variant<const ValueIdentities*, ValueSimplifyError>
  Components(const ValueProgram&, ValueIdentities& standalone);
  using CommitIndex = std::vector<std::optional<WorkBlockId>>;
  [[nodiscard]] static const CommitIndex* Commits(const ValueProgram&);
  // Original normal successors with one virtual exit for all terminals.
  // Borrow until ReleaseFlow or scope exit. Projections and phased views
  // cannot use this tree. A caller outside this scope owns standalone.
  [[nodiscard]] static std::variant<const DominatorTree*, DominatorError>
  NormalPostdominators(const ValueProgram&, DominatorTree& standalone);
  // Only the verified execution tree at entry zero can publish an index.
  // Every other tree uses caller storage, including different projections
  // of the same graph. Borrowed entries expire with ReleaseFlow.
  [[nodiscard]] static std::variant<const EdgeDominance*, DominatorError>
  ExecutionIngress(const ValueProgram&, const DominatorTree&, EdgeDominance& standalone);
  // Promote only when a consumer needs a stable tree across other queries.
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
  inline static thread_local MethodAnalysisContext* active_ = nullptr;
  friend std::optional<ValueAvailabilityError> CheckNormalValueFlow(const ValueProgram&);
  friend std::optional<ValueAvailabilityError> CheckValueOnlyRewrite(
      const ValueProgram&, const ValueProgram&);
  static MethodAnalysisContext* Match(const ValueProgram& program) {
    return active_ && &active_->program_ == &program && active_->revision_ == program.revision &&
        active_->cfg_ == program.cfg_revision ? active_ : nullptr;
  }
  const ValueProgram& program_;
  const IrRevision revision_;
  const CfgRevision cfg_;
  MethodAnalysisContext* const previous_;
  std::optional<PhasedAvailabilityScope> phased_;
  mutable std::optional<CommitIndex> commits_;
  mutable std::optional<ValueUseTopology> checked_;
  mutable std::optional<NormalFlowAnalysis> normal_;
  // CFG-only discovery can precede value verification. This identity
  // alone never authorizes a value-flow result or a candidate rewrite.
  std::shared_ptr<const DominatorTree> control_dominators_;
  std::shared_ptr<const NormalLoops> normal_loops_;
  std::optional<EdgeDominance> ingress_;
  std::optional<DominatorTree> postdominators_;
  std::optional<ValueIdentities> components_;
};
// Keep the active context if this call is inside an existing method.
// For independent, public entry points, release the local state on return.
class EnsureMethodAnalysis final {
 public:
  explicit EnsureMethodAnalysis(const ValueProgram& graph) {
    if (!MethodAnalysisContext::ActiveFor(graph)) local_.emplace(graph);
  }
 private:
  std::optional<MethodAnalysisContext> local_;
};
}  // namespace abcd::analysis

#endif
