// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "evaluation_aliases.h"
#include "../analysis/method_analysis_context.h"
#include "for_of_evaluation.h"
#include "flow_cycles.h"
#include "evaluation_liveness.h"
#include "function_object.h"
#include "phi_copy_checks.h"
#include "receiver_cell.h"

#include <algorithm>
#include <bit>
#include <tuple>
#include <new>
#include <stdexcept>
#include "../analysis/phased_availability_scope.h"
#include "../analysis/value_edits.h"
#include "../analysis/value_flow.h"
#include "../analysis/value_phi.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = EvaluationError;
// Only the checked phi schedule can redirect private transport to ordinary
// storage. Other iterator values retain the raw component identity.
ValueId ProtocolAnchor(const EvaluationPlan& plan, ValueId value, ValueId raw) {
  return plan.phis && ForOfValue(plan, value) ? plan.phis->IdentityRoot(value).value_or(raw) : raw;
}
void Require(bool condition, Error error) { if (!condition) throw error; }
std::optional<ValueId> StorageCopyInput(const ValueProgram& graph, const ValueOp& op) {
  if (op.life != ValueLife::kLive || !std::holds_alternative<ValueCopy>(op.operation) ||
      !CanErasePureOp(op) || !op.result || op.use_count != 1) return {};
  const auto& use = graph.uses[op.first_use.value];
  const auto* source = std::get_if<ValueId>(&use.operand);
  if (!source || use.life != ValueLife::kLive || use.role != OperandRole::kInput ||
      use.purpose != ReadPurpose::kOperand) return {};
  const auto& value = graph.values[source->value];
  // Keep stronger certified facts on a copy rather than replacing them with
  // an input whose domain would require a new refinement.
  const auto admitted = graph.values[op.result->value].domain;
  if (value.domain.IsEmpty() || value.domain.Join(admitted) != admitted) return {};
  return *source;
}
// An object pattern can read the selected source into a fresh register
// for each Get and again for the rest. Keep a phi's mutable binding only
// for single-use base copies consumed on the same activation, crossing
// pure copies on a unique fallthrough with no join, handler or phi write.
std::vector<std::optional<ValueId>> RestBaseCopies(const ValueProgram& graph) {
  std::vector<std::optional<ValueId>> result;
  if (graph.phases.empty()) return result;
  std::vector<std::uint8_t> sources;
  for (const auto& op : graph.ops) {
    if (op.life != ValueLife::kLive || !std::holds_alternative<ValueObjectRest>(op.operation) ||
        !op.use_count) continue;
    const auto* base = std::get_if<ValueId>(&graph.uses[op.first_use.value].operand);
    const auto* copy = base ? std::get_if<OpResult>(&graph.values[base->value].origin) : nullptr;
    if (!copy) continue;
    const auto input = StorageCopyInput(graph, graph.ops[copy->op.value]);
    if (!input || !std::holds_alternative<PhiDefinition>(graph.values[input->value].origin)) continue;
    if (sources.empty()) sources.resize(graph.values.size());
    sources[input->value] = 1;
  }
  if (sources.empty()) return result;
  std::vector<std::uint8_t> incoming(graph.blocks.size());
  for (const auto& edge : graph.edges)
    if (incoming[edge.target.value] < 2) ++incoming[edge.target.value];
  for (const auto& value : graph.values)
    if (const auto* phi = std::get_if<PhiDefinition>(&value.origin)) incoming[phi->block.value] = 2;
  const auto straight = [&](WorkBlockId from, WorkBlockId to) {
    const auto& block = graph.blocks[from.value];
    if (block.edge_count != 1 || incoming[to.value] != 1) return false;
    const auto& edge = graph.edges[block.first_edge.value];
    return edge.kind == FlowEdgeKind::kFallthrough && edge.target == to;
  };
  // Propagate the next non-copy endpoint backwards once. Many copies
  // may feed distinct later reads, but no prefix is rescanned.
  auto end = graph.ops.size();
  for (auto i = end; i-- > 0;) {
    const auto& op = graph.ops[i];
    const auto input = StorageCopyInput(graph, op);
    const auto* value = input ? std::get_if<OpResult>(&graph.values[op.result->value].origin) : nullptr;
    if (!value || !value->commit || i + 1 == graph.ops.size() ||
        !straight(op.block, *value->commit) || !straight(*value->commit, graph.ops[i + 1].block)) {
      end = i;
      continue;
    }
    if (!sources[input->value] || !graph.values[input->value].domain.IsLanguage()) continue;
    const auto use = graph.values[op.result->value].first_use;
    if (!use) continue;
    const auto& base = graph.uses[use->value];
    const auto* reader = std::get_if<OpId>(&base.owner);
    if (!reader || reader->value != end || base.next || base.role != OperandRole::kBase ||
        base.purpose != ReadPurpose::kOperand || base.life != ValueLife::kLive) continue;
    const auto& read = graph.ops[reader->value];
    if (read.life != ValueLife::kLive || read.first_use != *use ||
        (!std::holds_alternative<ValueObjectRest>(read.operation) &&
         !std::holds_alternative<ValueNamedRead>(read.operation))) continue;
    if (result.empty()) result.resize(graph.ops.size());
    result[i] = input;
  }
  return result;
}
// A join-local first read is executed on every activation of its phi.
// No other operation or exceptional departure intervenes. The checked SSA
// dominance of all copy uses therefore also proves the activation they see.
// Keep distinct snapshots for catch entries and parallel phi observations.
std::optional<ValueId> JoinCopy(const ValueProgram& graph, const ValueOp& op) {
  if (graph.phases.empty() || op.order != 0 ||
      graph.phases[op.block.value].phase == ExceptionPhase::kCatch) return {};
  const auto input = StorageCopyInput(graph, op);
  if (!input) return {};
  const auto& definition = graph.values[input->value];
  const auto* phi = std::get_if<PhiDefinition>(&definition.origin);
  if (!phi || phi->block != op.block || !definition.domain.IsLanguage()) return {};
  if (!definition.first_use || !graph.uses[definition.first_use->value].next) return {};
  // Two adjacent STA instructions can read the same accumulator phi:
  // one keeps the selected value and one feeds the nullish test. Only
  // admissible pure, same-input register copies can share that snapshot.
  for (auto use = definition.first_use; use; use = graph.uses[use->value].next) {
    if (*use == op.first_use) continue;
    const auto* reader = std::get_if<OpId>(&graph.uses[use->value].owner);
    if (!reader || StorageCopyInput(graph, graph.ops[reader->value]) != input) return {};
  }
  return input;
}
std::optional<ValueId> AliasInput(const ValueProgram& graph, const ValueOp& op) {
  const auto source = StorageCopyInput(graph, op);
  if (!source) return {};
  const auto& value = graph.values[source->value];
  // Phi targets are mutable during parallel edge copies; catch symbols have
  // handler-local scope. Keep their first read in the exact alias graph; the
  // phase planner may fuse that occurrence after proving scope and the no-write
  // interval. Later copies refer to its immutable SSA result without replay.
  if (const auto* entry = std::get_if<EntryDefinition>(&value.origin)) {
    if (!std::holds_alternative<ParameterEntry>(*entry) && !std::holds_alternative<ReceiverEntry>(*entry) &&
        !std::holds_alternative<CallableEntry>(*entry) && !std::holds_alternative<UndefinedLocalEntry>(*entry)) return {};
  } else if (!std::holds_alternative<OpResult>(value.origin)) return {};
  return source;
}
std::optional<ValueId> EnumerationStepTransport(const EvaluationPlan& plan, OpId operation) {
  return plan.for_in && !plan.for_in->step_transports.empty() ?
      plan.for_in->step_transports[operation.value] : std::nullopt;
}
std::vector<std::optional<ValueId>> IteratorStepTransports(const ValueProgram& graph,
    const EvaluationPlan& plan, const DominatorTree* dominators = nullptr) {
  std::vector<std::optional<ValueId>> transports;
  if (!plan.for_of || plan.for_of->identity.loops.empty()) return transports;
  std::vector<std::pair<ExceptionNodeId, WorkBlockId>> headers;
  headers.resize(plan.for_of->identity.loops.size());
  std::size_t count = 0;
  for (const auto& loop : plan.for_of->identity.loops) {
    if (!loop.header) continue;
    headers[count++] = {*loop.header, graph.ops[loop.advance.value].block};
  }
  if (!count) return transports;
  const auto by_header = [](const auto& item) { return item.first; };
  auto index = std::span{headers}.first(count);
  std::ranges::sort(index, [&](const auto& a, const auto& b) { return a.first < b.first; });
  DominatorTree local;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (op.life != ValueLife::kLive || !op.result || op.use_count != 1 ||
        !std::holds_alternative<ValueCopy>(op.operation) || !CanErasePureOp(op)) continue;
    const auto& use = graph.uses[op.first_use.value];
    const auto* input = std::get_if<ValueId>(&use.operand);
    if (!input || use.role != OperandRole::kInput || use.purpose != ReadPurpose::kOperand) continue;
    const auto& source = graph.values[input->value];
    const auto* phi = std::get_if<PhiDefinition>(&source.origin);
    if (!phi || !source.domain.IsLanguage() ||
        source.domain.Join(graph.values[op.result->value].domain) != graph.values[op.result->value].domain) continue;
    const auto header = graph.phases[phi->block.value].input;
    const auto at = std::ranges::lower_bound(index, header,
        [&](auto a, auto b) { return a < b; }, by_header);
    if (at == index.end() || at->first != header ||
        (at + 1 != index.end() && (at + 1)->first == header)) continue;
    const auto& result = std::get<OpResult>(graph.values[op.result->value].origin);
    if (!result.commit || *result.commit == phi->block) continue;
    if (!dominators) dominators = PhasedAvailabilityScope::Dominators(graph);
    if (!dominators) {
      auto checked = VerifyPhasedValueFlow(graph);
      const auto* proof = std::get_if<PhasedValueFlowProof>(&checked);
      if (!proof) {
        const auto error = std::get<ValueAvailabilityError>(checked);
        throw error == ValueAvailabilityError::kWorkLimit ? Error::kWorkLimit :
            error == ValueAvailabilityError::kResourceLimit ? Error::kResourceLimit : Error::kUnavailableValue;
      }
      local = std::move(std::get<PhasedValueFlowProof>(checked).dominators);
      dominators = &local;
    }
    if (!ValueAvailableAt(graph, *dominators, *input, *result.commit, 0) ||
        !ValueAvailableAt(graph, *dominators, *op.result, at->second, 0)) continue;
    // The raw copy executes before every advance, including the exhaustion
    // step. Source has no statement there. Read the current header phi: its
    // entry path bypasses this strictly dominated definition and original
    // uses require the copy again after any re-entry, as in for-in.
    if (transports.empty()) transports.resize(graph.ops.size());
    transports[i] = *input;
  }
  return transports;
}
bool PayloadTransport(const ValueProgram& graph,const EvaluationPlan& plan,OpId id) {
  if(!plan.for_of || !plan.for_of->completion_ports || !ForOfOperation(plan,id))return false;
  const auto& op=graph.ops[id.value];return op.result && !ForOfValue(plan,*op.result) &&
      std::holds_alternative<ValueCopy>(op.operation) && CanErasePureOp(op) &&
      graph.values[op.result->value].domain.IsLanguage();
}
const ValueIdentities& IdentityFacts(const ValueProgram& graph, ValueIdentities& standalone) {
  auto indexed = MethodAnalysisContext::Components(graph, standalone);
  if (const auto* error = std::get_if<ValueSimplifyError>(&indexed))
    throw *error == ValueSimplifyError::kWorkLimit ? Error::kWorkLimit :
        *error == ValueSimplifyError::kResourceLimit ? Error::kResourceLimit : Error::kOwnership;
  return *std::get<const ValueIdentities*>(indexed);
}
std::span<const ValueId> CatchIdentityFacts(const ValueProgram& graph,
    const EvaluationPlan& plan, ValueIdentities& computed) {
  if (plan.cells) return plan.cells->identities.canonical;
  if (plan.for_of) {
    const auto& iteration = plan.for_of->identity;
    Require(iteration.revision == graph.revision && iteration.cfg_revision == graph.cfg_revision,
        Error::kRevision);
    return iteration.canonical;
  }
  return IdentityFacts(graph, computed).canonical;
}
std::vector<std::optional<ValueId>> ReceiverSnapshots(
    const ValueProgram& graph, const EvaluationPlan& evaluation, const CellEvaluation* cells,
    const ValueIdentities& identities) {
  std::vector<std::optional<ValueId>> snapshots;
  if (!cells) return snapshots;
  // Native super references and field definitions need their original
  // receiver. The local initialization proof already distinguishes a store's
  // successful Commit from its exceptional edge in phased flow.
  for (const auto& consumer : graph.ops) {
    const auto* field = std::get_if<ValueOwnWrite>(&consumer.operation);
    const auto* computed = std::get_if<ValueComputedOwnWrite>(&consumer.operation);
    const bool field_receiver = (field && field->kind == OwnWriteKind::kDefineField && consumer.use_count == 2) ||
        (computed && computed->kind == OwnWriteKind::kDefineField && consumer.use_count == 3);
    if (consumer.life != ValueLife::kLive || (!field_receiver && !IsSuperMemberRead(consumer)) ||
        consumer.use_count == 0 || consumer.first_use.value >= graph.uses.size()) continue;
    const auto& receiver = graph.uses[consumer.first_use.value];
    if (receiver.role != OperandRole::kBase) continue;
    const auto* base = std::get_if<ValueId>(&receiver.operand);
    if (!base) continue;
    const auto value = identities.canonical[base->value];
    const auto* origin = std::get_if<OpResult>(&graph.values[value.value].origin);
    if (!origin || !std::holds_alternative<ValueLexicalLoad>(graph.ops[origin->op.value].operation)) continue;
    if (snapshots.empty()) snapshots.resize(graph.ops.size());
    snapshots[origin->op.value] = value;
  }
  if (snapshots.empty()) return snapshots;

  // An initialized, never-exposed slot with one store retains that value.
  // Mark every block reachable after an environment exposure, including
  // backedges. Within a block, process operations in execution order. This
  // conservative index does not yet distinguish exposures of older frames.
  std::vector<std::uint8_t> exposed;
  std::vector<WorkBlockId> pending;
  exposed.resize(graph.blocks.size());
  pending.resize(graph.blocks.size());
  std::size_t count = 0;
  const auto propagate = [&](const WorkBlock& block) {
    for (std::uint32_t i = 0; i < block.edge_count; ++i) {
      const auto target = graph.edges[block.first_edge.value + i].target;
      if (!exposed[target.value]) {
        exposed[target.value] = 1;
        pending[count++] = target;
      }
    }
  };
  const auto exposure = [](const ValueOp& op) {
    return op.life == ValueLife::kLive && (CapturesEnvironment(op.operation) ||
        std::holds_alternative<ValueDebugger>(op.operation));
  };
  for (const auto& block : graph.blocks) {
    for (std::uint32_t i = 0; i < block.op_count; ++i) {
      if (exposure(graph.ops[block.first_op.value + i])) {
        propagate(block);
        break;
      }
    }
  }
  for (std::size_t i = 0; i < count; ++i) {
    propagate(graph.blocks[pending[i].value]);
  }
  const auto& plan = cells->cells;
  std::vector<std::uint8_t> stores;
  stores.resize(plan.cells.size());
  for (const auto& access : plan.accesses) {
    if (access.kind == CellAccessKind::kStore) {
      auto& n = stores[plan.operations[access.operation.value]->value];
      if (n < 2) ++n;
    }
  }
  // A separate owner can retain accesses outside the residual body. Its
  // storage declaration does not enumerate those writes in this census.
  for (const auto& storage : plan.binding_demands) {
    if (const auto cell = FindCell(plan, storage)) stores[cell->value] = 2;
  }
  for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
    const auto& block = graph.blocks[b];
    bool escaped = exposed[b];
    for (std::uint32_t i = 0; i < block.op_count; ++i) {
      const auto id = block.first_op.value + i;
      const auto& op = graph.ops[id];
      escaped |= exposure(op);
      if (!snapshots[id]) continue;
      snapshots[id].reset();
      const auto cell = plan.operations[id];
      const auto* init = std::get_if<StoredInitialization>(&cells->initialization.reads[id]);
      if (escaped || !cell || !init || stores[cell->value] != 1 ||
          !std::holds_alternative<AllocatedCell>(plan.cells[cell->value].storage) ||
          GuardedPeer(evaluation, {id}) ||
          op.normal != (LanguageEffect::kEnvironmentRead | LanguageEffect::kLexicalRead) ||
          op.before_throw != LanguageEffect::kNone ||
          op.exceptional != ExceptionalCompletion::kImpossible || !op.result) continue;
      const auto& store = graph.ops[init->store.value];
      const auto* value = std::get_if<ValueId>(&graph.uses[store.first_use.value].operand);
      if (!value) continue;
      const auto root = identities.canonical[value->value];
      const auto& source = graph.values[root.value];
      const auto* entry = std::get_if<EntryDefinition>(&source.origin);
      if (entry && std::holds_alternative<ReceiverEntry>(*entry) &&
          SourceIdentityRoot(graph, root) &&
          source.domain.Join(graph.values[op.result->value].domain) == graph.values[op.result->value].domain)
        snapshots[id] = root;
    }
  }
  return snapshots;
}
bool ForwardedPhiBinding(const ValueProgram& graph, const PhiDefinition& source,
    const PhiDefinition& target, CatchPhiBindings mode) {
  // A handler join can carry an ordinary binding through its Before
  // inputs. IndexPhasedPhiAliases checks dominance and activation on the
  // exceptional edges too. Handler-local sources retain their own policy.
  return mode == CatchPhiBindings::kEquivalent && source.block != target.block &&
      graph.phases[source.block.value].phase != ExceptionPhase::kCatch;
}
bool ForwardedSnapshotUses(const ValueProgram& graph, const PhiCopies& phis,
    ValueId snapshot, ValueId root) {
  for (auto at = graph.values[snapshot.value].first_use; at; at = graph.uses[at->value].next) {
    const auto& use = graph.uses[at->value];
    if (use.life != ValueLife::kLive) continue;
    const auto* destination = std::get_if<ValueId>(&use.owner);
    const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
    if (!destination || !edge) return false;
    // Exception staging writes a separate catch slot. On a normal edge the
    // corresponding copy must already be removed from the parallel schedule.
    if (graph.edges[edge->value].kind != FlowEdgeKind::kException &&
        phis.IdentityRoot(*destination) != root) return false;
  }
  return true;
}
enum class SnapshotCopies { kException, kSelection, kBoth };
bool SelectionSnapshots(const EvaluationPlan& plan) {
  return plan.phase_prefix_domain == PhasePrefixDomain::kSelection &&
      plan.phase_selection_placement != PhaseSelectionPlacement::kStatements;
}
bool IsRetainedCatchPhi(const ValueProgram& graph, ValueId value, ValueId identity) {
  const auto& definition = graph.values[value.value];
  const auto* phi = std::get_if<PhiDefinition>(&definition.origin);
  return phi && definition.life == ValueLife::kLive && definition.domain.IsLanguage() &&
      graph.phases[phi->block.value].phase != ExceptionPhase::kCatch &&
      std::holds_alternative<CatchDefinition>(graph.values[identity.value].origin);
}

