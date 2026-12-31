// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "member_installation.h"
#include "evaluation_liveness.h"
#include "edge_copy_index.h"
#include "evaluation_aliases.h"
#include "for_in_evaluation.h"
#include "for_of_evaluation.h"
#include "logical_evaluation.h"
#include "phi_copy_checks.h"

#include <new>
#include <algorithm>
#include <bit>
#include "tree_checks.h"
#include <stdexcept>
#include "../analysis/value_edits.h"

namespace abcd::source {
std::optional<analysis::ValueOperand> PhiInputDemand(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::UseId id) {
  using namespace analysis;
  const auto& use = graph.uses[id.value];
  const auto* target = std::get_if<ValueId>(&use.owner);
  if (!target || !plan.phis) return use.operand;
  const auto for_of = plan.for_of ? std::span<const ForOfUseDisposition>{plan.for_of->uses}
                               : std::span<const ForOfUseDisposition>{};
  const auto projection = ProtocolPhiUse(id, for_of, plan.for_in && plan.for_in->uses[id.value]);
  if (projection != PhiCopyUse::kRetained) {
    const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
    if (!edge || graph.edges[edge->value].kind != FlowEdgeKind::kException ||
        (plan.exceptions && ConsumedCopyUse(plan.exceptions->projection, projection))) return {};
    return use.operand;
  }
  if (const auto root = plan.phis->IdentityRoot(*target)) return ValueOperand{*root};
  return use.operand;
}
namespace {
std::optional<EvaluationStorageLifetime> StorageLifetime(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::ValueId id) {
  using namespace analysis;
  const auto& value = graph.values[id.value];
  if (value.life != ValueLife::kLive) return {};
  if (plan.for_of && id.value < plan.for_of->bindings.size() && plan.for_of->bindings[id.value])
    return EvaluationStorageLifetime::kIteration;
  if (plan.for_in && id.value < plan.for_in->values.size() && plan.for_in->values[id.value] &&
      plan.for_in->values[id.value]->role == ForInRole::kNextResult)
    return EvaluationStorageLifetime::kIteration;
  return std::visit([&](const auto& origin) -> std::optional<EvaluationStorageLifetime> {
    using T = std::decay_t<decltype(origin)>;
    if constexpr (std::is_same_v<T, EntryDefinition>) {
      if (std::holds_alternative<ParameterEntry>(origin) || std::holds_alternative<ReceiverEntry>(origin))
        return EvaluationStorageLifetime::kInvocation;
    } else if constexpr (std::is_same_v<T, PhiDefinition>) {
      if (plan.phis) return EvaluationStorageLifetime::kInvocation;
    } else if constexpr (std::is_same_v<T, CatchDefinition>) {
      if (plan.exceptions) return EvaluationStorageLifetime::kHandler;
    } else {
      static_assert(std::is_same_v<T, OpResult>);
      if (origin.op.value >= plan.operations.size()) return {};
      const auto& placement = plan.operations[origin.op.value];
      // The paired inline conversion leaves the updated value in its own
      // scratch binding. A later selection reads it without replaying the
      // update. Original control and dominance still govern availability.
      if (const auto conversion = InlinePostfixOwner(graph, plan, origin.op);
          conversion && NumericScratch(graph, plan, *conversion))
        return EvaluationStorageLifetime::kInvocation;
      if ((placement.kind == EvaluationKind::kRoot || placement.kind == EvaluationKind::kPredicateSnapshot) &&
          placement.temporary) return EvaluationStorageLifetime::kInvocation;
    }
    return {};
  }, value.origin);
}
}  // namespace
bool HasRetainedEvaluationValue(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::ValueId id) {
  return RetainedEvaluationLifetime(graph, plan, id).has_value();
}
std::optional<EvaluationStorageLifetime> RetainedEvaluationLifetime(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::ValueId id) {
  if (id.value >= graph.values.size() || !graph.values[id.value].domain.IsLanguage()) return {};
  return StorageLifetime(graph, plan, id);
}
bool HasRetainedCatchSnapshotValue(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::ValueId id) {
  return id.value < graph.values.size() && AdmitsCatchSnapshotValue(plan, graph.values[id.value].domain) &&
      StorageLifetime(graph, plan, id).has_value();
}
bool IsArrayCursorInput(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, const analysis::OperandUse& use) {
  using namespace analysis;
  const auto* owner = std::get_if<OpId>(&use.owner);
  if (!owner || !IsArrayInitialization(plan, *owner)) return false;
  // The independently verified construction uses these indices to prove
  // native element placement. They are absent from the source operands.
  const auto& operation = graph.ops[owner->value].operation;
  if (use.role == OperandRole::kIndex && std::holds_alternative<ValueArraySpread>(operation)) {
    const auto* value = std::get_if<ValueId>(&use.operand);
    if (!value) return true;
    const auto id = ResolveEvaluationValue(plan, *value);
    const auto* result = std::get_if<OpResult>(&graph.values[id.value].origin);
    return !result || !std::holds_alternative<ValueInvoke>(graph.ops[result->op.value].operation);
  }
  return (use.role == OperandRole::kKey && std::holds_alternative<ValueComputedOwnWrite>(operation)) ||
         (use.role == OperandRole::kStoredValue && std::holds_alternative<ValueOwnWrite>(operation)) ||
         (use.role == OperandRole::kInput && std::holds_alternative<ValueUnary>(operation));
}
namespace {
template <class Observe>
void VisitGuardRecoveryReads(const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    const Observe& observe) {
  using namespace analysis;
  if (!plan.cells) return;
  const auto retain = [&](OpId guard) {
    if (const auto value = InitializedCellGuardInput(graph, *plan.cells, guard)) {
      observe(std::get<OpResult>(graph.values[value->value].origin).op);
    }
  };
  // Uniform staging assigns a guarded load the catch-save ownership of its
  // raw guard. The source can discharge that guard only if it preserves a
  // physical carrier for the save and the checked GetValue. Identity and
  // protocol copies do not own executable saves.
  if (plan.exception_stage_domain == ExceptionStageDomain::kUniform && plan.exceptions &&
      plan.phis && !plan.exceptions->slots.empty()) {
    if (plan.exceptions->placements.size() != plan.phis->bundles.size())
      throw EvaluationError::kOwnership;
    for (std::size_t b = 0; b < plan.exceptions->placements.size(); ++b) {
      const auto* stage = std::get_if<ThrowCopies>(&plan.exceptions->placements[b]);
      if (!stage) continue;
      if (stage->operation.value >= plan.operations.size()) throw EvaluationError::kOwnership;
      if (plan.operations[stage->operation.value].kind != EvaluationKind::kCellGuard) continue;
      const auto& bundle = plan.phis->bundles[b];
      if (bundle.first > plan.phis->projection.size() ||
          bundle.count > plan.phis->projection.size() - bundle.first) throw EvaluationError::kOwnership;
      if (StagedCopyCount(*plan.exceptions, *plan.phis, b)) retain(stage->operation);
    }
  }
  if (!plan.for_of) return;
  // Native close recovery consumes a physical read to prove the excluded TDZ
  // edge's provenance and close context. These are proof observations, even
  // when no language consumer uses the value. Index the sealed close entries;
  // never infer a demand from loop shape or an opcode/PC sequence.
  std::vector<std::pair<ExceptionNodeId, OpId>> phases;
  phases.reserve(graph.phases.size());
  for (const auto& phase : graph.phases) {
    if (phase.phase == ExceptionPhase::kBefore && phase.operation)
      phases.emplace_back(phase.input, *phase.operation);
  }
  std::sort(phases.begin(), phases.end());
  for (const auto& port : plan.for_of->events.ports) {
    if (port.pending.kind != PendingCompletionKind::kThrow) continue;
    const auto found = std::lower_bound(phases.begin(), phases.end(), port.entry.source,
        [](const auto& item, ExceptionNodeId input) { return item.first < input; });
    if (found == phases.end() || found->first != port.entry.source) continue;
    retain(found->second);
  }
  // A transparent cleanup can forward the guard failure before close entry.
  // Its sealed operation ownership identifies the handler independently of
  // block count, copies, jumps or the cleanup's instruction layout.
  for (const auto& exit : graph.exceptional_exits) {
    if (!exit.handler) continue;
    const auto instruction = graph.phases[exit.handler->entry.value].instruction;
    if (instruction.value >= graph.input.sites.size() || !graph.input.sites[instruction.value]) continue;
    const auto handler = *graph.input.sites[instruction.value];
    const auto& owner = plan.for_of->operations[handler.value];
    if (!owner || owner->role != ForOfRole::kForwarded) continue;
    retain(exit.op);
  }
}
}  // namespace
bool IsRetainedImmediateCopy(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId id) {
  const auto& placement = plan.operations[id.value];
  return placement.kind == EvaluationKind::kRoot && !placement.consumer &&
      (placement.temporary == TemporaryReason::kMultipleUses ||
       placement.temporary == TemporaryReason::kCrossRegionValue) &&
      ImmediateCopyOperand(graph, id).has_value();
}

std::optional<analysis::ValueOperand> RepeatedEvaluationOperand(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, const analysis::ValueOperand& operand) {
  using namespace analysis;
  const auto* value = std::get_if<ValueId>(&operand);
  if (!value || value->value >= graph.values.size()) return {};
  const auto* result = std::get_if<OpResult>(&graph.values[value->value].origin);
  if (result && result->op.value < plan.operations.size()) {
    const auto& placement = plan.operations[result->op.value];
    if (placement.kind == EvaluationKind::kElidedPure && placement.repeats_immediate)
      return ImmediateCopyOperand(graph, result->op);
  }
  if (!plan.literals || plan.literals->repeated_immediates.empty()) return {};
  return RepeatedLiteralOperand(graph, &*plan.literals, operand);
}

analysis::ValueOperand SourceOperands::Resolve(analysis::ValueOperand operand) {
  using namespace analysis;
  std::vector<ValueId> path;
  for (;;) {
    operand = ResolveEvaluationOperand(plan_, operand);
    if (const auto repeated = RepeatedEvaluationOperand(graph_, plan_, operand)) operand = *repeated;
    const auto* value = std::get_if<ValueId>(&operand);
    if (!value || !plan_.for_of) break;
    const auto* result = std::get_if<OpResult>(&graph_.values[value->value].origin);
    if (!result || plan_.operations[result->op.value].kind != EvaluationKind::kForOfEvent) break;
    const auto& op = graph_.ops[result->op.value];
    if (!std::holds_alternative<ValueCopy>(op.operation) ||
        plan_.for_of->bindings[value->value] || plan_.for_of->values[value->value]) break;
    if (const auto found = spills_.find(*value); found != spills_.end()) {
      operand = found->second;
      break;
    }
    // Stop at the first real storage, even when it holds another copy.
    RequireTree(CanErasePureOp(op) && op.use_count == 1 && path.size() < graph_.values.size(),
        TreeStructureError::kOwnership);
    path.push_back(*value);
    operand = graph_.uses[op.first_use.value].operand;
  }
  for (const auto spill : path) spills_.emplace(spill, operand);
  return operand;
}

bool HasForwardableSelectionValue(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::ValueId value) {
  // The chosen transport occurrence performs the save. Later reads of the
  // same transport, including keep edges, use that saved phi binding.
  return HasRetainedEvaluationValue(graph, plan, value) ||
      SavedTransport(graph, plan, value).has_value() ||
      RepeatedEvaluationOperand(graph, plan, value).has_value();
}

bool CanElideEvaluation(const analysis::ValueProgram& graph,
    const EvaluationPlan& plan, analysis::OpId id) {
  using namespace analysis;
  const auto& op = graph.ops[id.value];
  // A retained read/check pair owns one throwing event; raw load effects
  // alone cannot authorize erasing either member of that combined event.
  if (GuardedPeer(plan, id)) return false;
  // A named Hole check on an already materialized language-valued phi
  // cannot throw in the source domain. No defining operation is discharged:
  // the incoming copies still demand their values. In particular, an eager
  // approximate import keeps its original GetValue event and TDZ warning.
  // With lexical cells, the ordinary liveness pass applies the same test.
  // Guarded read pairs are already excluded above; a separate cell does
  // not affect this phi input or its language domain.
  if (const auto* guard = std::get_if<ValueGuard>(&op.operation)) {
    if (!guard->name || !plan.phis || !graph.phases.empty() ||
        op.life != ValueLife::kLive || op.result || op.use_count != 1 ||
        op.first_use.value >= graph.uses.size() || op.normal != LanguageEffect::kGuard ||
        op.before_throw != LanguageEffect::kGuard || op.exceptional != ExceptionalCompletion::kMayThrow)
      return false;
    const auto& use = graph.uses[op.first_use.value];
    const auto* owner = std::get_if<OpId>(&use.owner);
    const auto* input = std::get_if<ValueId>(&use.operand);
    if (!owner || *owner != id || use.life != ValueLife::kLive || use.incoming ||
        use.role != OperandRole::kGuardValue || use.purpose != ReadPurpose::kOperand ||
        !input || input->value >= graph.values.size()) return false;
    if (plan.cells && (input->value >= plan.cells->identities.canonical.size() ||
                       plan.cells->identities.canonical[input->value] != *input)) return false;
    const auto& value = graph.values[input->value];
    return value.life == ValueLife::kLive && value.domain.IsLanguage() &&
        std::holds_alternative<PhiDefinition>(value.origin);
  }
  if (CanErasePureOp(op)) return true;
  // A raw callable ABI read can be transported through compiler-private
  // lexical storage even where source has no callable self binding. Exact
  // cell identity and complete observation coverage discharge the write.
  // Keep ordinary language-valued writes in the source projection.
  if (plan.cells && plan.cell_coverage == EvaluationPlan::CellCoverage::kFamily &&
      op.exceptional == ExceptionalCompletion::kImpossible &&
      op.before_throw == LanguageEffect::kNone &&
      op.normal == (LanguageEffect::kEnvironmentRead | LanguageEffect::kLexicalWrite) &&
      std::holds_alternative<ValueLexicalStore>(op.operation)) {
    const auto& scope = *plan.cells;
    const auto cell_id = scope.cells.operations[id.value];
    if (!cell_id || FindRenewedCell(scope.cells, *cell_id) ||
        (cell_id->value < scope.deferred.size() && scope.deferred[cell_id->value])) return false;
    const auto& cell = scope.cells.cells[cell_id->value];
    if (cell.observed || !std::holds_alternative<AllocatedCell>(cell.storage)) return false;
    const auto* value = std::get_if<ValueId>(&graph.uses[op.first_use.value].operand);
    if (!value) return false;
    const auto& definition = graph.values[scope.identities.canonical[value->value].value];
    const auto* entry = std::get_if<EntryDefinition>(&definition.origin);
    return entry && std::holds_alternative<CallableEntry>(*entry);
  }
  // A lexical read invokes no user code. Its initialized-cell witness also
  // excludes observing a TDZ/hole; enclosing capture obligations still apply.
  if (!plan.cells || !std::holds_alternative<ValueLexicalLoad>(op.operation) ||
      !op.result || !graph.values[op.result->value].domain.IsLanguage() ||
      op.exceptional != ExceptionalCompletion::kImpossible ||
      op.before_throw != LanguageEffect::kNone ||
      op.normal != (LanguageEffect::kEnvironmentRead | LanguageEffect::kLexicalRead) ||
      plan.cells->initialization.revision != graph.revision ||
      plan.cells->initialization.cfg_revision != graph.cfg_revision ||
      id.value >= plan.cells->initialization.reads.size()) return false;
  const auto& proof = plan.cells->initialization.reads[id.value];
  return std::holds_alternative<StoredInitialization>(proof) ||
      (plan.cells->incoming == IncomingCells::kConditional &&
       std::holds_alternative<IncomingInitialization>(proof));
}
std::variant<std::uint64_t, EvaluationFailure> VerifyElidedPureEvaluations(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan) {
  using namespace analysis;
  using Error = EvaluationError;
  try {
    if (plan.operations.size() != graph.ops.size())
      return Error::kOwnership;
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& placement = plan.operations[i];
      if (placement.kind != EvaluationKind::kElidedPure) continue;
      const auto& op = graph.ops[i];
      if (op.life != ValueLife::kLive || !CanElideEvaluation(graph, plan, OpId{static_cast<std::uint32_t>(i)}) || placement.consumer || placement.temporary)
        return Error::kOwnership;
    }
    VisitGuardRecoveryReads(graph, plan, [&](OpId read) {
      if (plan.operations[read.value].kind == EvaluationKind::kElidedPure) throw Error::kOwnership;
    });
    if (plan.for_of) for (const auto& output : plan.for_of->outputs) {
      const auto input = ResolveEvaluationOperand(plan, ValueOperand{output.value});
      const auto* value = std::get_if<ValueId>(&input);
      const auto* producer = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
      if (producer && plan.operations[producer->op.value].kind == EvaluationKind::kElidedPure) return Error::kOwnership;
    }
    // Local closure certificate, O(ops + uses), independent of the builder's
    // backwards root worklist. Identity copies observe only the binding
    // retained by the phi proof; material copies keep their original read.
    for (std::uint32_t i = 0; i < graph.uses.size(); ++i) {
      const auto& use = graph.uses[i];
      if (use.life != ValueLife::kLive) continue;
      const auto* owner = std::get_if<OpId>(&use.owner);
      if (ArrayInitializations(plan) && owner && plan.operations[owner->value].kind == EvaluationKind::kAlias) continue;
      const auto demand = PhiInputDemand(graph, plan, UseId{i});
      if (!demand) continue;
      const auto input = ArrayInitializations(plan) || !SameCopyValue(*demand, use.operand) ?
          ResolveEvaluationOperand(plan, *demand) : *demand;
      const auto* value = std::get_if<ValueId>(&input);
      const auto* result = value ? std::get_if<OpResult>(&graph.values[value->value].origin) : nullptr;
      if (!result || plan.operations[result->op.value].kind != EvaluationKind::kElidedPure) continue;
      if (RepeatedEvaluationOperand(graph, plan, input)) continue;
      if (!owner || (plan.operations[owner->value].kind != EvaluationKind::kElidedPure &&
          !InstallationFlag(graph, use, plan.call_spread_contract) && !IsArrayCursorInput(graph, plan, use) &&
          !ForOfOperation(plan,*owner) &&
          !(!GuardedPeer(plan, *owner) && plan.cells && IsInitializedCellGuard(graph, *plan.cells, *owner))))
        return Error::kOwnership;
    }
    return std::uint64_t{};
  } catch (Error error) { return error;
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit :
        error == TreeStructureError::kResourceLimit ? Error::kResourceLimit : Error::kOwnership;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<EvaluationLivenessCost, EvaluationFailure> ElidePureEvaluations(
    const analysis::ValueProgram& graph, EvaluationPlan& plan) {
  using namespace analysis;
  using Error = EvaluationError;
  try {
    if (plan.operations.size() != graph.ops.size()) return Error::kInvalidGraph;
    std::vector<std::uint8_t> retained(graph.ops.size());
    std::vector<OpId> pending;
    pending.reserve(graph.ops.size());
    const auto mark = [&](OpId id) {
      if (retained[id.value]) return;
      retained[id.value] = 1;
      pending.push_back(id);
    };
    const auto operand = [&](const ValueOperand& use) {
      const auto input = ResolveEvaluationOperand(plan, use);
      if (const auto* id = std::get_if<ValueId>(&input))
        if (const auto* result = std::get_if<OpResult>(&graph.values[id->value].origin))
          mark(result->op);
    };
    VisitGuardRecoveryReads(graph, plan, mark);
    // Classical backwards mark from observable roots, O(ops + uses). An
    // identity input demands its retained value, not a VM snapshot copy.
    // Discharged guards do not observe their operand. Never drop a getter,
    // coercion, call, throw, environment mutation or control event.
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      if (graph.ops[i].life == ValueLife::kLive &&
          !(!GuardedPeer(plan, OpId{static_cast<std::uint32_t>(i)}) && plan.cells &&
            IsInitializedCellGuard(graph, *plan.cells, OpId{static_cast<std::uint32_t>(i)})) &&
          !CanElideEvaluation(graph, plan, OpId{static_cast<std::uint32_t>(i)}))
        mark({static_cast<std::uint32_t>(i)});
    }
    for (std::uint32_t i = 0; i < graph.uses.size(); ++i) {
      const auto& use = graph.uses[i];
      if (use.life != ValueLife::kLive || !std::holds_alternative<ValueId>(use.owner)) continue;
      if (const auto demand = PhiInputDemand(graph, plan, UseId{i})) operand(*demand);
    }
    if (plan.for_of) for (const auto& output : plan.for_of->outputs) {
      operand(ValueOperand{output.value});
    }
    for (std::size_t next = 0; next < pending.size(); ++next) {
      const auto& op = graph.ops[pending[next].value];
      for (std::uint32_t i = 0; i < op.use_count; ++i) {
        const auto& use = graph.uses[op.first_use.value + i];
        if (!InstallationFlag(graph, use, plan.call_spread_contract) && !IsArrayCursorInput(graph, plan, use)) operand(use.operand);
      }
    }
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const OpId id{static_cast<std::uint32_t>(i)};
      // A verified native event keeps its placement through the later
      // evaluation census. Classifying it as dead here would hide its
      // remaining reads until the protocol overwrites that classification.
      if (graph.ops[i].life == ValueLife::kLive && !retained[i] &&
          plan.operations[i].kind != EvaluationKind::kAlias &&
          !ForOfOperation(plan, id) && !ForInOperation(plan, id) &&
          CanElideEvaluation(graph, plan, id))
        plan.operations[i].kind = EvaluationKind::kElidedPure;
    }
    return EvaluationLivenessCost{};
  } catch (Error error) { return error;
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit :
        error == TreeStructureError::kResourceLimit ? Error::kResourceLimit : Error::kOwnership;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
