// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "evaluation_aliases.h"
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
void Require(bool condition, Error error) { if (!condition) throw error; }
class AliasQuota {
 public:
  explicit AliasQuota(SemanticBudget limit) : initial_(limit), left_(limit) {}
  void Step(std::uint64_t count = 1) {
    Require(count <= left_.work, Error::kWorkLimit); left_.work -= count;
  }
  void Admit(std::size_t bytes) { Require(bytes <= left_.bytes, Error::kResourceLimit); left_.bytes -= bytes; }
  SemanticBudget Remaining() const { return left_; }
  template<class T> void Array(std::vector<T>& values, std::size_t count) {
    Require(count <= left_.bytes / sizeof(T), Error::kResourceLimit);
    left_.bytes -= count * sizeof(T); Step(count); values.resize(count);
    const auto extra = values.capacity() - count;
    Require(extra <= left_.bytes / sizeof(T), Error::kResourceLimit); left_.bytes -= extra * sizeof(T);
  }
  EvaluationAliasCost Cost() const { return {initial_.bytes - left_.bytes, initial_.work - left_.work}; }
 private:
  SemanticBudget initial_, left_;
};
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
    const EvaluationPlan& plan, AliasQuota& quota, const DominatorTree* dominators = nullptr) {
  std::vector<std::optional<ValueId>> transports;
  if (!plan.for_of || plan.for_of->identity.loops.empty()) return transports;
  std::vector<std::pair<ExceptionNodeId, WorkBlockId>> headers;
  quota.Array(headers, plan.for_of->identity.loops.size());
  std::size_t count = 0;
  for (const auto& loop : plan.for_of->identity.loops) {
    quota.Step(); if (!loop.header) continue;
    headers[count++] = {*loop.header, graph.ops[loop.advance.value].block};
  }
  if (!count) return transports;
  const auto by_header = [](const auto& item) { return item.first; };
  auto index = std::span{headers}.first(count);
  std::ranges::sort(index, [&](const auto& a, const auto& b) { quota.Step(); return a.first < b.first; });
  DominatorTree local;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    quota.Step(); const auto& op = graph.ops[i];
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
        [&](auto a, auto b) { quota.Step(); return a < b; }, by_header);
    if (at == index.end() || at->first != header ||
        (at + 1 != index.end() && (at + 1)->first == header)) continue;
    const auto& result = std::get<OpResult>(graph.values[op.result->value].origin);
    if (!result.commit || *result.commit == phi->block) continue;
    if (!dominators) dominators = PhasedAvailabilityScope::Dominators(graph);
    if (!dominators) {
      auto checked = VerifyPhasedValueFlow(graph, quota.Remaining());
      const auto* proof = std::get_if<PhasedValueFlowProof>(&checked);
      if (!proof) {
        const auto error = std::get<ValueAvailabilityError>(checked);
        throw error == ValueAvailabilityError::kWorkLimit ? Error::kWorkLimit :
            error == ValueAvailabilityError::kResourceLimit ? Error::kResourceLimit : Error::kUnavailableValue;
      }
      quota.Admit(proof->allocated_bytes); quota.Step(proof->work);
      local = std::move(std::get<PhasedValueFlowProof>(checked).dominators);
      dominators = &local;
    }
    if (!ValueAvailableAt(graph, *dominators, *input, *result.commit, 0) ||
        !ValueAvailableAt(graph, *dominators, *op.result, at->second, 0)) continue;
    // The raw copy executes before every advance, including the exhaustion
    // step. Source has no statement there. Read the current header phi: its
    // entry path bypasses this strictly dominated definition and original
    // uses require the copy again after any re-entry, as in for-in.
    if (transports.empty()) quota.Array(transports, graph.ops.size());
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
ValueIdentities IdentityFacts(const ValueProgram& graph, AliasQuota& quota) {
  auto indexed = AnalyzeValueIdentities(graph, quota.Remaining());
  if (const auto* error = std::get_if<ValueSimplifyError>(&indexed))
    throw *error == ValueSimplifyError::kWorkLimit ? Error::kWorkLimit :
        *error == ValueSimplifyError::kResourceLimit ? Error::kResourceLimit : Error::kOwnership;
  auto result = std::get<ValueIdentities>(std::move(indexed));
  quota.Admit(result.allocated_bytes); quota.Step(result.work); return result;
}
std::vector<std::optional<ValueId>> ReceiverSnapshots(
    const ValueProgram& graph, const EvaluationPlan& evaluation, const CellEvaluation* cells,
    const ValueIdentities& identities, AliasQuota& quota) {
  std::vector<std::optional<ValueId>> snapshots;
  if (!cells) return snapshots;
  // Native super references and field definitions need their original
  // receiver. The local initialization proof already distinguishes a store's
  // successful Commit from its exceptional edge in phased flow.
  for (const auto& consumer : graph.ops) {
    quota.Step();
    const auto* field = std::get_if<ValueOwnWrite>(&consumer.operation);
    const bool field_receiver = field && field->kind == OwnWriteKind::kDefineField &&
        consumer.use_count == 2;
    if (consumer.life != ValueLife::kLive || (!field_receiver && !IsSuperMemberRead(consumer)) ||
        consumer.use_count == 0 || consumer.first_use.value >= graph.uses.size()) continue;
    const auto& receiver = graph.uses[consumer.first_use.value];
    if (receiver.role != OperandRole::kBase) continue;
    const auto* base = std::get_if<ValueId>(&receiver.operand);
    if (!base) continue;
    const auto value = identities.canonical[base->value];
    const auto* origin = std::get_if<OpResult>(&graph.values[value.value].origin);
    if (!origin || !std::holds_alternative<ValueLexicalLoad>(graph.ops[origin->op.value].operation)) continue;
    if (snapshots.empty()) quota.Array(snapshots, graph.ops.size());
    snapshots[origin->op.value] = value;
  }
  if (snapshots.empty()) return snapshots;

  // An initialized, never-exposed slot with one store retains that value.
  // Mark every block reachable after an environment exposure, including
  // backedges. Within a block, process operations in execution order. This
  // conservative index does not yet distinguish exposures of older frames.
  std::vector<std::uint8_t> exposed;
  std::vector<WorkBlockId> pending;
  quota.Array(exposed, graph.blocks.size());
  quota.Array(pending, graph.blocks.size());
  std::size_t count = 0;
  const auto propagate = [&](const WorkBlock& block) {
    for (std::uint32_t i = 0; i < block.edge_count; ++i) {
      quota.Step();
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
    quota.Step();
    for (std::uint32_t i = 0; i < block.op_count; ++i) {
      quota.Step();
      if (exposure(graph.ops[block.first_op.value + i])) {
        propagate(block);
        break;
      }
    }
  }
  for (std::size_t i = 0; i < count; ++i) {
    quota.Step();
    propagate(graph.blocks[pending[i].value]);
  }
  const auto& plan = cells->cells;
  std::vector<std::uint8_t> stores;
  quota.Array(stores, plan.cells.size());
  for (const auto& access : plan.accesses) {
    quota.Step();
    if (access.kind == CellAccessKind::kStore) {
      auto& n = stores[plan.operations[access.operation.value]->value];
      if (n < 2) ++n;
    }
  }
  // A separate owner can retain accesses outside the residual body. Its
  // storage declaration does not enumerate those writes in this census.
  for (const auto& storage : plan.binding_demands) {
    quota.Step(1 + std::bit_width(plan.cells.size()));
    if (const auto cell = FindCell(plan, storage)) stores[cell->value] = 2;
  }
  for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
    quota.Step();
    const auto& block = graph.blocks[b];
    bool escaped = exposed[b];
    for (std::uint32_t i = 0; i < block.op_count; ++i) {
      quota.Step();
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
    ValueId snapshot, ValueId root, AliasQuota& quota) {
  for (auto at = graph.values[snapshot.value].first_use; at; at = graph.uses[at->value].next) {
    quota.Step();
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
    const EvaluationPlan& plan, std::span<const ValueId> identities, const DominatorTree* dominators,
    AliasQuota& quota, SnapshotCopies domain = SnapshotCopies::kException,
    bool* catch_phi_candidate = nullptr, bool* equivalent_phi_candidate = nullptr) {
  if (graph.phases.empty() || !plan.exceptions || !plan.phis) return {};
  Require(plan.exceptions->staging.size() == plan.phis->copies.size(), Error::kOwnership);
  std::vector<std::uint8_t> staged;
  for (std::size_t i = 0; i < plan.phis->copies.size(); ++i) {
    quota.Step();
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
    if (staged.empty()) quota.Array(staged, graph.values.size());
    staged[value->value] = 1;
  }
  const bool selection_copies = domain != SnapshotCopies::kException;
  const bool catch_copies = domain != SnapshotCopies::kSelection;
  if (staged.empty() && !selection_copies) return {};
  enum class SnapshotBinding : std::uint8_t { kNone, kForwarded, kSameJoin };
  std::vector<SnapshotBinding> phi_bindings;
  if (catch_copies && plan.phis->catch_bindings == CatchPhiBindings::kEquivalent) {
    // These roots already passed exact incoming-value and activation checks.
    // A staged private copy of such a root may use that current binding.
    const auto roots = plan.phis->IdentityRoots();
    for (std::uint32_t i = 0; i < roots.size(); ++i) {
      quota.Step();
      const auto root = roots[i];
      if (!root) continue;
      const auto* anchor = std::get_if<PhiDefinition>(&graph.values[root->value].origin);
      const auto* phi = std::get_if<PhiDefinition>(&graph.values[i].origin);
      if (!anchor || !phi) continue;
      const bool same_join = anchor->block == phi->block;
      if (!same_join && !ForwardedPhiBinding(graph, *anchor, *phi, plan.phis->catch_bindings)) continue;
      if (phi_bindings.empty()) quota.Array(phi_bindings, graph.values.size());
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
  for (const auto& op : graph.ops) {
    quota.Step();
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
           ForwardedSnapshotUses(graph, *plan.phis, *op.result, root, quota))) {
        // Checked SSA availability on the copy's inputs and all its users
        // keeps this read in the same Phi activation. A new activation
        // reaching any user must cross the dominating copy again. No
        // throwing occurrence or original Before input has moved.
        if (retained.empty()) quota.Array(retained, graph.values.size());
        retained[op.result->value] = root;
        continue;
      }
    }
    if (copies.size() == copies.capacity()) {
      const auto capacity = copies.empty() ? 1 : copies.size() * 2;
      Require(capacity > copies.size() && capacity <= quota.Remaining().bytes / sizeof(Copy),
              Error::kResourceLimit);
      copies.reserve(capacity);
      Require(copies.capacity() <= quota.Remaining().bytes / sizeof(Copy), Error::kResourceLimit);
      quota.Admit(copies.capacity() * sizeof(Copy));
    }
    copies.push_back({*op.result, *source, exceptional});
  }
  if (copies.size() < 2) return retained;
  DominatorTree local;
  if (!dominators) dominators = PhasedAvailabilityScope::Dominators(graph);
  if (!dominators) {
    auto checked = VerifyPhasedValueFlow(graph, quota.Remaining());
    auto* flow = std::get_if<PhasedValueFlowProof>(&checked);
    if (!flow) {
      const auto error = std::get<ValueAvailabilityError>(checked);
      throw error == ValueAvailabilityError::kWorkLimit ? Error::kWorkLimit :
          error == ValueAvailabilityError::kResourceLimit ? Error::kResourceLimit : Error::kUnavailableValue;
    }
    quota.Admit(flow->allocated_bytes); quota.Step(flow->work);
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
    quota.Step(); return key(a) < key(b);
  });
  auto first = copies.front();
  for (const auto& copy : std::span{copies}.subspan(1)) {
    quota.Step(); const auto& op = graph.ops[result(copy).op.value];
    const auto& prior = graph.values[first.result.value];
    const auto& current = graph.values[copy.result.value];
    if (first.source != copy.source || first.exceptional != copy.exceptional ||
        !ValueAvailableAt(graph, order, first.result, op.block, op.order) ||
        prior.domain.IsEmpty() || prior.domain.Join(current.domain) != current.domain) {
      first = copy;
      continue;
    }
    if (retained.empty()) quota.Array(retained, graph.values.size());
    retained[copy.result.value] = first.result;
  }
  return retained;
}
enum class AliasVisit : std::uint8_t { kUnseen, kActive, kResolved };
}  // namespace