// Copies of the same source can share a snapshot when the earlier completed
// read dominates the later one. The source definition dominates both reads.
// Re-entering that definition and reaching the later read requires executing
// the dominating copy again, so the copies see the same activation.
std::vector<std::optional<ValueId>> DominatingSnapshots(const ValueProgram& graph,
    const EvaluationPlan& plan, std::span<const ValueId> identities, const DominatorTree* dominators, SnapshotCopies domain = SnapshotCopies::kException,
    bool* catch_phi_candidate = nullptr, bool* equivalent_phi_candidate = nullptr) {
  if (graph.phases.empty() || !plan.exceptions || !plan.phis) return {};
  Require(plan.exceptions->staging.size() == plan.phis->copies.size(), Error::kOwnership);
  const bool selection_copies = domain != SnapshotCopies::kException;
  const bool catch_copies = domain != SnapshotCopies::kSelection;
  std::vector<std::uint8_t> staged;
  std::vector<OpId> staged_ops;
  for (std::size_t i = 0; i < plan.phis->copies.size(); ++i) {
    const auto* value = std::get_if<ValueId>(&plan.phis->copies[i].source);
    if (catch_phi_candidate && !*catch_phi_candidate) {
      const auto destination = plan.phis->copies[i].destination;
      Require(destination.value < graph.values.size(), Error::kOwnership);
      const auto root = identities[destination.value];
      if (root != destination) {
        Require(root.value < graph.values.size(), Error::kOwnership);
        const auto& anchor = graph.values[root.value];
        const auto* source = std::get_if<PhiDefinition>(&anchor.origin);
        const auto* target = std::get_if<PhiDefinition>(&graph.values[destination.value].origin);
        *catch_phi_candidate = source && target && anchor.life == ValueLife::kLive && anchor.domain.IsLanguage() &&
            graph.phases[source->block.value].phase == ExceptionPhase::kCatch &&
            (!dominators || ValueAvailableAt(graph, *dominators, root, target->block, 0));
      }
      if (!*catch_phi_candidate && value && plan.exceptions->staging[i]) {
        Require(value->value < graph.values.size(), Error::kOwnership);
        *catch_phi_candidate = IsRetainedCatchPhi(graph, *value, identities[value->value]);
      }
    }
    if (!plan.exceptions->staging[i]) continue;
    if (!value) continue;
    Require(value->value < graph.values.size(), Error::kOwnership);
    if (equivalent_phi_candidate && !*equivalent_phi_candidate && !plan.phis->IdentityRoot(*value)) {
      // A Before input can read the forwarded phi itself. It does not need
      // a private register copy to give the equivalent-binding route a new
      // premise. That route still proves activation and every edge use.
      const auto root = identities[value->value];
      Require(root.value < graph.values.size(), Error::kOwnership);
      const auto* target = std::get_if<PhiDefinition>(&graph.values[value->value].origin);
      const auto* earlier = std::get_if<PhiDefinition>(&graph.values[root.value].origin);
      *equivalent_phi_candidate = target && earlier &&
          ForwardedPhiBinding(graph, *earlier, *target, CatchPhiBindings::kEquivalent) &&
          HasRetainedCatchSnapshotValue(graph, plan, root) &&
          (!dominators || ValueAvailableAt(graph, *dominators, root, target->block, 0));
    }
    // Only op results participate in storage copies. Keep the phi facts
    // above even for staged inputs that cannot be copies themselves.
    const auto* result = std::get_if<OpResult>(&graph.values[value->value].origin);
    if (!result) continue;
    Require(result->op.value < graph.ops.size() && graph.ops[result->op.value].result == *value,
            Error::kOwnership);
    if (staged.empty()) staged.resize(graph.values.size());
    if (!selection_copies && !staged[value->value]) staged_ops.push_back(result->op);
    staged[value->value] = 1;
  }
  if (staged.empty() && !selection_copies) return {};
  enum class SnapshotBinding : std::uint8_t { kNone, kForwarded, kSameJoin };
  std::vector<SnapshotBinding> phi_bindings;
  if (catch_copies && plan.phis->catch_bindings == CatchPhiBindings::kEquivalent) {
    // These roots already passed exact incoming-value and activation checks.
    // A staged private copy of such a root may use that current binding.
    const auto roots = plan.phis->IdentityRoots();
    for (std::uint32_t i = 0; i < roots.size(); ++i) {
      const auto root = roots[i];
      if (!root) continue;
      const auto* anchor = std::get_if<PhiDefinition>(&graph.values[root->value].origin);
      const auto* phi = std::get_if<PhiDefinition>(&graph.values[i].origin);
      if (!anchor || !phi) continue;
      const bool same_join = anchor->block == phi->block;
      if (!same_join && !ForwardedPhiBinding(graph, *anchor, *phi, plan.phis->catch_bindings)) continue;
      if (phi_bindings.empty()) phi_bindings.resize(graph.values.size());
      auto& binding = phi_bindings[root->value];
      if (binding != SnapshotBinding::kSameJoin)
        binding = same_join ? SnapshotBinding::kSameJoin : SnapshotBinding::kForwarded;
    }
  }
  std::vector<std::optional<ValueId>> retained;
  struct Copy {
    ValueId result, source;
    bool exceptional;
  };
  std::vector<Copy> copies;
  // Exception-only proofs need just the unique staged producers. The
  // canonical dominance sort below is independent of discovery order.
  const auto count = selection_copies ? graph.ops.size() : staged_ops.size();
  for (std::size_t i = 0; i < count; ++i) {
    const auto& op = graph.ops[selection_copies ? i : staged_ops[i].value];
    if (!op.result) continue;
    const bool exceptional = !staged.empty() && staged[op.result->value];
    if (exceptional ? !catch_copies : !selection_copies) continue;
    // The direct copy equation survives a loop's mixed phi/copy component.
    // Global canonicalization can retain the whole component while these two
    // reads still have the same input for this proved activation.
    const auto source = StorageCopyInput(graph, op);
    if (!source) continue;
    const auto& definition = graph.values[source->value];
    const bool phi = std::holds_alternative<PhiDefinition>(definition.origin);
    // Only already-proved private catch transport can retain a Hole token.
    // Ordinary selection reads still require a language value.
    if (!(exceptional ? AdmitsCatchSnapshotValue(plan, definition.domain) : definition.domain.IsLanguage())) continue;
    if (exceptional) {
      if (!phi && !std::holds_alternative<CatchDefinition>(definition.origin)) continue;
    } else if (!phi || !definition.first_use || !graph.uses[definition.first_use->value].next) {
      // Only a phi read by multiple copies can benefit from coalescing its
      // private transports. The checked list gives this cheap admission test.
      continue;
    }
    const auto id = std::get<OpResult>(graph.values[op.result->value].origin).op;
    if (plan.operations[id.value].kind == EvaluationKind::kElidedPure ||
        (ForOfOperation(plan, id) && !PayloadTransport(graph, plan, id))) continue;
    if (exceptional && equivalent_phi_candidate && phi)
      *equivalent_phi_candidate = true;
    if (exceptional && !phi_bindings.empty()) {
      const auto root = plan.phis->IdentityRoot(*source).value_or(*source);
      const auto binding = phi_bindings[root.value];
      if (binding != SnapshotBinding::kNone && dominators &&
          graph.values[root.value].domain.Join(graph.values[op.result->value].domain) ==
              graph.values[op.result->value].domain &&
          ValueAvailableAt(graph, *dominators, root, op.block, op.order) &&
          (binding == SnapshotBinding::kSameJoin ||
           ForwardedSnapshotUses(graph, *plan.phis, *op.result, root))) {
        // Checked SSA availability on the copy's inputs and all its users
        // keeps this read in the same Phi activation. A new activation
        // reaching any user must cross the dominating copy again. No
        // throwing occurrence or original Before input has moved.
        if (retained.empty()) retained.resize(graph.values.size());
        retained[op.result->value] = root;
        continue;
      }
    }
    if (copies.size() == copies.capacity()) {
      const auto capacity = copies.empty() ? 1 : copies.size() * 2;
      Require(capacity > copies.size(),
              Error::kResourceLimit);
      copies.reserve(capacity);
    }
    copies.push_back({*op.result, *source, exceptional});
  }
  if (copies.size() < 2) return retained;
  DominatorTree local;
  if (!dominators) dominators = PhasedAvailabilityScope::Dominators(graph);
  if (!dominators) {
    auto checked = VerifyPhasedValueFlow(graph);
    auto* flow = std::get_if<PhasedValueFlowProof>(&checked);
    if (!flow) {
      const auto error = std::get<ValueAvailabilityError>(checked);
      throw error == ValueAvailabilityError::kWorkLimit ? Error::kWorkLimit :
          error == ValueAvailabilityError::kResourceLimit ? Error::kResourceLimit : Error::kUnavailableValue;
    }
    local = std::move(flow->dominators);
    dominators = &local;
  }
  const auto& order = *dominators;
  const auto result = [&](const Copy& copy) -> const OpResult& {
    return std::get<OpResult>(graph.values[copy.result.value].origin);
  };
  const auto key = [&](const Copy& copy) {
    const auto& origin = result(copy);
    const auto& op = graph.ops[origin.op.value];
    return std::tuple{copy.source, copy.exceptional,
        order.nodes[origin.commit.value_or(op.block).value].begin, op.order, copy.result};
  };
  std::sort(copies.begin(), copies.end(), [&](const Copy& a, const Copy& b) {
    return key(a) < key(b);
  });
  auto first = copies.front();
  for (const auto& copy : std::span{copies}.subspan(1)) {
    const auto& op = graph.ops[result(copy).op.value];
    const auto& prior = graph.values[first.result.value];
    const auto& current = graph.values[copy.result.value];
    if (first.source != copy.source || first.exceptional != copy.exceptional ||
        !ValueAvailableAt(graph, order, first.result, op.block, op.order) ||
        prior.domain.IsEmpty() || prior.domain.Join(current.domain) != current.domain) {
      first = copy;
      continue;
    }
    if (retained.empty()) retained.resize(graph.values.size());
    retained[copy.result.value] = first.result;
  }
  return retained;
}
// Each crossed non-root link is compressed once. A later walk through
// the same suffix needs only its direct link to the fixed point. Detect
// cycles before changing a path, without graph-sized marks or a stack.
void CompressAliases(std::span<ValueId> aliases) {
  const auto next = [&](ValueId id) {
    Require(id.value < aliases.size(), Error::kOwnership);
    return aliases[id.value];
  };
  for (std::size_t i = 0; i < aliases.size(); ++i) {
    auto fast = aliases[i];
    if (fast.value == i) continue;
    auto slow = ValueId{static_cast<std::uint32_t>(i)};
    for (;;) {
      const auto step = next(fast);
      if (step == fast) break;
      fast = next(step);
      if (fast == step) break;
      slow = next(slow);
      Require(slow != fast, Error::kOwnership);
    }
    auto cursor = ValueId{static_cast<std::uint32_t>(i)};
    while (aliases[cursor.value] != fast) {
      const auto successor = aliases[cursor.value];
      aliases[cursor.value] = fast;
      cursor = successor;
    }
  }
}
}  // namespace

