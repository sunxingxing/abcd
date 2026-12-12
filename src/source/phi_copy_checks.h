// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PHI_COPY_CHECKS_H_
#define ABCD_SOURCE_PHI_COPY_CHECKS_H_

#include "edge_copy_index.h"
#include "phi_copies.h"
#include "../analysis/value_flow.h"
#include "../analysis/value_phi.h"
#include "evaluation_aliases.h"
#include "evaluation_flow.h"
#include "hole_protocol.h"
#include "tree_checks.h"
#include <algorithm>

namespace abcd::source {
inline void RequirePhiCopy(bool condition, PhiCopyError error) { if (!condition) throw error; }
inline bool ValidPhiDomain(PhiFlow flow, PhiDomain domain) {
  return domain == PhiDomain::kLanguage ||
      (flow == PhiFlow::kPhased && domain == PhiDomain::kHoleTransport);
}
inline bool ValidCatchPhiBindings(PhiFlow flow, CatchPhiBindings bindings) {
  return bindings == CatchPhiBindings::kPreserve ||
      (flow == PhiFlow::kPhased &&
          (bindings == CatchPhiBindings::kReuse || bindings == CatchPhiBindings::kEquivalent));
}
inline PhiCopyError PhiScheduleError(CopyError error) {
  if (error == CopyError::kResourceLimit) return PhiCopyError::kResourceLimit;
  if (error == CopyError::kWorkLimit) return PhiCopyError::kWorkLimit;
  return PhiCopyError::kSchedule;
}
inline bool IncomingLess(const analysis::IncomingKey& a, const analysis::IncomingKey& b) {
  if (a.index() != b.index()) return std::holds_alternative<analysis::MethodEntryKey>(a);
  const auto* edge = std::get_if<analysis::EdgeId>(&a);
  return edge && *edge < std::get<analysis::EdgeId>(b);
}
inline bool SameIncoming(const analysis::IncomingKey& a, const analysis::IncomingKey& b) {
  return !IncomingLess(a, b) && !IncomingLess(b, a);
}
inline EvaluationFlowOrder CheckPhiFlow(const analysis::ValueProgram& graph, CopyBudget& budget,
    PhiFlow kind, bool retain_order) {
  std::optional<analysis::ValueAvailabilityError> failure;
  switch (kind) {
    case PhiFlow::kNormal: {
      const auto flow = analysis::VerifyValueFlow(graph, budget.Remaining());
      if (const auto* proof = std::get_if<analysis::ValueFlowProof>(&flow)) {
        budget.Step(proof->work); return {};
      }
      failure = std::get<analysis::ValueAvailabilityError>(flow); break;
    }
    case PhiFlow::kPhased: {
      EvaluationFlowOrder order;
      const auto flow = CheckEvaluationFlow(graph, EvaluationFlow::kPhased, budget.Remaining(),
          retain_order ? &order : nullptr);
      if (const auto* work = std::get_if<std::uint64_t>(&flow)) {
        budget.Step(*work);
        budget.Admit(order.Bytes(), 1);
        return order;
      }
      const auto error = std::get<EvaluationFailure>(flow);
      if (error == EvaluationError::kResourceLimit) throw PhiCopyError::kResourceLimit;
      if (error == EvaluationError::kWorkLimit) throw PhiCopyError::kWorkLimit;
      throw PhiCopyError::kFlow;
    }
  }
  RequirePhiCopy(failure.has_value(), PhiCopyError::kFlow);
  const auto error = *failure;
  if (error == analysis::ValueAvailabilityError::kResourceLimit) throw PhiCopyError::kResourceLimit;
  if (error == analysis::ValueAvailabilityError::kWorkLimit) throw PhiCopyError::kWorkLimit;
  throw PhiCopyError::kFlow;
}
struct PhiBindingIdentities {
  std::vector<analysis::ValueId> canonical;
  std::vector<std::uint8_t> joined;
};
inline PhiBindingIdentities PhiIdentities(const analysis::ValueProgram& graph,
    CopyBudget& budget, std::span<const ForOfUseDisposition> for_of,
    CatchPhiBindings catch_bindings, std::span<const analysis::ValueId> checked = {}) {
  // Both flows preserve exact incoming uses. Identity transport adds no
  // mutable phi write; the same SCC equations own its source projection.
  const auto mode = for_of.empty() ? analysis::ValueIdentityMode::kComponents :
      analysis::ValueIdentityMode::kTrivialEquations;
  const auto check_error = [](analysis::ValueSimplifyError error) {
    throw error == analysis::ValueSimplifyError::kWorkLimit ? PhiCopyError::kWorkLimit :
        error == analysis::ValueSimplifyError::kResourceLimit ? PhiCopyError::kResourceLimit : PhiCopyError::kFlow;
  };
  PhiBindingIdentities identities;
  if (checked.empty()) {
    auto indexed = analysis::AnalyzeValueIdentities(graph, budget.Remaining(), mode);
    if (const auto* error = std::get_if<analysis::ValueSimplifyError>(&indexed)) check_error(*error);
    auto& result = std::get<analysis::ValueIdentities>(indexed);
    budget.Admit(result.allocated_bytes, 1); budget.Step(result.work);
    identities.canonical = std::move(result.canonical);
  } else {
    budget.Reserve(identities.canonical, checked.size()); budget.Step(checked.size());
    identities.canonical.assign(checked.begin(), checked.end());
  }
  if (catch_bindings == CatchPhiBindings::kEquivalent) {
    budget.Array(identities.joined, graph.values.size());
    const auto coalesced = analysis::CoalesceValuePhis(graph, identities.canonical,
        identities.joined, budget.Remaining());
    if (const auto* error = std::get_if<analysis::ValueSimplifyError>(&coalesced)) check_error(*error);
    budget.Step(std::get<std::uint64_t>(coalesced));
  }
  return identities;
}
inline std::vector<std::optional<analysis::ValueId>> PhiIdentityRoots(
    const analysis::ValueProgram& graph, std::span<const analysis::ValueId> identities,
    const analysis::DominatorTree* dominators, CopyBudget& budget,
    std::span<const ForOfUseDisposition> for_of, bool& has_phi_binding_roots, CatchPhiBindings catch_bindings,
    std::span<const std::uint8_t> joined) {
  if (!graph.phases.empty() && (!for_of.empty() || catch_bindings != CatchPhiBindings::kPreserve)) {
    RequirePhiCopy(dominators, PhiCopyError::kFlow);
    TreeCheckBudget checked(budget.Remaining());
    try {
      auto roots = IndexPhasedPhiAliases(graph, identities, *dominators, checked, has_phi_binding_roots, for_of,
          catch_bindings, joined);
      budget.Step(checked.Work()); budget.Admit(checked.Bytes(), 1);
      return roots;
    } catch (TreeStructureError error) {
      throw error == TreeStructureError::kResourceLimit ? PhiCopyError::kResourceLimit :
          error == TreeStructureError::kWorkLimit ? PhiCopyError::kWorkLimit : PhiCopyError::kFlow;
    }
  }
  std::vector<std::optional<analysis::ValueId>> roots;
  has_phi_binding_roots = false;
  for (std::uint32_t i = 0; i < graph.values.size(); ++i) {
    budget.Step();
    if (const auto source = SourcePhiAlias(graph, identities, analysis::ValueId{i})) {
      if (roots.empty()) budget.Array(roots, graph.values.size());
      roots[i] = source;
    }
  }
  return roots;
}
inline void CheckPhiAliasRoots(const analysis::ValueProgram& graph, const PhiCopies& plan,
    const analysis::DominatorTree* dominators, CopyBudget& budget,
    std::span<const ForOfUseDisposition> for_of,
    std::span<const analysis::ValueId> checked_identities = {}) {
  if (plan.equivalent_bindings) {
    RequirePhiCopy(plan.catch_bindings == CatchPhiBindings::kEquivalent &&
        plan.identity_roots.empty(), PhiCopyError::kInput);
    if (plan.CheckedEquivalentBindings(graph, for_of)) return;
  }
  const auto computed = checked_identities.empty() || plan.catch_bindings == CatchPhiBindings::kEquivalent
      ? PhiIdentities(graph, budget, for_of, plan.catch_bindings, checked_identities)
      : PhiBindingIdentities{};
  const auto identities = computed.canonical.empty() ? checked_identities : std::span(computed.canonical);
  bool has_phi_binding_roots = false;
  const auto roots = PhiIdentityRoots(graph, identities, dominators, budget, for_of, has_phi_binding_roots,
      plan.catch_bindings, computed.joined);
  budget.Step(roots.size());
  RequirePhiCopy(std::ranges::equal(roots, plan.IdentityRoots()) &&
      has_phi_binding_roots == plan.has_phi_binding_roots,
      PhiCopyError::kInput);
}
// Shared implementation behind explicit normal/phased entry points. The mode
// is checked against both the graph proof and retained plan, not caller text.
std::variant<std::uint64_t, PhiCopyError> VerifyPhiCopiesForFlow(
    const analysis::ValueProgram& graph, const PhiCopies& plan,
    analysis::SemanticBudget allowance, PhiFlow flow, std::span<const ForOfUseDisposition> for_of = {});
// Both callers check SSA flow and identity roots before checking the layout.
// The builder uses the proof it just derived. External checks rederive it.
void CheckPhiCopyLayout(const analysis::ValueProgram& graph, const PhiCopies& plan,
    CopyBudget& budget, std::span<const ForOfUseDisposition> for_of);
inline bool PhiInput(const analysis::OperandUse& use) {
  return use.life == analysis::ValueLife::kLive && std::holds_alternative<analysis::ValueId>(use.owner);
}
// A copy already consumed by the iterator close has no separate enumeration
// copy, even when it carries an enclosing for-in protocol value.
inline PhiCopyUse ProtocolPhiUse(analysis::UseId id, std::span<const ForOfUseDisposition> for_of,
                                 bool for_in) {
  if (!for_of.empty() && for_of[id.value].protocol) return PhiCopyUse::kForOfProtocol;
  return for_in ? PhiCopyUse::kForInProtocol : PhiCopyUse::kRetained;
}
inline analysis::ValueOperand PhiCopySource(const analysis::ValueProgram& graph,
    analysis::UseId input, std::span<const ForOfUseDisposition> for_of) {
  if (!for_of.empty()) {
    const auto& disposition = for_of[input.value];
    if (const auto source = disposition.transport_source) {
      RequirePhiCopy(!disposition.protocol && source->value < graph.uses.size(), PhiCopyError::kInput);
      return graph.uses[source->value].operand;
    }
  }
  return graph.uses[input.value].operand;
}
inline ParallelCopy ScheduledPhiCopy(ParallelCopy copy,
    std::span<const std::optional<analysis::ValueId>> aliases) {
  // An alias reads the anchor's actual storage. Count that dependency
  // before scheduling so a parallel write cannot clobber the old value.
  if (const auto* source = std::get_if<analysis::ValueId>(&copy.source); source && !aliases.empty())
    if (const auto anchor = aliases[source->value]) copy.source = *anchor;
  return copy;
}
inline bool AdmitsPhiValue(PhiDomain domain, analysis::ValueKinds kinds) {
  return kinds.IsLanguage() || (domain == PhiDomain::kHoleTransport && IsHoleTransportDomain(kinds));
}
inline bool AdmitsCatchSnapshotValue(const EvaluationPlan& plan, analysis::ValueKinds kinds) {
  const auto domain = plan.holes && plan.holes->phi_transport && plan.phis
      ? plan.phis->domain : PhiDomain::kLanguage;
  return AdmitsPhiValue(domain, kinds);
}
inline void CheckPhiDomain(const analysis::ValueProgram& graph, const analysis::OperandUse& use,
    PhiDomain domain) {
  const auto destination = std::get<analysis::ValueId>(use.owner);
  RequirePhiCopy(AdmitsPhiValue(domain, graph.values[destination.value].domain), PhiCopyError::kDomain);
  if (const auto* source = std::get_if<analysis::ValueId>(&use.operand))
    RequirePhiCopy(AdmitsPhiValue(domain, graph.values[source->value].domain), PhiCopyError::kDomain);
}
}  // namespace abcd::source
#endif
