// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phi_copy_checks.h"
#include "literal_plan.h"
#include "for_in_plan.h"
#include "recovery_scratch.h"
#include "tree_checks.h"

#include <new>
#include <stdexcept>

namespace abcd::source {
class EquivalentPhiBindings {
 public:
  EquivalentPhiBindings(const analysis::ValueProgram& graph, PhiCopies& plan)
      : graph(&graph), revision(graph.revision), cfg_revision(graph.cfg_revision),
        roots(std::move(plan.identity_roots)), has_phi_binding_roots(plan.has_phi_binding_roots) {
    std::size_t bytes = 0;
    order = analysis::PhasedAvailabilityScope::ShareDominators(graph, bytes);
  }

  const analysis::ValueProgram* graph;
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::weak_ptr<const analysis::DominatorTree> order;
  std::vector<std::optional<analysis::ValueId>> roots;
  bool has_phi_binding_roots;
};

std::span<const std::optional<analysis::ValueId>> PhiCopies::IdentityRoots() const {
  return equivalent_bindings ? std::span{equivalent_bindings->roots} : std::span{identity_roots};
}

bool PhiCopies::CheckedEquivalentBindings(const analysis::ValueProgram& graph,
    std::span<const ForOfUseDisposition> for_of) const {
  if (!equivalent_bindings || !identity_roots.empty() || !for_of.empty() ||
      catch_bindings != CatchPhiBindings::kEquivalent ||
      equivalent_bindings->graph != &graph || equivalent_bindings->revision != graph.revision ||
      equivalent_bindings->cfg_revision != graph.cfg_revision ||
      equivalent_bindings->has_phi_binding_roots != has_phi_binding_roots) return false;
  // The checked graph's owning scope must still be live. A new graph at
  // a recycled address, even with initial revisions, needs a new proof.
  const auto order = equivalent_bindings->order.lock();
  return order && order.get() == analysis::PhasedAvailabilityScope::Dominators(graph);
}

namespace {
std::variant<PhiCopies, PhiCopyError> BuildCopies(
    const analysis::ValueProgram& graph, analysis::SemanticBudget allowance, PhiFlow flow,
    PhiDomain domain = PhiDomain::kLanguage, const ForInPlan* for_in = nullptr,
    std::span<const ForOfUseDisposition> for_of = {}, CatchPhiBindings catch_bindings = CatchPhiBindings::kPreserve) {
  try {
    CopyBudget budget(allowance);
    RequirePhiCopy(ValidPhiDomain(flow, domain), PhiCopyError::kDomain);
    RequirePhiCopy(ValidCatchPhiBindings(flow, catch_bindings), PhiCopyError::kFlow);
    const auto dominators = CheckPhiFlow(graph, budget, flow,
        !for_of.empty() || catch_bindings != CatchPhiBindings::kPreserve);
    RequirePhiCopy(graph.uses.size() <= std::numeric_limits<std::uint32_t>::max(), PhiCopyError::kResourceLimit);
    std::size_t count = 0;
    for (const auto& use : graph.uses) { budget.Step(); count += PhiInput(use); }
    PhiCopies result{graph.revision, graph.cfg_revision, {}, {}, {}};
    result.flow = flow;
    result.domain = domain;
    result.catch_bindings = catch_bindings;
    budget.Admit(1, sizeof(result));
    budget.Reserve(result.inputs, count);
    budget.Reserve(result.copies, count);
    if(!for_of.empty()){RequirePhiCopy(for_of.size()==graph.uses.size(),PhiCopyError::kInput);budget.Reserve(result.for_of_inputs,count);}
    if (for_in) {
      // The common evaluation entry proved this certificate before phi work.
      // VerifyPhiCopiesForFlow independently reconstructs it below.
      RequirePhiCopy(for_in->uses.size() == graph.uses.size(), PhiCopyError::kInput);
      budget.Reserve(result.for_in_inputs, count);
    }
    for (std::size_t i = 0; i < graph.uses.size(); ++i) {
      budget.Step();
      const auto& use = graph.uses[i];
      if (!PhiInput(use)) continue;
      const analysis::UseId input{static_cast<std::uint32_t>(i)};
      const auto projection = ProtocolPhiUse(input, for_of, for_in && for_in->uses[i]);
      if (projection == PhiCopyUse::kForOfProtocol) result.for_of_inputs.push_back(input);
      else if (projection == PhiCopyUse::kForInProtocol) result.for_in_inputs.push_back(input);
      else CheckPhiDomain(graph, use, domain);
      result.inputs.push_back(input);
    }
    std::sort(result.inputs.begin(), result.inputs.end(), [&](auto a, auto b) {
      budget.Step();
      const auto& left = *graph.uses[a.value].incoming;
      const auto& right = *graph.uses[b.value].incoming;
      return SameIncoming(left, right) ? a < b : IncomingLess(left, right);
    });
    std::size_t bundles = 0;
    for (std::size_t i = 0; i < result.inputs.size(); ++i) {
      budget.Step();
      const auto& use = graph.uses[result.inputs[i].value];
      if (i == 0 || !SameIncoming(*use.incoming, *graph.uses[result.inputs[i - 1].value].incoming)) ++bundles;
      // Schedule the actual source locations before eliminating self copies or
      // breaking cycles. inputs[i] still owns the original SSA occurrence.
      result.copies.push_back({std::get<analysis::ValueId>(use.owner), PhiCopySource(graph, result.inputs[i], for_of)});
    }
    budget.Reserve(result.bundles, bundles);
    std::size_t schedule_bytes = 0;
    const auto identities = PhiIdentities(graph, budget, for_of, catch_bindings);
    // A proved live binding needs no additional copy in the source schedule.
    result.identity_roots = PhiIdentityRoots(graph, identities.canonical, dominators.Get(), budget, for_of,
        result.has_phi_binding_roots, catch_bindings, identities.joined);
    budget.Array(result.projection,count);
    std::vector<ParallelCopy> effective; budget.Reserve(effective,count);
    for (std::size_t first = 0; first < count;) {
      budget.Step();
      const auto key = *graph.uses[result.inputs[first].value].incoming;
      auto end = first + 1;
      while (end < count && SameIncoming(key, *graph.uses[result.inputs[end].value].incoming)) { budget.Step(); ++end; }
      effective.clear(); std::optional<analysis::UseId> expression_input;
      for (auto i=first;i<end;++i) {
        budget.Step();
        const auto input = result.inputs[i];
        const auto projection = ProtocolPhiUse(input, for_of, for_in && for_in->uses[input.value]);
        if (projection != PhiCopyUse::kRetained) {
          result.projection[i] = projection;
          continue;
        }
        if (result.IdentityRoot(result.copies[i].destination)) {
          result.projection[i] = PhiCopyUse::kIdentity; continue;
        }
        effective.push_back(ScheduledPhiCopy(result.copies[i], result.IdentityRoots()));
        expression_input = result.inputs[i];
      }
      if (effective.size() != 1) expression_input.reset();
      auto built = BuildEdgeCopies(effective, budget.Remaining());
      auto* schedule = std::get_if<EdgeCopies>(&built);
      if (!schedule) throw PhiScheduleError(std::get<CopyError>(built));
      budget.Admit(schedule->allocated_bytes, 1); budget.Step(schedule->work);
      schedule_bytes += schedule->allocated_bytes; // Already bounded by the shared byte grant.
      result.bundles.push_back({key, static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(end - first), std::move(*schedule),expression_input});
      first = end;
    }
    CheckPhiCopyLayout(graph, result, budget, for_of);
    const auto identity_bytes = result.identity_roots.capacity() * sizeof(std::optional<analysis::ValueId>);
    std::size_t proof_bytes = 0;
    if (catch_bindings == CatchPhiBindings::kEquivalent && for_of.empty()) {
      // No borrowed protocol overlay can outlive or change the inputs baked
      // into this proof. Ordinary evaluation and the tree reuse it verbatim.
      TreeCheckBudget proof(budget.Remaining());
      result.equivalent_bindings = std::allocate_shared<EquivalentPhiBindings>(
          RecoveryAllocator<EquivalentPhiBindings>{proof}, graph, result);
      proof_bytes = proof.Bytes();
      budget.Admit(proof_bytes, 1);
    }
    result.allocated_bytes = sizeof(result) + schedule_bytes + identity_bytes + proof_bytes +
        (result.inputs.capacity() + result.for_in_inputs.capacity()+result.for_of_inputs.capacity()) * sizeof(analysis::UseId) + result.copies.capacity() * sizeof(ParallelCopy) +
        result.projection.capacity() * sizeof(PhiCopyUse) +
        result.bundles.capacity() * sizeof(PhiBundle);
    result.work = budget.Work();
    return result;
  } catch (PhiCopyError error) { return error;
  } catch (TreeStructureError error) {
    if (error == TreeStructureError::kResourceLimit) return PhiCopyError::kResourceLimit;
    if (error == TreeStructureError::kWorkLimit) return PhiCopyError::kWorkLimit;
    return PhiCopyError::kFlow;
  } catch (CopyError error) { return PhiScheduleError(error);
  } catch (const std::bad_alloc&) { return PhiCopyError::kResourceLimit;
  } catch (const std::length_error&) { return PhiCopyError::kResourceLimit; }
}
}  // namespace
std::variant<PhiCopies, PhiCopyError> BuildPhiCopies(
    const analysis::ValueProgram& graph, analysis::SemanticBudget allowance) {
  return BuildCopies(graph, allowance, PhiFlow::kNormal);
}
std::variant<PhiCopies, PhiCopyError> BuildPhasedPhiCopies(
    const analysis::ValueProgram& graph, analysis::SemanticBudget allowance, PhiDomain domain, const ForInPlan* for_in,
    std::span<const ForOfUseDisposition> for_of, CatchPhiBindings catch_bindings) {
  return BuildCopies(graph, allowance, PhiFlow::kPhased, domain, for_in, for_of, catch_bindings);
}
std::vector<std::optional<analysis::OpId>> IndexPhiLiteralEnds(
    const analysis::ValueProgram& graph, const LiteralPlan& literals, TreeCheckBudget& budget) {
  std::vector<std::optional<analysis::OpId>> ends;
  if (!graph.phases.empty()) return ends;
  budget.Array(ends, graph.ops.size());
  if (literals.arrays) for (const auto& array : literals.arrays->arrays) {
    budget.Step(); ends[array.allocation.value] = literals.arrays->steps[array.first + array.count - 1].operation;
  }
  for (const auto& object : literals.objects) {
    budget.Step(); if (object.form != LiteralForm::kExpression) continue;
    const auto& allocation = graph.ops[object.allocation.value];
    auto last = object.allocation; bool same_block = true;
    for (std::uint32_t i = 0; i < object.count; ++i) {
      budget.Step(); const auto id = literals.definitions[object.first + i];
      same_block &= graph.ops[id.value].block == allocation.block;
      last = std::max(last, id);
    }
    if (same_block) ends[object.allocation.value] = last;
  }
  return ends;
}
}  // namespace abcd::source