std::optional<analysis::ValueId> CatchSnapshotInputAt(const ValueProgram& graph,
    const EvaluationPlan& plan, ValueId snapshot, WorkBlockId block, std::uint32_t order,
    const DominatorTree& dominators, SnapshotRead read,
    std::span<const std::optional<ValueId>> save_phi_inputs) {
  const auto& origin = graph.values[snapshot.value].origin;
  if (const auto* phi = std::get_if<PhiDefinition>(&origin)) {
    if (read != SnapshotRead::kBeforeCopy || save_phi_inputs.empty()) return {};
    Require(save_phi_inputs.size() == graph.values.size(), Error::kOwnership);
    const auto earlier = save_phi_inputs[snapshot.value];
    // Each activation reaching the original phi must pass the save after
    // its anchor becomes available, including on a loop back edge.
    if (!earlier || !dominators.Dominates({block.value}, {phi->block.value})) return {};
    const auto input = ResolveEvaluationValue(plan, *earlier);
    if (HasRetainedCatchSnapshotValue(graph, plan, input) &&
        ValueAvailableAt(graph, dominators, input, block, order)) return input;
    return {};
  }
  const auto* definition = std::get_if<OpResult>(&origin);
  if (!definition) return {};
  const auto& copy = graph.ops[definition->op.value];
  const auto input = StorageCopyInput(graph, copy);
  if (!input || !HasRetainedCatchSnapshotValue(graph, plan, *input) ||
      !ValueAvailableAt(graph, dominators, *input, block, order)) return {};
  if (read == SnapshotRead::kCurrent) {
    // Every new input activation reaching this read still needs the
    // dominating copy. Both values represent the same activation here.
    return ValueAvailableAt(graph, dominators, snapshot, block, order) ? input : std::nullopt;
  }
  // The input definition precedes the proposed save. Dominance of the copy
  // by that save forces every new activation reaching the copy to pass it.
  // This use-specific proof leaves alias identities and raw snapshots intact.
  if (copy.block == block ? copy.order < order :
      !dominators.Dominates({block.value}, {copy.block.value})) return {};
  return input;
}

