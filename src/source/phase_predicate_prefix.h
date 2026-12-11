// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHASE_PREDICATE_PREFIX_H_
#define ABCD_SOURCE_PHASE_PREDICATE_PREFIX_H_
#include "logical_evaluation.h"
#include "effect_order.h"
namespace abcd::source {
// Resolve original inline/module ownership as a functional forest. Operation
// storage order supplies no ownership fact; cycles cannot form source subtrees.
// When requested, record the original operand use entering each final root,
// or the nearest actual invocation argument along the inline path.
std::vector<analysis::OpId> IndexPhaseInlineRoots(const analysis::ValueProgram&,
    const EvaluationPlan&, TreeCheckBudget&,
    std::span<std::optional<analysis::UseId>> root_inputs = {},
    std::span<std::optional<analysis::UseId>> argument_inputs = {});
// The arm proof may also own events belonging to a verified native literal.
// Connect their existing construction owner before resolving inline roots.
std::vector<analysis::OpId> IndexPhaseInlineRootsWithLiteralFields(const analysis::ValueProgram&,
    const EvaluationPlan&, TreeCheckBudget&);
// A snapshot's assignment executes at the certified first observation. Its
// expression dependencies have that test's execution owner, even though the
// retained value can have other uses.
analysis::OpId PhasePredicateExecutionRoot(const analysis::ValueProgram&,
    const EvaluationPlan&, std::span<const analysis::OpId> roots, analysis::OpId);
struct ReferenceArguments;
// Discovery and operand replay both need the enclosure when a selection is
// an eager array operand, even in the predicate-only Reference schedule.
inline bool UsesPhasePredicateEnclosures(const EvaluationPlan& plan) {
  return plan.phase_prefix_domain == PhasePrefixDomain::kSelection || HasArraySelections(plan);
}
enum class PhasePredicateOwnerIndex { kDiscard, kRetain };
struct PhasePredicatePrefixes {
  struct Range { std::uint32_t first = 0, count = 0; };
  static constexpr analysis::OpId kNoOwner{UINT32_MAX};
  std::vector<Range> ranges;
  std::vector<analysis::OpId> operations;
  // Exact Phi-input producers that execute under the indicated argument arm.
  std::vector<std::optional<analysis::OpId>> argument_arms;
  std::vector<analysis::OpId> owners;
  EffectOrder order;
  std::optional<analysis::OpId> Owner(analysis::OpId operation) const {
    if (owners.empty() || owners[operation.value] == kNoOwner) return {};
    return owners[operation.value];
  }
};
// Root-use equations identify exclusive decision/selected-arm dependencies.
// The supplied original regions make a retained input's predicate and arm
// observations one enclosure, including its exact phi-edge occurrence. Discovery
// without regions keeps the predicate-only index. A single indexed must-reach
// proof retains execution count/order; catch/Reference/scope admission remains
// with the common operand verifier, which recomputes this index independently.
// Only the active availability scope supplies dominance. If admitted_dominators
// identifies its already charged tree, that scope must cover all uses of the
// returned prefix. Otherwise charge the retained tree to this result.
PhasePredicatePrefixes IndexPhasePredicatePrefixes(const analysis::ValueProgram&,
    const EvaluationPlan&, std::span<const analysis::OpId> roots, TreeCheckBudget&,
    std::span<const SelectionRegion> regions = {}, const ReferenceArguments* arguments = nullptr,
    PhasePredicateOwnerIndex = PhasePredicateOwnerIndex::kDiscard,
    const analysis::DominatorTree* admitted_dominators = nullptr);
// Populate the caller's empty discovery column from the same root-use
// equations. This projection supplies candidate ownership only. Publication
// and independent replay use the ordered prefix proof above.
void IndexPhasePredicateOwners(const analysis::ValueProgram&, const EvaluationPlan&,
    std::span<const analysis::OpId> roots, std::span<std::optional<analysis::OpId>> owners,
    TreeCheckBudget&, std::span<const SelectionRegion> regions = {});
}
#endif
