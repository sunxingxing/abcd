// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../analysis/value_operation.h"
#include "cell_evaluation.h"
#include "cell_assembly.h"
#include "../analysis/method_analysis_context.h"

#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>

#include "../analysis/value_flow.h"
#include "environment_renewal_binding.h"
#include "evaluation_input_scope.h"
#include "recovery_scratch.h"

namespace abcd::source {
namespace {
using Error = CellEvaluationError;
using CellFlow = CellAssemblyMode;
template <class E> [[noreturn]] void Fail(E error, Error failure) {
  if (error == E::kResourceLimit) throw Error::kResourceLimit;
  if (error == E::kWorkLimit) throw Error::kWorkLimit;
  throw failure;
}
template <class T, class E> T Take(std::variant<T, E> result, Error failure) {
  if (auto* value = std::get_if<T>(&result)) return std::move(*value);
  Fail(std::get<E>(result), failure);
}
void Identities(const analysis::ValueProgram& graph, const CellPlan& cells, IncomingCells incoming, EvaluationInputSite* failure = nullptr) {
  switch (incoming) {
    case IncomingCells::kReject: case IncomingCells::kConditional: break;
    default: throw Error::kInitialization;
  }
  for (const auto& cell : cells.cells) {
    if (std::holds_alternative<IncomingCell>(cell.storage) && incoming == IncomingCells::kReject)
      throw Error::kInitialization;
  }
  for (const auto& op : graph.ops) {
    if (op.life != analysis::ValueLife::kLive || !IsEnvironmentState(op.operation)) continue;
    EvaluationInputScope site(failure, {EvaluationInputCheck::kCellIdentity,
        analysis::OpId{static_cast<std::uint32_t>(&op - graph.ops.data())}, {}, op.result});
    const bool result = !analysis::IsValueOperation<analysis::ValueEnvironmentPop>(op.operation);
    if (op.use_count != 0 || op.result.has_value() != result) throw Error::kInternalIdentity;
    if (op.result && (graph.values[op.result->value].first_use ||
        graph.values[op.result->value].domain != analysis::ValueKinds::Environment()))
      throw Error::kInternalIdentity;
  }
}
}  // namespace
std::optional<analysis::ValueId> InitializedCellGuardInput(const analysis::ValueProgram& graph, const CellEvaluation& cells, analysis::OpId id) {
  if (id.value >= graph.ops.size() || cells.initialization.revision != graph.revision ||
      cells.initialization.cfg_revision != graph.cfg_revision) return {};
  const auto& guard = graph.ops[id.value];
  if (guard.life != analysis::ValueLife::kLive || !analysis::IsValueOperation<analysis::ValueGuard>(guard.operation) ||
      guard.result || guard.use_count != 1 || guard.first_use.value >= graph.uses.size()) return {};
  const auto& use = graph.uses[guard.first_use.value];
  const auto* owner = std::get_if<analysis::OpId>(&use.owner);
  const auto* value = std::get_if<analysis::ValueId>(&use.operand);
  if (!owner || *owner != id || use.life != analysis::ValueLife::kLive ||
      use.role != analysis::OperandRole::kGuardValue || use.purpose != analysis::ReadPurpose::kOperand ||
      !value || value->value >= graph.values.size()||cells.identities.canonical.size()!=graph.values.size()) return {};
  const auto root=cells.identities.canonical[value->value];
  if(root.value>=graph.values.size()||graph.values[value->value].life!=analysis::ValueLife::kLive||
      !graph.values[value->value].domain.IsLanguage())return {};
  const auto& definition = graph.values[root.value];
  const auto* result = std::get_if<analysis::OpResult>(&definition.origin);
  if (!result || definition.life != analysis::ValueLife::kLive || !definition.domain.IsLanguage() ||
      result->op.value >= graph.ops.size() || result->op.value >= cells.initialization.reads.size()) return {};
  const auto& load = graph.ops[result->op.value];
  if (load.life != analysis::ValueLife::kLive || load.result != root ||
      !analysis::IsValueOperation<analysis::ValueLexicalLoad>(load.operation)) return {};
  const auto& witness = cells.initialization.reads[result->op.value];
  if(std::holds_alternative<StoredInitialization>(witness) ||
      (cells.incoming == IncomingCells::kConditional && std::holds_alternative<IncomingInitialization>(witness)))return root;
  return {};
}
namespace {
struct DeferredActivation {
  std::optional<analysis::DominatorTree> flow;
  std::vector<std::optional<analysis::WorkBlockId>> commits;
  Error failure = Error::kInitialization;
  bool Fail(Error error) { failure = error; return false; }
  template<class T> bool FlowFailure(const T& checked) {
    const auto* error = std::get_if<analysis::ValueAvailabilityError>(&checked);
    return Fail(error && *error == analysis::ValueAvailabilityError::kResourceLimit ? Error::kResourceLimit :
        error && *error == analysis::ValueAvailabilityError::kWorkLimit ? Error::kWorkLimit : Error::kInitialization);
  }
  bool Before(const analysis::ValueProgram& graph, analysis::OpId allocation,
      analysis::OpId store) {
    if (!flow) {
      if (graph.phases.empty()) {
        auto checked = analysis::VerifyValueFlow(graph);
        auto* proof = std::get_if<analysis::ValueFlowProof>(&checked);
        if (!proof) return FlowFailure(checked);
        flow.emplace(std::move(proof->dominators));
      } else {
        commits.resize(graph.ops.size());
        auto checked = analysis::VerifyPhasedValueFlow(graph);
        auto* proof = std::get_if<analysis::PhasedValueFlowProof>(&checked);
        if (!proof) return FlowFailure(checked);
        for (std::size_t b = 0; b < graph.phases.size(); ++b) {
          const auto& phase = graph.phases[b];
          if (phase.phase != analysis::ExceptionPhase::kCommit) continue;
          if (!phase.operation || commits[phase.operation->value]) return false;
          commits[phase.operation->value] = analysis::WorkBlockId{static_cast<std::uint32_t>(b)};
        }
        flow.emplace(std::move(proof->dominators));
      }
    }
    const auto& a = graph.ops[allocation.value]; const auto& s = graph.ops[store.value];
    if (!commits.empty()) return commits[allocation.value] &&
        flow->Dominates({commits[allocation.value]->value}, {s.block.value});
    return a.block == s.block ? a.order < s.order :
        flow->Dominates({a.block.value}, {s.block.value});
  }
};
// One deferred entry: allocated storage and a live first store that is either
// in the allocation's block after it, with no access of the cell in between,
// or the cell's only store, in another block. Local reads separately need a
// dominating store (CellInitializations); the owner tree places the store.
bool DeferredStore(const analysis::ValueProgram& graph, const CellPlan& plan, CellId cell,
    analysis::OpId store, DeferredActivation& activation) {
  if (cell.value >= plan.cells.size() || store.value >= graph.ops.size() ||
      store.value >= plan.operations.size() || plan.operations[store.value] != cell) return false;
  const auto* local = std::get_if<AllocatedCell>(&plan.cells[cell.value].storage);
  const auto& op = graph.ops[store.value];
  if (!local || local->allocation.value >= graph.ops.size() || op.life != analysis::ValueLife::kLive ||
      !analysis::IsValueOperation<analysis::ValueLexicalStore>(op.operation)) return false;
  const auto& entry = plan.cells[cell.value];
  const auto first = plan.accesses.begin() + entry.first, last = first + entry.count;
  const auto found = std::lower_bound(first, last, store,
      [](const CellAccess& access, analysis::OpId id) { return access.operation < id; });
  if (found == last || found->operation != store || found->kind != CellAccessKind::kStore) return false;
  if (graph.ops[local->allocation.value].block != op.block) {
    // The only store of this cell: count stores among its sorted accesses.
    if (!activation.Before(graph, local->allocation, store)) return false;
    if (std::count_if(first, last, [](const CellAccess& access) { return access.kind == CellAccessKind::kStore; }) == 1)
      return true;
    // Several stores: the declaring store dominates every other access of the
    // cell, so it is the first execution of each path (`let t = null; …
    // t = later;`). Each check is one dominance query.
    for (auto it = first; it != last; ++it) {
      if (it->operation == store) continue;
      if (!activation.Before(graph, store, it->operation)) return false;
    }
    return true;
  }
  // Same block: accesses are sorted by operation and one block owns a
  // contiguous range, so the access just before this store must precede the
  // allocation, which itself precedes the store.
  return local->allocation < store && (found == first || std::prev(found)->operation < local->allocation);
}
}  // namespace
bool MarkDeferredCells(const analysis::ValueProgram& graph,
    CellEvaluation& cells, std::span<const DeferredCellInitialization> deferred,
    std::optional<std::size_t>* rejected, CellEvaluationError* failure) {
  if (failure) *failure = Error::kInitialization;
  const auto fail = [&](Error error) { if (failure) *failure = error; return false; };
  if (rejected) rejected->reset();
  const auto count = cells.cells.cells.size();
  const bool has_declarations = !cells.deferred.empty();
  if (cells.cells.revision != graph.revision || cells.cells.cfg_revision != graph.cfg_revision ||
      (has_declarations && cells.deferred.size() != count)) return false;
  // Keep requests separate from retained declarations. A matching retained
  // store is validated once on the current graph before reuse.
  std::vector<std::optional<analysis::OpId>> requested(count);
  DeferredActivation activation;
  for (const auto& entry : deferred) {
    if (rejected) *rejected = static_cast<std::size_t>(&entry - deferred.data());
    if (entry.cell.value >= requested.size()) return false;
    if (!cells.cells.renewals.empty()) {
      const auto* renewal = FindRenewedCell(cells.cells, entry.cell);
      if (renewal && std::holds_alternative<CarriedCellBinding>(renewal->binding)) return false;
    }
    if (has_declarations) {
      const auto retained = cells.deferred[entry.cell.value];
      if (retained && *retained != entry.store) return false;
    }
    auto& slot = requested[entry.cell.value];
    if (slot) { if (*slot != entry.store) return false; continue; }
    if (!DeferredStore(graph, cells.cells, entry.cell, entry.store, activation)) return fail(activation.failure);
    slot = entry.store;
  }
  if (has_declarations) {
    for (std::size_t i = 0; i < count; ++i)
      if (requested[i]) cells.deferred[i] = requested[i];
  } else {
    cells.deferred = std::move(requested);
  }
  if (rejected) rejected->reset();
  return true;
}
bool VerifyDeferredCells(const analysis::ValueProgram& graph,
    const CellEvaluation& cells, CellEvaluationError* failure) {
  if (failure) *failure = Error::kInitialization;
  const auto fail = [&](Error error) { if (failure) *failure = error; return false; };
  if (cells.deferred.empty()) return true;
  if (cells.deferred.size() != cells.cells.cells.size() || cells.cells.revision != graph.revision ||
      cells.cells.cfg_revision != graph.cfg_revision) return false;
  DeferredActivation activation;
  for (std::size_t i = 0; i < cells.deferred.size(); ++i) {
    if (cells.deferred[i] && !DeferredStore(graph, cells.cells, CellId{static_cast<std::uint32_t>(i)},
        *cells.deferred[i], activation)) return fail(activation.failure);
  }
  return true;
}
bool IsInitializedCellGuard(const analysis::ValueProgram& graph, const CellEvaluation& cells, analysis::OpId id) {
  return InitializedCellGuardInput(graph,cells,id).has_value();
}
bool IsEnvironmentState(const analysis::ValueOperation& operation) {
  return analysis::IsValueOperation<analysis::ValueEnvironmentPush>(operation) ||
      analysis::IsValueOperation<analysis::ValueEnvironmentPop>(operation) ||
      analysis::IsValueOperation<analysis::ValueCurrentEnvironment>(operation);
}
bool NeedsCellEvaluation(const analysis::ValueOperation& operation) {
  return IsEnvironmentState(operation) || analysis::IsValueOperation<analysis::ValueLexicalLoad>(operation) ||
      analysis::IsValueOperation<analysis::ValueLexicalStore>(operation);
}
namespace {
std::variant<std::monostate, CellEvaluationError> VerifyEvaluation(
    const analysis::ValueProgram& graph, const CellEvaluation& plan,
    CellFlow flow, EvaluationInputSite* failure) {
  try {
    if (!plan.environments) throw Error::kEnvironment;
    const auto& environments = *plan.environments;
    // VerifyCellInitializations checks CellPlan and its supplied environment
    // transitions independently. Rebuilding here would hide stale plan facts.
    const auto verify_initialization = flow == CellFlow::kPhased
        ? VerifyPhasedCellInitializations : VerifyCellInitializations;
    Take(verify_initialization(graph, environments, plan.cells, plan.initialization.closure_writes,
                               plan.initialization), Error::kInitialization);
    if (graph.environment_renewal) {
      VerifyRenewalTopologyInput(graph);
      for (const auto& renewal : plan.cells.renewals) {
        const auto declaration = renewal.cell.value < plan.deferred.size()
            ? plan.deferred[renewal.cell.value] : std::nullopt;
        if (const auto* reset = std::get_if<ResetCellBinding>(&renewal.binding)) {
          if (declaration != reset->initializer) throw Error::kInitialization;
        } else if (declaration) {
          throw Error::kInitialization;
        }
      }
    }
    Identities(graph, plan.cells, plan.incoming, failure);
    analysis::ValueIdentities standalone;
    const auto* reference = Take(analysis::MethodAnalysisContext::Components(graph, standalone),
                                 Error::kInternalIdentity);
    if (plan.identities.canonical != reference->canonical) throw Error::kInternalIdentity;
    return std::monostate{};
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<CellEvaluation, CellEvaluationError> BuildEvaluation(
    const analysis::ValueProgram& graph, IncomingCells incoming,
    analysis::ClosureWrites writes, CellFlow flow, std::span<const CellDemand> demands,
    std::span<const IncomingCell> entry_demands, EvaluationInputSite* failure,
    std::span<const CellStorage> binding_demands) {
  try {
    const analysis::EnsureMethodAnalysis method_analysis(graph);
    const auto build_environments = flow == CellFlow::kPhased
        ? analysis::BuildPhasedValueEnvironments : analysis::BuildValueEnvironments;
    auto environments = Take(build_environments(graph), Error::kEnvironment);
    auto built = BuildInitializedCellPlan(graph, environments, writes, flow, demands, entry_demands, binding_demands);
    if (const auto* error = std::get_if<CellError>(&built)) Fail(*error, Error::kCells);
    if (const auto* error = std::get_if<CellInitializationError>(&built)) Fail(*error, Error::kInitialization);
    auto& [cells, initialization] = std::get<InitializedCellPlan>(built);
    Identities(graph, cells, incoming, failure);
    // The returned plan outlives the method and may be edited by callers.
    // Keep its map separate from the graph proof used by the verifier.
    analysis::ValueIdentities standalone;
    const auto* reference = Take(analysis::MethodAnalysisContext::Components(graph, standalone),
                                 Error::kInternalIdentity);
    auto identities = *reference;
    auto topology = std::make_shared<analysis::ValueEnvironments>(std::move(environments));
    CellEvaluation result{std::move(cells),
                          std::move(initialization),
                          incoming,
                          std::move(topology),
                          std::move(identities)};
    if (!result.cells.renewals.empty()) {
      result.deferred.resize(result.cells.cells.size());
      for (const auto& renewal : result.cells.renewals) {
        if (const auto* reset = std::get_if<ResetCellBinding>(&renewal.binding))
          result.deferred[renewal.cell.value] = reset->initializer;
      }
    }
    return result;
  } catch (Error error) { return error;
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace
std::variant<CellEvaluation, CellEvaluationError> BuildCellEvaluation(
    const analysis::ValueProgram& graph, IncomingCells incoming,
    analysis::ClosureWrites writes, std::span<const CellDemand> demands,
    std::span<const IncomingCell> entry_demands, EvaluationInputSite* failure,
    std::span<const CellStorage> binding_demands) {
  if (failure) *failure = {};
  return BuildEvaluation(graph, incoming, writes, CellFlow::kNormal, demands, entry_demands, failure, binding_demands);
}
std::variant<std::monostate, CellEvaluationError> VerifyCellEvaluation(
    const analysis::ValueProgram& graph, const CellEvaluation& plan, EvaluationInputSite* failure) {
  if (failure) *failure = {};
  return VerifyEvaluation(graph, plan, CellFlow::kNormal, failure);
}
std::variant<CellEvaluation, CellEvaluationError> BuildPhasedCellEvaluation(
    const analysis::ValueProgram& graph, IncomingCells incoming,
    analysis::ClosureWrites writes, std::span<const CellDemand> demands, EvaluationInputSite* failure,
    std::span<const IncomingCell> entry_demands) {
  if (failure) *failure = {};
  return BuildEvaluation(graph, incoming, writes, CellFlow::kPhased, demands, entry_demands, failure, {});
}
std::variant<std::monostate, CellEvaluationError> VerifyPhasedCellEvaluation(
    const analysis::ValueProgram& graph, const CellEvaluation& plan, EvaluationInputSite* failure) {
  if (failure) *failure = {};
  return VerifyEvaluation(graph, plan, CellFlow::kPhased, failure);
}
std::variant<VerifiedCellEvaluation, CellEvaluationError> VerifiedCellEvaluation::Check(
    const analysis::ValueProgram& graph, const CellEvaluation& plan, EvaluationInputSite* failure) {
  if (failure) *failure = {};
  const auto checked = VerifyEvaluation(graph, plan,
      graph.phases.empty() ? CellFlow::kNormal : CellFlow::kPhased, failure);
  if (const auto* error = std::get_if<CellEvaluationError>(&checked)) return *error;
  return VerifiedCellEvaluation(graph, plan);
}
}  // namespace abcd::source