std::vector<std::optional<analysis::ValueId>> ArrayJoinCopies(const analysis::ValueProgram& graph) {
  std::vector<std::optional<analysis::ValueId>> result;
  for (const auto& op : graph.ops) {
    const auto input = JoinCopy(graph, op);
    if (!input) continue;
    // A sibling copy still reads the accumulator, not the first
    // register. Fold the join-local store only in this forked case.
    if (result.empty()) result.resize(graph.values.size());
    result[op.result->value] = input;
  }
  return result;
}

bool IsIdentityPhiInput(const EvaluationPlan& plan, const analysis::OperandUse& use) {
  const auto* phi = std::get_if<analysis::ValueId>(&use.owner);
  return phi && !plan.aliases.empty() && plan.aliases[phi->value] != *phi;
}
bool SourceIdentityRoot(const analysis::ValueProgram& graph, analysis::ValueId root) {
  using namespace analysis;
  const auto& value = graph.values[root.value];
  if (value.life != ValueLife::kLive || !value.domain.IsLanguage()) return false;
  if (const auto* entry = std::get_if<EntryDefinition>(&value.origin))
    return std::holds_alternative<ParameterEntry>(*entry) || std::holds_alternative<ReceiverEntry>(*entry) ||
        std::holds_alternative<CallableEntry>(*entry) || std::holds_alternative<UndefinedLocalEntry>(*entry);
  return std::holds_alternative<OpResult>(value.origin);
}
std::optional<analysis::ValueId> SourcePhiAlias(const analysis::ValueProgram& graph,
    std::span<const analysis::ValueId> identities, analysis::ValueId value) {
  using namespace analysis;
  if (identities.empty() || graph.values[value.value].life != ValueLife::kLive) return {};
  const auto* phi = std::get_if<PhiDefinition>(&graph.values[value.value].origin);
  if (!phi) return {};
  const auto root = identities[value.value];
  if (root != value && SourceIdentityRoot(graph, root)) return root;
  return {};
}