std::optional<analysis::ValueId> CatchSnapshotInputAt(const ValueProgram& graph,
    const EvaluationPlan& plan, ValueId snapshot, WorkBlockId block, std::uint32_t order,
    const DominatorTree& dominators, SnapshotRead read) {
  const auto* definition = std::get_if<OpResult>(&graph.values[snapshot.value].origin);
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
    const FlowCycles& cycles, TreeCheckBudget& budget, std::span<const std::uint8_t> joined) {
  std::vector<PhiActivation> activation;
  std::vector<ValueId> rejected;
  budget.Array(activation, graph.values.size());
  budget.Array(rejected, graph.values.size());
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
    budget.Step();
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
    budget.Step(); if (use.life != ValueLife::kLive) continue;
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
    budget.Step(); if (activation[i] == PhiActivation::kNeedsInput) reject(ValueId{i});
  }
  for (std::size_t i = 0; i < count; ++i) {
    for (auto id = graph.values[rejected[i].value].first_use; id; id = graph.uses[id->value].next) {
      budget.Step(); const auto& use = graph.uses[id->value];
      if (use.life != ValueLife::kLive) continue;
      const auto target = destination(use);
      if (target && activation[target->value] == PhiActivation::kCurrent) reject(*target);
    }
  }
  const auto bytes = rejected.capacity() * sizeof(ValueId);
  std::vector<ValueId>{}.swap(rejected); budget.Release(bytes);
  return activation;
}