namespace {
enum class PhiActivation : std::uint8_t { kOther, kNeedsInput, kCurrent, kAnchor, kRejected };

std::vector<PhiActivation> IndexPhiActivations(const ValueProgram& graph,
    std::span<const ValueId> identities, const DominatorTree& dominators,
    const FlowCycles& cycles, std::span<const std::uint8_t> joined) {
  std::vector<PhiActivation> activation;
  std::vector<ValueId> rejected;
  activation.resize(graph.values.size());
  rejected.resize(graph.values.size());
  std::size_t count = 0;
  const auto reject = [&](ValueId value) {
    activation[value.value] = PhiActivation::kRejected;
    rejected[count++] = value;
  };
  const auto destination = [&](const OperandUse& use) -> std::optional<ValueId> {
    if (const auto* phi = std::get_if<ValueId>(&use.owner)) return *phi;
    return graph.ops[std::get<OpId>(use.owner).value].result;
  };
  // A new execution of the anchor cannot reach a use without reexecuting its
  // strictly dominated definition. Otherwise the entry-to-anchor path avoiding
  // that definition would also bypass it on the way to this use. Checked SSA
  // availability applies this argument to predecessor edges for phi inputs.
  // Definitions in the anchor block itself can observe the previous activation.
  for (std::uint32_t i = 0; i < graph.values.size(); ++i) {
    const auto root = identities[i];
    const auto* anchor = std::get_if<PhiDefinition>(&graph.values[root.value].origin);
    if (root.value == i || !anchor || !cycles.cyclic[anchor->block.value] ||
        graph.values[i].life != ValueLife::kLive) continue;
    const auto& origin = graph.values[i].origin;
    std::optional<WorkBlockId> block;
    if (const auto* phi = std::get_if<PhiDefinition>(&origin)) block = phi->block;
    else if (const auto* result = std::get_if<OpResult>(&origin)) {
      const auto& op = graph.ops[result->op.value];
      if (std::holds_alternative<ValueCopy>(op.operation) && CanErasePureOp(op)) block = result->commit;
    }
    if (!joined.empty() && joined[root.value] && block && *block == anchor->block &&
        std::holds_alternative<PhiDefinition>(origin))
      activation[i] = PhiActivation::kAnchor;
    else if (block && *block != anchor->block && ValueAvailableAt(graph, dominators, root, *block, 0))
      activation[i] = PhiActivation::kNeedsInput;
  }
  // Every equation must carry this activation. Propagate a failing input to
  // its users once, including cyclic equations, without a walk per candidate.
  for (const auto& use : graph.uses) {
    if (use.life != ValueLife::kLive) continue;
    const auto target = destination(use);
    if (!target) continue;
    auto& state = activation[target->value];
    if (state != PhiActivation::kNeedsInput && state != PhiActivation::kCurrent) continue;
    const auto root = identities[target->value];
    const auto* input = std::get_if<ValueId>(&use.operand);
    if ((std::holds_alternative<ValueId>(use.owner) && !use.incoming) ||
        !input || identities[input->value] != root || (*input != root &&
        activation[input->value] == PhiActivation::kOther)) reject(*target);
    else state = PhiActivation::kCurrent;
  }
  for (std::uint32_t i = 0; i < activation.size(); ++i) {
    if (activation[i] == PhiActivation::kNeedsInput) reject(ValueId{i});
  }
  for (std::size_t i = 0; i < count; ++i) {
    for (auto id = graph.values[rejected[i].value].first_use; id; id = graph.uses[id->value].next) {
      const auto& use = graph.uses[id->value];
      if (use.life != ValueLife::kLive) continue;
      const auto target = destination(use);
      if (target && activation[target->value] == PhiActivation::kCurrent) reject(*target);
    }
  }
  std::vector<ValueId>{}.swap(rejected);
  return activation;
}

// Preserve the first materialized read of the handler-local exception.
// Incoming copies may name it differently, but every edge must carry the
// same retained result. Replacing the join with the Catch parameter itself
// could extend the parameter's lexical lifetime.
std::vector<std::optional<ValueId>> RetainedCatchPhiRoots(const ValueProgram& graph,
    std::span<const ValueId> identities, const DominatorTree& dominators) {
  struct Incoming { std::optional<ValueId> root; bool disagree = false; };
  std::vector<Incoming> incoming;
  std::vector<std::optional<ValueId>> copy_roots;
  std::vector<ValueId> path;
  std::vector<std::optional<ValueId>> roots;
  for (const auto& use : graph.uses) {
    const auto* phi = std::get_if<ValueId>(&use.owner);
    if (use.life != ValueLife::kLive || use.role != OperandRole::kPhiInput || !phi ||
        !IsRetainedCatchPhi(graph, *phi, identities[phi->value])) continue;
    if (incoming.empty()) {
      incoming.resize(graph.values.size());
      copy_roots.resize(graph.values.size());
      path.reserve(graph.values.size());
    }
    auto& entry = incoming[phi->value];
    if (entry.disagree) continue;
    const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
    const auto* input = std::get_if<ValueId>(&use.operand);
    if (!edge || graph.edges[edge->value].kind == FlowEdgeKind::kException || !input) {
      entry.disagree = true;
      continue;
    }
    auto at = *input;
    path.clear();
    // Borrow the ordinary alias rule. It follows pure SSA copies and stops
    // at the first retained read of a Phi or Catch binding. Compress each
    // chain here so a shared input is resolved once across all joins.
    while (!copy_roots[at.value]) {
      const auto* result = std::get_if<OpResult>(&graph.values[at.value].origin);
      const auto next = result ? AliasInput(graph, graph.ops[result->op.value]) : std::nullopt;
      if (!next) { copy_roots[at.value] = at; break; }
      RequireTree(path.size() < graph.values.size(), TreeStructureError::kOwnership);
      path.push_back(at);
      at = *next;
    }
    const auto root = *copy_roots[at.value];
    for (const auto value : path) copy_roots[value.value] = root;
    entry.disagree = entry.root && entry.root != root;
    entry.root = root;
  }
  for (std::uint32_t i = 0; i < incoming.size(); ++i) {
    const auto& entry = incoming[i];
    if (entry.disagree || !entry.root) continue;
    const auto root = *entry.root;
    const auto* result = std::get_if<OpResult>(&graph.values[root.value].origin);
    if (!result || StorageCopyInput(graph, graph.ops[result->op.value]) != identities[i] ||
        !graph.values[root.value].domain.IsLanguage() ||
        graph.values[root.value].domain.Join(graph.values[i].domain) != graph.values[i].domain ||
        !ValueAvailableAt(graph, dominators, root, std::get<PhiDefinition>(graph.values[i].origin).block, 0)) continue;
    if (roots.empty()) roots.resize(graph.values.size());
    roots[i] = root;
  }
  return roots;
}
}  // namespace