// Preserve the first materialized read of the handler-local exception.
// Incoming copies may name it differently, but every edge must carry the
// same retained result. Replacing the join with the Catch parameter itself
// could extend the parameter's lexical lifetime.
std::vector<std::optional<ValueId>> RetainedCatchPhiRoots(const ValueProgram& graph,
    std::span<const ValueId> identities, const DominatorTree& dominators, TreeCheckBudget& budget) {
  struct Incoming { std::optional<ValueId> root; bool disagree = false; };
  std::vector<Incoming> incoming;
  std::vector<std::optional<ValueId>> copy_roots;
  std::vector<ValueId> path;
  std::vector<std::optional<ValueId>> roots;
  for (const auto& use : graph.uses) {
    budget.Step();
    const auto* phi = std::get_if<ValueId>(&use.owner);
    if (use.life != ValueLife::kLive || use.role != OperandRole::kPhiInput || !phi ||
        !IsRetainedCatchPhi(graph, *phi, identities[phi->value])) continue;
    if (incoming.empty()) {
      budget.Array(incoming, graph.values.size());
      budget.Array(copy_roots, graph.values.size());
      budget.Admit(graph.values.size(), sizeof(ValueId));
      path.reserve(graph.values.size());
      budget.Admit(path.capacity() - graph.values.size(), sizeof(ValueId));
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
      budget.Step();
      const auto* result = std::get_if<OpResult>(&graph.values[at.value].origin);
      const auto next = result ? AliasInput(graph, graph.ops[result->op.value]) : std::nullopt;
      if (!next) { copy_roots[at.value] = at; break; }
      RequireTree(path.size() < graph.values.size(), TreeStructureError::kOwnership);
      path.push_back(at);
      at = *next;
    }
    const auto root = *copy_roots[at.value];
    budget.Step(path.size());
    for (const auto value : path) copy_roots[value.value] = root;
    entry.disagree = entry.root && entry.root != root;
    entry.root = root;
  }
  for (std::uint32_t i = 0; i < incoming.size(); ++i) {
    budget.Step();
    const auto& entry = incoming[i];
    if (entry.disagree || !entry.root) continue;
    const auto root = *entry.root;
    const auto* result = std::get_if<OpResult>(&graph.values[root.value].origin);
    if (!result || StorageCopyInput(graph, graph.ops[result->op.value]) != identities[i] ||
        !graph.values[root.value].domain.IsLanguage() ||
        graph.values[root.value].domain.Join(graph.values[i].domain) != graph.values[i].domain ||
        !ValueAvailableAt(graph, dominators, root, std::get<PhiDefinition>(graph.values[i].origin).block, 0)) continue;
    if (roots.empty()) budget.Array(roots, graph.values.size());
    roots[i] = root;
  }
  budget.Release(incoming.capacity() * sizeof(Incoming) +
      copy_roots.capacity() * sizeof(copy_roots.front()) + path.capacity() * sizeof(ValueId));
  return roots;
}
}  // namespace

std::vector<std::optional<analysis::ValueId>> IndexPhasedPhiAliases(const analysis::ValueProgram& graph,
    std::span<const analysis::ValueId> identities, const analysis::DominatorTree& dominators,
    TreeCheckBudget& budget, bool& has_phi_binding_roots, std::span<const ForOfUseDisposition> for_of,
    CatchPhiBindings catch_bindings, std::span<const std::uint8_t> joined) {
  std::vector<std::optional<ValueId>> aliases;
  has_phi_binding_roots = false;
  struct PhiPlacement { bool close = false; bool protocol = false; };
  std::vector<PhiPlacement> native;
  RequireTree(for_of.empty() || for_of.size() == graph.uses.size(), TreeStructureError::kOwnership);
  RequireTree(joined.empty() || joined.size() == graph.values.size(), TreeStructureError::kOwnership);
  for (std::size_t i = 0; i < for_of.size(); ++i) {
    budget.Step(); const auto& placement = for_of[i];
    if (!placement.implicit_close && !placement.protocol) continue;
    const auto* phi = std::get_if<ValueId>(&graph.uses[i].owner);
    if (!phi || graph.uses[i].life != ValueLife::kLive) continue;
    if (native.empty()) budget.Array(native, graph.values.size());
    native[phi->value].close |= placement.implicit_close;
    native[phi->value].protocol |= placement.protocol.has_value();
  }
  std::optional<FlowCycles> cycles;
  std::vector<PhiActivation> activation;
  const auto retained = catch_bindings != CatchPhiBindings::kPreserve
      ? RetainedCatchPhiRoots(graph, identities, dominators, budget) : std::vector<std::optional<ValueId>>{};
  for (std::uint32_t i = 0; i < graph.values.size(); ++i) {
    budget.Step(); const auto& definition = graph.values[i];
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
      if (aliases.empty()) budget.Array(aliases, graph.values.size());
      aliases[i] = root;
      continue;
    }
    if (!retained.empty() && retained[i] &&
        (native.empty() || (!native[i].close && !native[i].protocol))) {
      if (aliases.empty()) budget.Array(aliases, graph.values.size());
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
    const bool native_binding = !for_of.empty() && (in_close || (!source_catch && target_catch));
    if ((!reused_binding && !native_binding) ||
        (!native.empty() && (native[i].protocol || native[root.value].close || native[root.value].protocol)) ||
        !ValueAvailableAt(graph, dominators, root, phi->block, 0)) continue;
    if (dominators.entry_reaches_cycle && !cycles) {
      auto checked = AnalyzeFlowCycles(graph, budget.Remaining());
      if (const auto* error = std::get_if<TreeStructureError>(&checked)) throw *error;
      cycles = std::get<FlowCycles>(std::move(checked));
      const auto retained = cycles->cyclic.capacity()*sizeof(std::uint8_t) +
          cycles->components.capacity()*sizeof(FlowComponentId);
      budget.Admit(cycles->allocated_bytes, 1); budget.Step(cycles->work);
      budget.Release(cycles->allocated_bytes - retained);
    }
    if (cycles && cycles->cyclic[source->block.value]) {
      if (activation.empty())
        activation = IndexPhiActivations(graph, identities, dominators, *cycles, budget, joined);
      if (activation[i] != PhiActivation::kCurrent && activation[i] != PhiActivation::kAnchor) continue;
    }
    if (aliases.empty()) budget.Array(aliases, graph.values.size());
    aliases[i] = root;
    has_phi_binding_roots = true;
  }
  budget.Release(retained.capacity() * sizeof(retained.front()));
  return aliases;
}