std::vector<std::optional<analysis::ValueId>> IndexPhasedPhiAliases(const analysis::ValueProgram& graph,
    std::span<const analysis::ValueId> identities, const analysis::DominatorTree& dominators,
    bool& has_phi_binding_roots, std::span<const ForOfUseDisposition> for_of,
    CatchPhiBindings catch_bindings, std::span<const std::uint8_t> joined) {
  std::vector<std::optional<ValueId>> aliases;
  has_phi_binding_roots = false;
  struct PhiPlacement {
    bool close = false;
    bool protocol = false;
    bool close_exit = false;
    bool transported = false;
  };
  std::vector<PhiPlacement> native;
  RequireTree(for_of.empty() || for_of.size() == graph.uses.size(), TreeStructureError::kOwnership);
  RequireTree(joined.empty() || joined.size() == graph.values.size(), TreeStructureError::kOwnership);
  for (std::size_t i = 0; i < for_of.size(); ++i) {
    const auto& placement = for_of[i];
    // An erased iterator move can feed a retained parallel copy from a
    // private phi. Retain the exact source demand before scheduling writes.
    if (placement.transport_source && !placement.protocol && graph.uses[i].life == ValueLife::kLive &&
        graph.uses[i].role == OperandRole::kPhiInput) {
      const auto source = placement.transport_source->value;
      RequireTree(source < graph.uses.size(), TreeStructureError::kOwnership);
      if (const auto* value = std::get_if<ValueId>(&graph.uses[source].operand)) {
        RequireTree(value->value < graph.values.size(), TreeStructureError::kOwnership);
        if (native.empty()) native.resize(graph.values.size());
        native[value->value].transported = true;
      }
    }
    if (!placement.implicit_close && !placement.protocol && !placement.close_exit) continue;
    const auto* phi = std::get_if<ValueId>(&graph.uses[i].owner);
    if (!phi || graph.uses[i].life != ValueLife::kLive) continue;
    if (native.empty()) native.resize(graph.values.size());
    native[phi->value].close |= placement.implicit_close;
    native[phi->value].protocol |= placement.protocol.has_value();
    native[phi->value].close_exit |= placement.close_exit;
  }
  std::optional<FlowCycles> cycles;
  std::vector<PhiActivation> activation;
  const auto retained = catch_bindings != CatchPhiBindings::kPreserve
      ? RetainedCatchPhiRoots(graph, identities, dominators) : std::vector<std::optional<ValueId>>{};
  for (std::uint32_t i = 0; i < graph.values.size(); ++i) {
    const auto& definition = graph.values[i];
    const auto* phi = std::get_if<PhiDefinition>(&definition.origin);
    if (!phi || definition.life != ValueLife::kLive) continue;
    const auto root = identities[i];
    if (root.value == i) continue;
    // A definite Hole is one immutable token within the invocation. A
    // native close may copy it through storage with no emitted binding.
    // AnalyzeHoleProtocol still checks every observation and CheckPhiDomain
    // still gates transport. Never admit a mixed pending exception here.
    const auto& anchor = graph.values[root.value];
    const auto* producer = std::get_if<OpResult>(&anchor.origin);
    const bool hole = definition.domain == ValueKinds::Hole() &&
        anchor.life == ValueLife::kLive && anchor.domain == ValueKinds::Hole() &&
        producer && producer->op.value < graph.ops.size() &&
        graph.ops[producer->op.value].life == ValueLife::kLive &&
        graph.ops[producer->op.value].result == root &&
        std::holds_alternative<ValueHole>(graph.ops[producer->op.value].operation) &&
        (native.empty() || !native[i].protocol) &&
        ValueAvailableAt(graph, dominators, root, phi->block, 0);
    if (hole || SourceIdentityRoot(graph, root)) {
      has_phi_binding_roots |= hole;
      if (aliases.empty()) aliases.resize(graph.values.size());
      aliases[i] = root;
      continue;
    }
    if (!retained.empty() && retained[i] &&
        (native.empty() || (!native[i].close && !native[i].protocol))) {
      if (aliases.empty()) aliases.resize(graph.values.size());
      aliases[i] = retained[i];
      has_phi_binding_roots = true;
      continue;
    }
    const auto* source = std::get_if<PhiDefinition>(&anchor.origin);
    if (!source || anchor.life != ValueLife::kLive) continue;
    // A pending exception may itself be a retained phi. Reuse that exact
    // binding only under the same activation and lifetime checks below.
    if (!anchor.domain.IsLanguage() &&
        (!IsHoleTransportDomain(anchor.domain) || !IsHoleTransportDomain(definition.domain) ||
         anchor.domain.Join(definition.domain) != definition.domain)) continue;
    const bool source_catch = graph.phases[source->block.value].phase == ExceptionPhase::kCatch;
    const bool target_catch = graph.phases[phi->block.value].phase == ExceptionPhase::kCatch;
    const bool in_close = !native.empty() && native[i].close;
    // Native close owns its input copies and has no source slot. Its phi may
    // read an existing ordinary phi, including one in a Catch, when the
    // original value is available in the same activation. Ordinary joins
    // keep their separate saved-Catch binding policy.
    const bool equivalent = !joined.empty() && joined[root.value];
    const bool reused_binding = !in_close &&
        ((catch_bindings != CatchPhiBindings::kPreserve && source_catch) || equivalent ||
         ForwardedPhiBinding(graph, *source, *phi, catch_bindings));
    // A retained join after closing can also read the same existing binding.
    // Prove the full phi and its activation, including inputs that never close.
    const bool exits_close = !native.empty() && native[i].close_exit;
    const bool retained_transport = !native.empty() && native[i].protocol && native[i].transported;
    const bool native_binding = !for_of.empty() &&
        (in_close || retained_transport || (!source_catch && (exits_close || target_catch)));
    const bool private_anchor = !native.empty() && (native[root.value].close || native[root.value].protocol);
    if ((!reused_binding && !native_binding) || private_anchor ||
        (!native.empty() && native[i].protocol && !retained_transport) ||
        !ValueAvailableAt(graph, dominators, root, phi->block, 0)) continue;
    if (dominators.entry_reaches_cycle && !cycles) {
      auto checked = AnalyzeFlowCycles(graph);
      if (const auto* error = std::get_if<TreeStructureError>(&checked)) throw *error;
      cycles = std::get<FlowCycles>(std::move(checked));
    }
    if (cycles && cycles->cyclic[source->block.value]) {
      if (activation.empty())
        activation = IndexPhiActivations(graph, identities, dominators, *cycles, joined);
      if (activation[i] != PhiActivation::kCurrent && activation[i] != PhiActivation::kAnchor) continue;
    }
    if (aliases.empty()) aliases.resize(graph.values.size());
    aliases[i] = root;
    has_phi_binding_roots = true;
  }
  return aliases;
}