std::variant<EvaluationAliasCost, EvaluationFailure> BuildEvaluationAliases(
    const analysis::ValueProgram& graph, EvaluationPlan& plan, analysis::SemanticBudget budget,
    const CellEvaluation* literal_cells, std::span<const std::optional<ValueId>> snapshot_aliases,
    const DominatorTree* dominators) {
  try {
    Require(plan.operations.size() == graph.ops.size() &&
        plan.aliases.empty(), Error::kOwnership);
    AliasQuota quota(budget);
    const auto iterator_transports = IteratorStepTransports(graph, plan, quota, dominators);
    quota.Array(plan.aliases, graph.values.size());
    std::vector<AliasVisit> visits;
    std::vector<ValueId> pending;
    quota.Array(visits, graph.values.size()); quota.Array(pending, graph.values.size());
    for (std::size_t i = 0; i < graph.values.size(); ++i) {
      quota.Step(); plan.aliases[i] = {static_cast<std::uint32_t>(i)};
    }
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      quota.Step();
      if (plan.operations[i].kind == EvaluationKind::kElidedPure || (ForOfOperation(plan,{static_cast<std::uint32_t>(i)}) && !PayloadTransport(graph,plan,{static_cast<std::uint32_t>(i)}))) continue;
      const auto& op = graph.ops[i];
      auto source = EnumerationStepTransport(plan, OpId{static_cast<std::uint32_t>(i)});
      if (!source && !iterator_transports.empty()) source = iterator_transports[i];
      if (!source) source = AliasInput(graph, op);
      if (source) {
        Require(*source != *op.result, Error::kOwnership);
        plan.aliases[op.result->value] = *source;
        plan.operations[i].kind = EvaluationKind::kAlias;
      }
    }
    ValueIdentities computed;
    const auto* cells = plan.cells ? &*plan.cells : literal_cells;
    if (!cells) computed = IdentityFacts(graph, quota);
    const auto& identities = cells ? cells->identities : computed;
    Require(identities.canonical.size()==graph.values.size(),Error::kOwnership);
    const auto snapshots = ReceiverSnapshots(graph, plan, cells, identities, quota);
    for (std::size_t i=0;i<graph.values.size();++i) {
      quota.Step(); const ValueId value{static_cast<std::uint32_t>(i)};
      if ((plan.for_in && plan.for_in->values[i]) || ForOfValue(plan,{static_cast<std::uint32_t>(i)})) {
        // Closed protocol SCCs have an immutable raw definition, not a source
        // phi location. This identity does not create a key or enumerator symbol.
        plan.aliases[i] = identities.canonical[i]; continue;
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
      same_activation = DominatingSnapshots(graph, plan, identities.canonical, dominators, quota);
      snapshot_aliases = same_activation;
    }
    Require(snapshot_aliases.empty() || snapshot_aliases.size() == graph.values.size(), Error::kOwnership);
    for (std::size_t i = 0; i < snapshot_aliases.size(); ++i) {
      quota.Step();
      if (!snapshot_aliases[i] || plan.aliases[i] != ValueId{static_cast<std::uint32_t>(i)}) continue;
      const auto& origin = std::get<OpResult>(graph.values[i].origin);
      if (plan.operations[origin.op.value].kind == EvaluationKind::kElidedPure) continue;
      Require(snapshot_aliases[i]->value < graph.values.size(), Error::kOwnership);
      plan.aliases[i] = *snapshot_aliases[i];
      plan.operations[origin.op.value].kind = EvaluationKind::kAlias;
    }
    // Functional-graph compression, as in value_simplify.cc. Each unresolved
    // vertex is visited once; no per-use/per-call walk down a copy chain.
    for (std::size_t i = 0; i < graph.values.size(); ++i) {
      quota.Step();
      if (visits[i] == AliasVisit::kResolved) continue;
      std::size_t count = 0;
      ValueId cursor{static_cast<std::uint32_t>(i)};
      while (visits[cursor.value] == AliasVisit::kUnseen && plan.aliases[cursor.value] != cursor) {
        quota.Step(); visits[cursor.value] = AliasVisit::kActive;
        pending[count++] = cursor; cursor = plan.aliases[cursor.value];
      }
      Require(visits[cursor.value] != AliasVisit::kActive, Error::kOwnership);
      const auto root = plan.aliases[cursor.value];
      visits[cursor.value] = AliasVisit::kResolved;
      for (std::size_t j = 0; j < count; ++j) {
        quota.Step(); plan.aliases[pending[j].value] = root;
        visits[pending[j].value] = AliasVisit::kResolved;
      }
    }
    return quota.Cost();
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<CatchSnapshotAliases, EvaluationFailure> BuildCatchSnapshotAliases(
    const ValueProgram& graph, const EvaluationPlan& plan, SemanticBudget budget,
    const DominatorTree* dominators) {
  try {
    AliasQuota quota(budget);
    ValueIdentities computed;
    std::span<const ValueId> identities;
    if (plan.cells) identities = plan.cells->identities.canonical;
    else if (plan.for_of) {
      const auto& iteration = plan.for_of->identity;
      Require(iteration.revision == graph.revision && iteration.cfg_revision == graph.cfg_revision, Error::kRevision);
      identities = iteration.canonical;
    } else {
      computed = IdentityFacts(graph, quota);
      identities = computed.canonical;
    }
    Require(identities.size() == graph.values.size(), Error::kOwnership);
    if (!dominators) dominators = PhasedAvailabilityScope::Dominators(graph);
    bool candidate = false, parallel = false;
    auto values = DominatingSnapshots(graph, plan, identities, dominators, quota,
        SnapshotCopies::kException, &candidate, &parallel);
    const auto cost = quota.Cost();
    return CatchSnapshotAliases{std::move(values), cost.work, cost.bytes, candidate, parallel};
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<SelectionSnapshotAliases, EvaluationFailure> ProposeSelectionSnapshotAliases(
    const ValueProgram& graph, const EvaluationPlan& plan, const DominatorTree& dominators,
    SemanticBudget budget) {
  try {
    if (!SelectionSnapshots(plan)) return SelectionSnapshotAliases{{}, 0};
    AliasQuota quota(budget);
    auto aliases = DominatingSnapshots(graph, plan, {}, &dominators, quota, SnapshotCopies::kSelection);
    return SelectionSnapshotAliases{std::move(aliases), quota.Cost().work};
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<std::uint64_t, EvaluationFailure> VerifyEvaluationAliases(
    const analysis::ValueProgram& graph, const EvaluationPlan& plan, analysis::SemanticBudget budget,
    const analysis::DominatorTree* dominators, const VerifiedPhiCopies* verified,
    const VerifiedCellEvaluation* verified_cells, std::vector<ValueId>* retained_identities) {
  try {
    Require(plan.aliases.size() == graph.values.size(), Error::kOwnership);
    AliasQuota quota(budget);
    const auto* borrowed = verified_cells && plan.cells ? verified_cells->Identities(graph, *plan.cells) : nullptr;
    Require(!verified_cells || borrowed, Error::kOwnership);
    std::optional<ValueIdentities> independent;
    const auto& identities = borrowed ? *borrowed : independent.emplace(IdentityFacts(graph, quota));
    const auto snapshots = ReceiverSnapshots(graph, plan, plan.cells ? &*plan.cells : nullptr, identities, quota);
    const auto uses = plan.for_of ? std::span<const ForOfUseDisposition>(plan.for_of->uses) :
        std::span<const ForOfUseDisposition>{};
    const auto flow = graph.phases.empty() ? PhiFlow::kNormal : PhiFlow::kPhased;
    EvaluationFlowOrder standalone_order;
    if (verified) {
      Require(plan.phis && verified->Matches(graph, *plan.phis, flow, uses), Error::kOwnership);
    } else if (plan.phis && (plan.for_of || plan.phis->has_phi_binding_roots)) {
      // A standalone alias consumer can recheck only the phi roots. The
      // enclosing evaluation verifier already owns the full copy check.
      CopyBudget copies(quota.Remaining());
      if (!dominators) {
        standalone_order = CheckPhiFlow(graph, copies, flow, true);
        dominators = standalone_order.Get();
        quota.Admit(standalone_order.Bytes());
      }
      // The non-iterator proof uses the same complete identity equations.
      CheckPhiAliasRoots(graph, *plan.phis, dominators, copies, uses,
          uses.empty() ? std::span(identities.canonical) : std::span<const ValueId>{});
      quota.Step(copies.Work());
    }
    Require(!plan.phis || plan.phis->IdentityRoots().empty() ||
        plan.phis->IdentityRoots().size() == graph.values.size(), Error::kOwnership);
    const bool checked_roots = plan.phis && (verified || plan.for_of || plan.phis->has_phi_binding_roots);
    const auto iterator_transports = IteratorStepTransports(graph, plan, quota, dominators);
    std::optional<std::vector<std::optional<ValueId>>> retained;
    for (std::size_t i = 0; i < graph.values.size(); ++i) {
      quota.Step();
      const auto root = plan.aliases[i];
      if ((plan.for_in && plan.for_in->values[i]) || ForOfValue(plan,{static_cast<std::uint32_t>(i)})) {
        // Iterator ownership supplies the raw equality; a different source root
        // can only come from independently checked storage for that anchor. A
        // raw fixed point must name itself, so it cannot validate its own alias.
        const auto anchor = identities.canonical[i];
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
          (transport && plan.aliases[transport->value] == root) ||
          (identities.canonical[i] != ValueId{static_cast<std::uint32_t>(i)} &&
           plan.aliases[identities.canonical[i].value] == root && SourceIdentityRoot(graph, root)) ||
          (!snapshots.empty() && snapshots[result->op.value] == root)) continue;
      if (!retained && plan.exceptions) {
        const auto domain = SelectionSnapshots(plan) ? SnapshotCopies::kBoth : SnapshotCopies::kException;
        retained.emplace(DominatingSnapshots(graph, plan, identities.canonical,
            dominators ? dominators : PhasedAvailabilityScope::Dominators(graph), quota, domain));
      }
      Require(retained && !retained->empty() && (*retained)[i] && plan.aliases[(*retained)[i]->value] == root,
              Error::kOwnership);
    }
    if (retained_identities && independent) *retained_identities = std::move(independent->canonical);
    return quota.Cost().work;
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