std::variant<EvaluationAliasesBuilt, EvaluationFailure> BuildEvaluationAliases(
    const analysis::ValueProgram& graph, EvaluationPlan& plan,
    const CellEvaluation* literal_cells, std::span<const std::optional<ValueId>> snapshot_aliases,
    const DominatorTree* dominators) {
  try {
    Require(plan.operations.size() == graph.ops.size() &&
        plan.aliases.empty(), Error::kOwnership);
    const auto iterator_transports = IteratorStepTransports(graph, plan, dominators);
    const auto rest_copies = RestBaseCopies(graph);
    plan.aliases.reserve(graph.values.size());
    for (std::size_t i = 0; i < graph.values.size(); ++i)
      plan.aliases.push_back(ValueId{static_cast<std::uint32_t>(i)});
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      if (plan.operations[i].kind == EvaluationKind::kElidedPure || (ForOfOperation(plan,{static_cast<std::uint32_t>(i)}) && !PayloadTransport(graph,plan,{static_cast<std::uint32_t>(i)}))) continue;
      const auto& op = graph.ops[i];
      auto source = EnumerationStepTransport(plan, OpId{static_cast<std::uint32_t>(i)});
      if (!source && !iterator_transports.empty()) source = iterator_transports[i];
      if (!source && !rest_copies.empty()) source = rest_copies[i];
      if (!source) source = AliasInput(graph, op);
      if (source) {
        Require(*source != *op.result, Error::kOwnership);
        plan.aliases[op.result->value] = *source;
        plan.operations[i].kind = EvaluationKind::kAlias;
      }
    }
    ValueIdentities computed;
    const auto* cells = plan.cells ? &*plan.cells : literal_cells;
    const auto& identities = cells ? cells->identities : IdentityFacts(graph, computed);
    Require(identities.canonical.size()==graph.values.size(),Error::kOwnership);
    const auto snapshots = ReceiverSnapshots(graph, plan, cells, identities);
    for (std::size_t i=0;i<graph.values.size();++i) {
      const ValueId value{static_cast<std::uint32_t>(i)};
      if ((plan.for_in && plan.for_in->values[i]) || ForOfValue(plan,{static_cast<std::uint32_t>(i)})) {
        plan.aliases[i] = ProtocolAnchor(plan, value, identities.canonical[i]);
        continue;
      }
      if (const auto root = plan.phis ? plan.phis->IdentityRoot(value) : SourcePhiAlias(graph, identities.canonical, value)) {
        plan.aliases[i] = *root; continue;
      }
      const auto* result = std::get_if<OpResult>(&graph.values[i].origin);
      if (result && !snapshots.empty() && snapshots[result->op.value]) {
        plan.aliases[i] = *snapshots[result->op.value];
        plan.operations[result->op.value].kind = EvaluationKind::kAlias;
        continue;
      }
      const auto root = identities.canonical[i];
      if (!result || root == value || !SourceIdentityRoot(graph, root) ||
          (plan.operations[result->op.value].kind == EvaluationKind::kElidedPure || (ForOfOperation(plan,result->op) && !PayloadTransport(graph,plan,result->op)))) continue;
      // The equation index certifies actual pure copies, including first
      // materializations of a collapsed phi. Real mutable phi/catch roots keep
      // their original first snapshot; later ordinary aliases still compress.
      plan.aliases[i] = root;
      if(!std::holds_alternative<ValueCopyProperties>(graph.ops[result->op.value].operation))plan.operations[result->op.value].kind = EvaluationKind::kAlias;
    }
    std::vector<std::optional<ValueId>> same_activation;
    if (plan.phis && plan.exceptions && !plan.exceptions->slots.empty() &&
        (snapshot_aliases.empty() || plan.phis->catch_bindings == CatchPhiBindings::kEquivalent)) {
      // The original exceptional schedule can contain multiple reads of the
      // same private snapshot. Collapse dominated reads before expression
      // ownership is assigned, so a transport between guard tests cannot
      // split a native optional call. Each edge still owns its catch write.
      if (!dominators) dominators = PhasedAvailabilityScope::Dominators(graph);
      same_activation = DominatingSnapshots(graph, plan, identities.canonical, dominators);
      snapshot_aliases = same_activation;
    }
    Require(snapshot_aliases.empty() || snapshot_aliases.size() == graph.values.size(), Error::kOwnership);
    for (std::size_t i = 0; i < snapshot_aliases.size(); ++i) {
      if (!snapshot_aliases[i] || plan.aliases[i] != ValueId{static_cast<std::uint32_t>(i)}) continue;
      const auto& origin = std::get<OpResult>(graph.values[i].origin);
      if (plan.operations[origin.op.value].kind == EvaluationKind::kElidedPure) continue;
      Require(snapshot_aliases[i]->value < graph.values.size(), Error::kOwnership);
      plan.aliases[i] = *snapshot_aliases[i];
      plan.operations[origin.op.value].kind = EvaluationKind::kAlias;
    }
    CompressAliases(plan.aliases);
    return EvaluationAliasesBuilt{};
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<CatchSnapshotAliases, EvaluationFailure> BuildCatchSnapshotAliases(
    const ValueProgram& graph, const EvaluationPlan& plan,
    const DominatorTree* dominators) {
  try {
    ValueIdentities computed;
    const auto identities = CatchIdentityFacts(graph, plan, computed);
    Require(identities.size() == graph.values.size(), Error::kOwnership);
    if (!dominators) dominators = PhasedAvailabilityScope::Dominators(graph);
    bool candidate = false, parallel = false;
    auto values = DominatingSnapshots(graph, plan, identities, dominators,
        SnapshotCopies::kException, &candidate, &parallel);
    return CatchSnapshotAliases{std::move(values), candidate, parallel};
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<std::vector<std::optional<analysis::ValueId>>, EvaluationFailure> IndexCatchPhiBindings(
    const ValueProgram& graph, const EvaluationPlan& plan, const DominatorTree& dominators,
    CatchPhiBindings bindings) {
  try {
    ValueIdentities computed;
    const auto identities = CatchIdentityFacts(graph, plan, computed);
    Require(identities.size() == graph.values.size(), Error::kOwnership);
    const auto iteration = plan.for_of ? std::span<const ForOfUseDisposition>{plan.for_of->uses}
                                       : std::span<const ForOfUseDisposition>{};
    bool has_phi_bindings = false;
    return IndexPhasedPhiAliases(graph, identities, dominators, has_phi_bindings, iteration, bindings);
  } catch (Error error) { return error; }
    catch (TreeStructureError error) {
      return error == TreeStructureError::kResourceLimit ? Error::kResourceLimit
          : error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<SelectionSnapshotAliases, EvaluationFailure> ProposeSelectionSnapshotAliases(
    const ValueProgram& graph, const EvaluationPlan& plan, const DominatorTree& dominators) {
  try {
    if (!SelectionSnapshots(plan)) return SelectionSnapshotAliases{};
    auto aliases = DominatingSnapshots(graph, plan, {}, &dominators, SnapshotCopies::kSelection);
    return SelectionSnapshotAliases{std::move(aliases)};
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<std::uint64_t, EvaluationFailure> VerifyEvaluationAliases(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan,
    const analysis::DominatorTree* dominators, const VerifiedPhiCopies* verified,
    const VerifiedCellEvaluation* verified_cells, std::vector<ValueId>* retained_identities) {
  try {
    Require(plan.aliases.size() == graph.values.size(), Error::kOwnership);
    const auto* borrowed = verified_cells && plan.cells ? verified_cells->Identities(graph, *plan.cells) : nullptr;
    Require(!verified_cells || borrowed, Error::kOwnership);
    ValueIdentities standalone;
    const auto& identities = borrowed ? *borrowed : IdentityFacts(graph, standalone);
    const auto snapshots = ReceiverSnapshots(graph, plan, plan.cells ? &*plan.cells : nullptr, identities);
    const auto uses = plan.for_of ? std::span<const ForOfUseDisposition>(plan.for_of->uses) :
        std::span<const ForOfUseDisposition>{};
    const auto flow = graph.phases.empty() ? PhiFlow::kNormal : PhiFlow::kPhased;
    EvaluationFlowOrder standalone_order;
    if (verified) {
      Require(plan.phis && verified->Matches(graph, *plan.phis, flow, uses), Error::kOwnership);
    } else if (plan.phis && (plan.for_of || plan.phis->has_phi_binding_roots)) {
      // A standalone alias consumer can recheck only the phi roots. The
      // enclosing evaluation verifier already owns the full copy check.
      if (!dominators) {
        standalone_order = CheckPhiFlow(graph, flow, true);
        dominators = standalone_order.Get();
      }
      // The non-iterator proof uses the same complete identity equations.
      CheckPhiAliasRoots(graph, *plan.phis, dominators, uses,
          uses.empty() ? std::span(identities.canonical) : std::span<const ValueId>{});
    }
    Require(!plan.phis || plan.phis->IdentityRoots().empty() ||
        plan.phis->IdentityRoots().size() == graph.values.size(), Error::kOwnership);
    const bool checked_roots = plan.phis && (verified || plan.for_of || plan.phis->has_phi_binding_roots);
    const auto iterator_transports = IteratorStepTransports(graph, plan, dominators);
    const auto rest_copies = RestBaseCopies(graph);
    std::optional<std::vector<std::optional<ValueId>>> retained;
    for (std::size_t i = 0; i < graph.values.size(); ++i) {
      const auto root = plan.aliases[i];
      if ((plan.for_in && plan.for_in->values[i]) || ForOfValue(plan,{static_cast<std::uint32_t>(i)})) {
        // Iterator ownership supplies the raw equality; a different source root
        // can only come from independently checked storage for that anchor. A
        // raw fixed point must name itself, so it cannot validate its own alias.
        const ValueId value{static_cast<std::uint32_t>(i)};
        const auto anchor = checked_roots ? ProtocolAnchor(plan, value, identities.canonical[i]) : identities.canonical[i];
        Require(root == (anchor.value == i ? anchor : plan.aliases[anchor.value]), Error::kOwnership);
        continue;
      }
      Require(root.value < graph.values.size() && plan.aliases[root.value] == root, Error::kOwnership);
      const auto* result = std::get_if<OpResult>(&graph.values[i].origin);
      if (result && !iterator_transports.empty()) {
        const auto transport = iterator_transports[result->op.value];
        const auto kind = plan.operations[result->op.value].kind;
        if (transport && kind != EvaluationKind::kElidedPure && !ForOfOperation(plan, result->op)) {
          // An implicit step has no source slot for a second materialization.
          Require(kind == EvaluationKind::kAlias && plan.aliases[transport->value] == root,
              Error::kOwnership);
          continue;
        }
      }
      if (std::holds_alternative<PhiDefinition>(graph.values[i].origin)) {
        const ValueId value{static_cast<std::uint32_t>(i)};
        const auto source = checked_roots ?
            plan.phis->IdentityRoot(value) : SourcePhiAlias(graph, identities.canonical, value);
        Require(!plan.phis || checked_roots || source == plan.phis->IdentityRoot(value), Error::kOwnership);
        Require(root == (source ? plan.aliases[source->value] : value), Error::kOwnership);
        continue;
      }
      // Template construction takes over private array transports after
      // alias compression. Check the copy equation independently of the
      // template proof, which verifies privacy and event ownership later.
      if (result && plan.operations[result->op.value].kind == EvaluationKind::kTemplateConstruction &&
          std::holds_alternative<ValueCopy>(graph.ops[result->op.value].operation)) {
        const auto& copy = graph.ops[result->op.value];
        const auto source = AliasInput(graph, copy);
        Require(copy.result == ValueId{static_cast<std::uint32_t>(i)} && source &&
                root.value != i && plan.aliases[source->value] == root, Error::kOwnership);
        continue;
      }
      if (root.value == i) {
        Require(!result || plan.operations[result->op.value].kind != EvaluationKind::kAlias, Error::kOwnership);
        continue;
      }
      Require(result && (plan.operations[result->op.value].kind == EvaluationKind::kAlias || PayloadTransport(graph,plan,result->op) || std::holds_alternative<ValueCopyProperties>(graph.ops[result->op.value].operation)), Error::kOwnership);
      const auto& op = graph.ops[result->op.value];
      const auto source = AliasInput(graph, op);
      const auto transport = EnumerationStepTransport(plan, result->op);
      Require(op.result == ValueId{static_cast<std::uint32_t>(i)}, Error::kOwnership);
      if ((source && plan.aliases[source->value] == root) ||
          (!rest_copies.empty() && rest_copies[result->op.value] &&
           plan.aliases[rest_copies[result->op.value]->value] == root) ||
          (transport && plan.aliases[transport->value] == root) ||
          (identities.canonical[i] != ValueId{static_cast<std::uint32_t>(i)} &&
           plan.aliases[identities.canonical[i].value] == root && SourceIdentityRoot(graph, root)) ||
          (!snapshots.empty() && snapshots[result->op.value] == root)) continue;
      // Literal discovery validates aliases before publishing its array
      // index. The proof depends on the phi and its users alone.
      if (!ForOfOperation(plan, result->op)) {
        if (const auto input = JoinCopy(graph, op); input && plan.aliases[input->value] == root) continue;
      }
      if (!retained && plan.exceptions) {
        const auto domain = SelectionSnapshots(plan) ? SnapshotCopies::kBoth : SnapshotCopies::kException;
        retained.emplace(DominatingSnapshots(graph, plan, identities.canonical,
            dominators ? dominators : PhasedAvailabilityScope::Dominators(graph), domain));
      }
      Require(retained && !retained->empty() && (*retained)[i] && plan.aliases[(*retained)[i]->value] == root,
              Error::kOwnership);
    }
    if (retained_identities && !borrowed) {
      if (&identities == &standalone) *retained_identities = std::move(standalone.canonical);
      else *retained_identities = identities.canonical;
    }
    return std::uint64_t{};
  } catch (Error error) { return error; }
    catch (PhiCopyError error) {
      return error == PhiCopyError::kResourceLimit ? Error::kResourceLimit :
          error == PhiCopyError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    }
    catch (TreeStructureError error) {
      return error == TreeStructureError::kResourceLimit ? Error::kResourceLimit :
          error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kOwnership;
    }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
